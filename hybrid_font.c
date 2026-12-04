/* Build:
 * cc -O3 -std=c11 -Wall -Wextra -Wpedantic -Werror hybrid_font.c $(pkg-config --cflags --libs libzstd) -lz -o hybrid_font
 */

#define _POSIX_C_SOURCE 200809L
#define ZLIB_CONST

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
    ROWS_PER_GLYPH = 8,
    GLYPHS_PER_FONT = 95,
    FONT_BYTES = GLYPHS_PER_FONT * ROWS_PER_GLYPH,
    GZIP_LEVEL = 6,
    ZSTD_LEVEL = 3,
    TIMING_SAMPLES = 7,
    MIN_BATCH_NS = 1000000,
    MAX_BATCH = 65536,
};

typedef enum {
    GZIP,
    ZSTD,
    ROW_GROUPED_ZSTD,
    ADAPTIVE_ZSTD,
    INTERLEAVED_FONTS_ZSTD,
} Method;

typedef enum {
    RAW_LAYOUT = 0x00,
    GROUPED_LAYOUT = 0x01,
    INTERLEAVED_LAYOUT = 0x02,
} FrameLayout;

typedef struct {
    const unsigned char *data;
    size_t size;
    FrameLayout layout;
} Frame;

typedef struct {
    unsigned char *source;
    size_t source_size;
    unsigned char *decoded;
    unsigned char *transformed;
    unsigned char *primary;
    unsigned char *alternate;
    size_t frame_capacity;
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
    if (length % ROWS_PER_GLYPH != 0)
        fail("input must contain eight bytes per glyph");

    bench->source_size = (size_t)length;
    bench->source = allocate(bench->source_size + 1);
    if (fread(bench->source, 1, bench->source_size, file) != bench->source_size
        || fclose(file) != 0)
        fail("could not read input file");
}

