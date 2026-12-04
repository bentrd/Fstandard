/* Build:
 * cc -O3 -std=c11 -Wall -Wextra -Wpedantic -Werror hybrid_images.c $(pkg-config --cflags --libs libzstd) -lz -o hybrid_images
 */

#define _POSIX_C_SOURCE 200809L
#define ZLIB_CONST

#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <zlib.h>
#include <zstd.h>

enum {
    TRANSFORM_HEADER_BYTES = 5,
    TRANSPOSE_TILE_BYTES = 64,
    GZIP_LEVEL = 6,
    ZSTD_LEVEL = 3,
    MAX_TIMING_SAMPLES = 7,
    MIN_BATCH_NS = 1000000,
    MAX_BATCH = 65536,
};

typedef enum {
    GZIP,
    ZSTD,
    INTERLEAVED_ZSTD,
    FRAME_XOR_ZSTD,
    ADAPTIVE_ZSTD,
} Method;

typedef enum {
    RAW_LAYOUT = 0x00,
    INTERLEAVED_LAYOUT = 0x01,
    FRAME_XOR_LAYOUT = 0x02,
} FrameLayout;

typedef struct {
    const unsigned char *data;
    size_t size;
    FrameLayout layout;
} Frame;

typedef struct {
    unsigned char *source;
    size_t source_size;
    uint32_t frames;
    unsigned char *decoded;
    unsigned char *transformed;
    unsigned char *primary;
    unsigned char *alternate;
    size_t frame_capacity;
    bool fresh_baselines;
    bool fresh_zstd_contexts;
    z_stream gzip_encoder;
    z_stream gzip_decoder;
    ZSTD_CCtx *zstd_encoder;
    ZSTD_DCtx *zstd_decoder;
} Benchmark;

static void fail(const char *message)
{
    fprintf(stderr, "%s\n", message);
    exit(EXIT_FAILURE);
}

static unsigned char *allocate(size_t size)
{
    unsigned char *buffer = malloc(size);
    if (buffer == NULL)
        fail("could not allocate benchmark buffer");
    return buffer;
}

static uint32_t parse_frame_count(const char *argument)
{
    if (*argument == '\0' || argument[strspn(argument, "0123456789")] != '\0')
        fail("frame count must be 0 or an integer from 2 through 4294967295");
    errno = 0;
    unsigned long count = strtoul(argument, NULL, 10);
    if (errno != 0 || count == 1 || count > UINT32_MAX)
        fail("frame count must be 0 or an integer from 2 through 4294967295");
    return (uint32_t)count;
}

static bool valid_frames(size_t size, uint32_t frames)
{
    return frames >= 2 && size >= frames && size % frames == 0;
}

static void read_source(Benchmark *bench, const char *path)
{
    FILE *file = fopen(path, "rb");
    if (file == NULL || fseek(file, 0, SEEK_END) != 0)
        fail("could not open or seek input file");
    long length = ftell(file);
    if (length < 0 || fseek(file, 0, SEEK_SET) != 0)
        fail("could not determine input size");
    if ((unsigned long)length >= UINT_MAX)
        fail("input exceeds the benchmark's zlib buffer limit");
    bench->source_size = (size_t)length;
    if (bench->frames != 0 && !valid_frames(bench->source_size, bench->frames))
        fail("input must contain the requested number of nonempty equal-size frames");
    bench->source = allocate(bench->source_size + 1);
    if (fread(bench->source, 1, bench->source_size, file) != bench->source_size
        || fclose(file) != 0)
        fail("could not read input file");
}