static void init(Benchmark *bench, const char *path)
{
    read_source(bench, path);
    if (deflateInit2(&bench->gzip_encoder, GZIP_LEVEL, Z_DEFLATED,
                     MAX_WBITS + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK
        || inflateInit2(&bench->gzip_decoder, MAX_WBITS + 16) != Z_OK)
        fail("could not initialize zlib");

    size_t gzip_bound = deflateBound(&bench->gzip_encoder, (uLong)bench->source_size);
    size_t zstd_bound = ZSTD_compressBound(bench->source_size);
    if (gzip_bound > UINT_MAX || ZSTD_isError(zstd_bound))
        fail("compression buffer exceeds supported size");
    bench->frame_capacity = gzip_bound > zstd_bound + 1 ? gzip_bound : zstd_bound + 1;
    if (bench->frame_capacity > UINT_MAX)
        fail("frame exceeds the benchmark's zlib buffer limit");
    bench->primary = allocate(bench->frame_capacity);
    bench->alternate = allocate(bench->frame_capacity);
    bench->decoded = allocate(bench->source_size + 1);
    bench->transformed = allocate(bench->source_size + 1);

    bench->zstd_encoder = ZSTD_createCCtx();
    bench->zstd_decoder = ZSTD_createDCtx();
    if (bench->zstd_encoder == NULL || bench->zstd_decoder == NULL)
        fail("could not initialize Zstandard");
}

static void release(Benchmark *bench)
{
    deflateEnd(&bench->gzip_encoder);
    inflateEnd(&bench->gzip_decoder);
    ZSTD_freeCCtx(bench->zstd_encoder);
    ZSTD_freeDCtx(bench->zstd_decoder);
    free(bench->source);
    free(bench->decoded);
    free(bench->transformed);
    free(bench->primary);
    free(bench->alternate);
}

static void group_rows(unsigned char *restrict grouped,
                       const unsigned char *restrict source, size_t glyphs)
{
    for (size_t row = 0; row < ROWS_PER_GLYPH; ++row)
        for (size_t glyph = 0; glyph < glyphs; ++glyph)
            grouped[row * glyphs + glyph] = source[glyph * ROWS_PER_GLYPH + row];
}

static void restore_rows(unsigned char *restrict source,
                         const unsigned char *restrict grouped, size_t glyphs)
{
    for (size_t row = 0; row < ROWS_PER_GLYPH; ++row)
        for (size_t glyph = 0; glyph < glyphs; ++glyph)
            source[glyph * ROWS_PER_GLYPH + row] = grouped[row * glyphs + glyph];
}

static bool is_font_bundle(size_t size)
{
    return size >= 2 * FONT_BYTES && size % FONT_BYTES == 0;
}

static void interleave_fonts(unsigned char *restrict transformed,
                             const unsigned char *restrict source, size_t fonts)
{
    for (size_t position = 0; position < FONT_BYTES; ++position)
        for (size_t font = 0; font < fonts; ++font)
            transformed[position * fonts + font] = source[font * FONT_BYTES + position];
}

static void restore_fonts(unsigned char *restrict source,
                          const unsigned char *restrict transformed, size_t fonts)
{
    for (size_t font = 0; font < fonts; ++font)
        for (size_t position = 0; position < FONT_BYTES; ++position)
            source[font * FONT_BYTES + position] = transformed[position * fonts + font];
}

static Frame encode_gzip(Benchmark *bench)
{
    z_stream *stream = &bench->gzip_encoder;
    if (deflateReset(stream) != Z_OK)
        fail("could not reset gzip encoder");
    stream->next_in = bench->source;
    stream->avail_in = (uInt)bench->source_size;
    stream->next_out = bench->primary;
    stream->avail_out = (uInt)bench->frame_capacity;
    if (deflate(stream, Z_FINISH) != Z_STREAM_END)
        fail("gzip encoding failed");
    return (Frame){bench->primary, (size_t)stream->total_out, RAW_LAYOUT};
}

static size_t decode_gzip(Benchmark *bench, Frame frame)
{
    z_stream *stream = &bench->gzip_decoder;
    if (inflateReset(stream) != Z_OK)
        fail("could not reset gzip decoder");
    stream->next_in = frame.data;
    stream->avail_in = (uInt)frame.size;
    stream->next_out = bench->decoded;
    stream->avail_out = (uInt)(bench->source_size + 1);
    if (inflate(stream, Z_FINISH) != Z_STREAM_END || stream->avail_in != 0)
        fail("gzip decoding failed");
    return (size_t)stream->total_out;
}

static Frame encode_zstd(Benchmark *bench, unsigned char *output, FrameLayout layout)
{
    size_t prefix_size = layout == RAW_LAYOUT ? 0 : 1;
    const unsigned char *input = bench->source;
    if (layout == GROUPED_LAYOUT)
        group_rows(bench->transformed, input, bench->source_size / ROWS_PER_GLYPH);
    if (layout == INTERLEAVED_LAYOUT)
        interleave_fonts(bench->transformed, input, bench->source_size / FONT_BYTES);
    if (prefix_size != 0) {
        input = bench->transformed;
        output[0] = (unsigned char)layout;
    }

    size_t size = ZSTD_compressCCtx(
        bench->zstd_encoder, output + prefix_size, bench->frame_capacity - prefix_size,
        input, bench->source_size, ZSTD_LEVEL
    );
    if (ZSTD_isError(size))
        fail(ZSTD_getErrorName(size));
    return (Frame){output, size + prefix_size, layout};
}

static size_t decode_zstd(Benchmark *bench, Frame frame)
{
    static const unsigned char magic[] = {0x28, 0xb5, 0x2f, 0xfd};
    FrameLayout layout = RAW_LAYOUT;
    if (frame.size != 0 && (frame.data[0] == GROUPED_LAYOUT || frame.data[0] == INTERLEAVED_LAYOUT))
        layout = (FrameLayout)frame.data[0];
    size_t prefix_size = layout == RAW_LAYOUT ? 0 : 1;
    if (frame.size < prefix_size + sizeof(magic)
        || memcmp(frame.data + prefix_size, magic, sizeof(magic)) != 0)
        fail("invalid Zstandard frame or transform prefix");

    unsigned char *output = prefix_size == 0 ? bench->decoded : bench->transformed;
    size_t size = ZSTD_decompressDCtx(
        bench->zstd_decoder, output, bench->source_size + 1,
        frame.data + prefix_size, frame.size - prefix_size
    );
    if (ZSTD_isError(size))
        fail(ZSTD_getErrorName(size));
    if (layout == GROUPED_LAYOUT) {
        if (size % ROWS_PER_GLYPH != 0)
            fail("row-grouped frame decoded to a partial glyph");
        restore_rows(bench->decoded, output, size / ROWS_PER_GLYPH);
    }
    if (layout == INTERLEAVED_LAYOUT) {
        if (!is_font_bundle(size))
            fail("interleaved frame decoded to an invalid font bundle size");
        restore_fonts(bench->decoded, output, size / FONT_BYTES);
    }
    return size;
}

static Frame encode(Benchmark *bench, Method method)
{
    if (method == GZIP)
        return encode_gzip(bench);

    if (method == INTERLEAVED_FONTS_ZSTD)
        return encode_zstd(bench, bench->primary, INTERLEAVED_LAYOUT);

    Frame first = encode_zstd(
        bench, bench->primary, method == ROW_GROUPED_ZSTD ? GROUPED_LAYOUT : RAW_LAYOUT
    );
    if (method == ADAPTIVE_ZSTD) {
        Frame grouped = encode_zstd(bench, bench->alternate, GROUPED_LAYOUT);
        if (grouped.size < first.size)
            return grouped;
    }
    return first;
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
    while (batch < MAX_BATCH && time_batch(bench, method, frame, encoding, batch) < MIN_BATCH_NS)
        batch *= 2;

    uint64_t samples[TIMING_SAMPLES];
    for (size_t index = 0; index < TIMING_SAMPLES; ++index)
        samples[index] = time_batch(bench, method, frame, encoding, batch);
    qsort(samples, TIMING_SAMPLES, sizeof(samples[0]), compare_times);
    return (double)samples[TIMING_SAMPLES / 2] / (double)batch / 1000.0;
}

int main(int argc, char **argv)
{
    bool font_bundle = argc == 3 && strcmp(argv[2], "--font-bundle") == 0;
    if (argc != 2 && !font_bundle)
        fail("usage: hybrid_font INPUT_PATH [--font-bundle]");
    Benchmark bench = {0};
    init(&bench, argv[1]);
    if (font_bundle && !is_font_bundle(bench.source_size))
        fail("font bundle requires at least two complete 95-glyph fonts");

    static const char *names[] = {
        "gzip", "zstd", "row_grouped_zstd", "adaptive_zstd", "interleaved_fonts_zstd",
    };
    Method last = font_bundle ? INTERLEAVED_FONTS_ZSTD : ADAPTIVE_ZSTD;
    printf("{\"raw_bytes\":%zu,\"gzip_version\":\"%s\",\"zstd_version\":\"%s\",\"rows\":[\n",
           bench.source_size, zlibVersion(), ZSTD_versionString());
    for (Method method = GZIP; method <= last; ++method) {
        Frame frame = encode(&bench, method);
        if (decode(&bench, method, frame) != bench.source_size
            || memcmp(bench.decoded, bench.source, bench.source_size) != 0)
            fail("benchmark round-trip failed");

        double encode_us = median_us(&bench, method, &frame, true);
        double decode_us = median_us(&bench, method, &frame, false);
        const char *mode = "null";
        if (method == ADAPTIVE_ZSTD)
            mode = frame.layout == GROUPED_LAYOUT ? "\"grouped\"" : "\"raw\"";
        printf("%s{\"id\":\"%s\",\"bytes\":%zu,\"encode_us\":%.3f,"
               "\"decode_us\":%.3f,\"selected_mode\":%s}",
               method == GZIP ? "" : ",\n", names[method], frame.size, encode_us, decode_us, mode);
    }
    puts("\n]}");
    release(&bench);
    return EXIT_SUCCESS;
}