static void init_gzip_encoder(z_stream *stream)
{
    if (deflateInit2(stream, GZIP_LEVEL, Z_DEFLATED,
                     MAX_WBITS + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        fail("could not initialize gzip encoder");
}

static void init_gzip_decoder(z_stream *stream)
{
    if (inflateInit2(stream, MAX_WBITS + 16) != Z_OK)
        fail("could not initialize gzip decoder");
}

static void init(Benchmark *bench, const char *path)
{
    read_source(bench, path);
    z_stream bound_stream = {0};
    z_stream *encoder = bench->fresh_baselines ? &bound_stream : &bench->gzip_encoder;
    init_gzip_encoder(encoder);
    size_t gzip_bound = deflateBound(encoder, (uLong)bench->source_size);
    if (bench->fresh_baselines)
        deflateEnd(encoder);
    else
        init_gzip_decoder(&bench->gzip_decoder);

    bool frame_transforms = bench->frames != 0 && !bench->fresh_baselines;
    size_t zstd_bound = ZSTD_compressBound(bench->source_size);
    if (gzip_bound > UINT_MAX || ZSTD_isError(zstd_bound))
        fail("compression buffer exceeds supported size");
    if (frame_transforms)
        zstd_bound += TRANSFORM_HEADER_BYTES;
    bench->frame_capacity = gzip_bound > zstd_bound ? gzip_bound : zstd_bound;
    if (bench->frame_capacity > UINT_MAX)
        fail("frame exceeds the benchmark's zlib buffer limit");
    bench->primary = allocate(bench->frame_capacity);
    bench->decoded = allocate(bench->source_size + 1);
    if (frame_transforms) {
        bench->alternate = allocate(bench->frame_capacity);
        bench->transformed = allocate(bench->source_size + 1);
    }

    if (!bench->fresh_zstd_contexts) {
        bench->zstd_encoder = ZSTD_createCCtx();
        bench->zstd_decoder = ZSTD_createDCtx();
        if (bench->zstd_encoder == NULL || bench->zstd_decoder == NULL)
            fail("could not initialize Zstandard");
    }
}

static void release(Benchmark *bench)
{
    if (!bench->fresh_baselines) {
        deflateEnd(&bench->gzip_encoder);
        inflateEnd(&bench->gzip_decoder);
    }
    ZSTD_freeCCtx(bench->zstd_encoder);
    ZSTD_freeDCtx(bench->zstd_decoder);
    free(bench->source);
    free(bench->decoded);
    free(bench->transformed);
    free(bench->primary);
    free(bench->alternate);
}

static void interleave_frames(unsigned char *restrict transformed,
                              const unsigned char *restrict source,
                              size_t frames, size_t frame_bytes)
{
    /* Finish a contiguous run in one frame before visiting the next frame. */
    for (size_t start = 0; start < frame_bytes; start += TRANSPOSE_TILE_BYTES) {
        size_t remaining = frame_bytes - start;
        size_t width = remaining < TRANSPOSE_TILE_BYTES ? remaining : TRANSPOSE_TILE_BYTES;
        for (size_t frame = 0; frame < frames; ++frame) {
            const unsigned char *input = source + frame * frame_bytes + start;
            unsigned char *output = transformed + start * frames + frame;
            for (size_t offset = 0; offset < width; ++offset)
                output[offset * frames] = input[offset];
        }
    }
}

static void restore_interleaved(unsigned char *restrict source,
                                const unsigned char *restrict transformed,
                                size_t frames, size_t frame_bytes)
{
    for (size_t start = 0; start < frame_bytes; start += TRANSPOSE_TILE_BYTES) {
        size_t remaining = frame_bytes - start;
        size_t width = remaining < TRANSPOSE_TILE_BYTES ? remaining : TRANSPOSE_TILE_BYTES;
        for (size_t frame = 0; frame < frames; ++frame) {
            const unsigned char *input = transformed + start * frames + frame;
            unsigned char *output = source + frame * frame_bytes + start;
            for (size_t offset = 0; offset < width; ++offset)
                output[offset] = input[offset * frames];
        }
    }
}

static void xor_frames(unsigned char *restrict transformed,
                       const unsigned char *restrict source, size_t size, size_t frame_bytes)
{
    memcpy(transformed, source, frame_bytes);
    for (size_t index = frame_bytes; index < size; ++index)
        transformed[index] = source[index] ^ source[index - frame_bytes];
}

static void restore_frame_xor(unsigned char *restrict source,
                              const unsigned char *restrict transformed,
                              size_t size, size_t frame_bytes)
{
    memcpy(source, transformed, frame_bytes);
    for (size_t frame = frame_bytes; frame < size; frame += frame_bytes) {
        const unsigned char *previous = source + frame - frame_bytes;
        unsigned char *current = source + frame;
        for (size_t offset = 0; offset < frame_bytes; ++offset)
            current[offset] = transformed[frame + offset] ^ previous[offset];
    }
}

static Frame encode_gzip(Benchmark *bench)
{
    z_stream fresh;
    z_stream *stream = &bench->gzip_encoder;
    if (bench->fresh_baselines) {
        fresh = (z_stream){0};
        stream = &fresh;
        init_gzip_encoder(stream);
    } else if (deflateReset(stream) != Z_OK) {
        fail("could not reset gzip encoder");
    }
    stream->next_in = bench->source;
    stream->avail_in = (uInt)bench->source_size;
    stream->next_out = bench->primary;
    stream->avail_out = (uInt)bench->frame_capacity;
    if (deflate(stream, Z_FINISH) != Z_STREAM_END)
        fail("gzip encoding failed");
    size_t size = (size_t)stream->total_out;
    if (bench->fresh_baselines)
        deflateEnd(stream);
    return (Frame){bench->primary, size, RAW_LAYOUT};
}

static size_t decode_gzip(Benchmark *bench, Frame frame)
{
    z_stream fresh;
    z_stream *stream = &bench->gzip_decoder;
    if (bench->fresh_baselines) {
        fresh = (z_stream){0};
        stream = &fresh;
        init_gzip_decoder(stream);
    } else if (inflateReset(stream) != Z_OK) {
        fail("could not reset gzip decoder");
    }
    stream->next_in = frame.data;
    stream->avail_in = (uInt)frame.size;
    stream->next_out = bench->decoded;
    stream->avail_out = (uInt)(bench->source_size + 1);
    if (inflate(stream, Z_FINISH) != Z_STREAM_END || stream->avail_in != 0)
        fail("gzip decoding failed");
    size_t size = (size_t)stream->total_out;
    if (bench->fresh_baselines)
        inflateEnd(stream);
    return size;
}

static Frame encode_zstd(Benchmark *bench, unsigned char *output, FrameLayout layout)
{
    size_t prefix_size = layout == RAW_LAYOUT ? 0 : TRANSFORM_HEADER_BYTES;
    const unsigned char *input = bench->source;
    if (prefix_size != 0) {
        size_t frame_bytes = bench->source_size / bench->frames;
        if (layout == INTERLEAVED_LAYOUT)
            interleave_frames(bench->transformed, input, bench->frames, frame_bytes);
        else
            xor_frames(bench->transformed, input, bench->source_size, frame_bytes);
        input = bench->transformed;
        output[0] = (unsigned char)layout;
        for (size_t byte = 0; byte < TRANSFORM_HEADER_BYTES - 1; ++byte)
            output[byte + 1] = (unsigned char)(bench->frames >> (byte * 8));
    }

    ZSTD_CCtx *context = bench->fresh_zstd_contexts ? ZSTD_createCCtx() : bench->zstd_encoder;
    if (context == NULL)
        fail("could not create Zstandard encoder");
    size_t size = ZSTD_compressCCtx(
        context, output + prefix_size, bench->frame_capacity - prefix_size,
        input, bench->source_size, ZSTD_LEVEL
    );
    if (bench->fresh_zstd_contexts)
        ZSTD_freeCCtx(context);
    if (ZSTD_isError(size))
        fail(ZSTD_getErrorName(size));
    return (Frame){output, size + prefix_size, layout};
}

static size_t decode_zstd(Benchmark *bench, Frame frame)
{
    static const unsigned char magic[] = {0x28, 0xb5, 0x2f, 0xfd};
    FrameLayout layout = RAW_LAYOUT;
    if (frame.size != 0 && (frame.data[0] == INTERLEAVED_LAYOUT || frame.data[0] == FRAME_XOR_LAYOUT))
        layout = (FrameLayout)frame.data[0];
    size_t prefix_size = layout == RAW_LAYOUT ? 0 : TRANSFORM_HEADER_BYTES;
    if (frame.size < prefix_size + sizeof(magic)
        || memcmp(frame.data + prefix_size, magic, sizeof(magic)) != 0)
        fail("invalid Zstandard frame or transform prefix");
    if (prefix_size != 0 && bench->transformed == NULL)
        fail("no buffer allocated for transformed frames");

    unsigned char *output = prefix_size == 0 ? bench->decoded : bench->transformed;
    ZSTD_DCtx *context = bench->fresh_zstd_contexts ? ZSTD_createDCtx() : bench->zstd_decoder;
    if (context == NULL)
        fail("could not create Zstandard decoder");
    size_t size = ZSTD_decompressDCtx(
        context, output, bench->source_size + 1,
        frame.data + prefix_size, frame.size - prefix_size
    );
    if (bench->fresh_zstd_contexts)
        ZSTD_freeDCtx(context);
    if (ZSTD_isError(size))
        fail(ZSTD_getErrorName(size));
    if (prefix_size != 0) {
        uint32_t frames = 0;
        for (size_t byte = 0; byte < TRANSFORM_HEADER_BYTES - 1; ++byte)
            frames |= (uint32_t)frame.data[byte + 1] << (byte * 8);
        if (!valid_frames(size, frames))
            fail("transformed frame length does not match the stored frame count");
        size_t frame_bytes = size / frames;
        if (layout == INTERLEAVED_LAYOUT)
            restore_interleaved(bench->decoded, output, frames, frame_bytes);
        else
            restore_frame_xor(bench->decoded, output, size, frame_bytes);
    }
    return size;
}

static Frame encode(Benchmark *bench, Method method)
{
    if (method == GZIP)
        return encode_gzip(bench);

    if (method == INTERLEAVED_ZSTD)
        return encode_zstd(bench, bench->primary, INTERLEAVED_LAYOUT);
    if (method == FRAME_XOR_ZSTD)
        return encode_zstd(bench, bench->primary, FRAME_XOR_LAYOUT);

    Frame best = encode_zstd(bench, bench->primary, RAW_LAYOUT);
    if (method == ADAPTIVE_ZSTD) {
        Frame interleaved = encode_zstd(bench, bench->alternate, INTERLEAVED_LAYOUT);
        if (interleaved.size < best.size)
            best = interleaved;

        /* Reuse the losing buffer for the third candidate. */
        unsigned char *scratch = best.data == bench->primary ? bench->alternate : bench->primary;
        Frame xored = encode_zstd(bench, scratch, FRAME_XOR_LAYOUT);
        if (xored.size < best.size)
            best = xored;
    }
    return best;
}

static size_t decode(Benchmark *bench, Method method, Frame frame)
{
    return method == GZIP ? decode_gzip(bench, frame) : decode_zstd(bench, frame);
}

static uint64_t now_ns(void)
{
    struct timespec time;
    if (clock_gettime(CLOCK_MONOTONIC, &time) != 0)
        fail("could not read monotonic clock");
    return (uint64_t)time.tv_sec * 1000000000 + (uint64_t)time.tv_nsec;
}

static uint64_t time_batch(Benchmark *bench, Method method, Frame *frame,
                           bool encoding, size_t batch)
{
    uint64_t start = now_ns();
    if (encoding) {
        for (size_t index = 0; index < batch; ++index)
            *frame = encode(bench, method);
    } else {
        for (size_t index = 0; index < batch; ++index)
            decode(bench, method, *frame);
    }
    return now_ns() - start;
}

static int compare_times(const void *left, const void *right)
{
    uint64_t a = *(const uint64_t *)left;
    uint64_t b = *(const uint64_t *)right;
    return (a > b) - (a < b);
}

static double median_us(Benchmark *bench, Method method, Frame *frame, bool encoding)
{
    size_t batch = 1;
    uint64_t elapsed = time_batch(bench, method, frame, encoding, batch);
    while (batch < MAX_BATCH && elapsed < MIN_BATCH_NS) {
        batch *= 2;
        elapsed = time_batch(bench, method, frame, encoding, batch);
    }

    size_t count = MAX_TIMING_SAMPLES;
    if (elapsed >= 100000000)
        count = 3;
    else if (elapsed >= 10000000)
        count = 5;

    uint64_t samples[MAX_TIMING_SAMPLES] = {elapsed};
    for (size_t index = 1; index < count; ++index)
        samples[index] = time_batch(bench, method, frame, encoding, batch);
    qsort(samples, count, sizeof(samples[0]), compare_times);
    return (double)samples[count / 2] / (double)batch / 1000.0;
}

int main(int argc, char **argv)
{
    bool comparison = argc == 4 && strcmp(argv[3], "--fresh-fixed-xor") == 0;
    bool baselines = argc == 4 && strcmp(argv[3], "--fresh-baselines") == 0;
    if (argc != 3 && !comparison && !baselines)
        fail("usage: hybrid_images INPUT_PATH FRAME_COUNT [--fresh-fixed-xor | --fresh-baselines]");
    Benchmark bench = {
        .frames = parse_frame_count(argv[2]),
        .fresh_baselines = baselines,
        .fresh_zstd_contexts = comparison || baselines,
    };
    if (comparison && bench.frames == 0)
        fail("--fresh-fixed-xor requires at least two frames");
    init(&bench, argv[1]);

    static const char *names[] = {
        "gzip", "zstd", "interleaved_zstd", "frame_xor_zstd", "adaptive_zstd",
    };
    static const char *modes[] = {"\"raw\"", "\"interleaved\"", "\"frame_xor\""};
    Method first = comparison ? FRAME_XOR_ZSTD : GZIP;
    Method last = comparison ? FRAME_XOR_ZSTD : (baselines || bench.frames == 0 ? ZSTD : ADAPTIVE_ZSTD);
    printf("{\"raw_bytes\":%zu,\"gzip_version\":\"%s\",\"zstd_version\":\"%s\",\"rows\":[\n",
           bench.source_size, zlibVersion(), ZSTD_versionString());
    for (Method method = first; method <= last; ++method) {
        Frame frame = encode(&bench, method);
        if (decode(&bench, method, frame) != bench.source_size
            || memcmp(bench.decoded, bench.source, bench.source_size) != 0)
            fail("benchmark round-trip failed");

        double encode_us = median_us(&bench, method, &frame, true);
        double decode_us = median_us(&bench, method, &frame, false);
        const char *mode = method == ADAPTIVE_ZSTD ? modes[frame.layout] : "null";
        printf("%s{\"id\":\"%s\",\"bytes\":%zu,\"encode_us\":%.3f,"
               "\"decode_us\":%.3f,\"selected_mode\":%s}",
               method == first ? "" : ",\n", names[method], frame.size, encode_us, decode_us, mode);
    }
    puts("\n]}");
    release(&bench);
    return EXIT_SUCCESS;
}
