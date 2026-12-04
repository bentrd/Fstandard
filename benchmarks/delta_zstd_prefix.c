/* Build:
 * cc -O3 -std=c11 -Wall -Wextra -Wpedantic -Werror delta_zstd_prefix.c $(pkg-config --cflags --libs libzstd) -o delta_zstd_prefix
 *
 * ZPR1 archives contain a magic, a uint32 little-endian frame count, and
 * that many native Zstandard frames with their content sizes. The first
 * frame is standalone. Later frames use the preceding raw frame as a
 * single-use Zstandard prefix. The --xor-per-frame ablation uses the
 * ZXR1 magic and independently compresses each frame's XOR residual.
 */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <zstd.h>


enum { HEADER_BYTES = 8, ZSTD_LEVEL = 3, TIMING_SAMPLES = 3 };
static const unsigned char prefix_magic[] = {'Z', 'P', 'R', '1'};
static const unsigned char xor_magic[] = {'Z', 'X', 'R', '1'};

static void fail(const char *message)
{
    fprintf(stderr, "%s\n", message);
    exit(EXIT_FAILURE);
}

static size_t check_zstd(size_t result)
{
    if (ZSTD_isError(result))
        fail(ZSTD_getErrorName(result));
    return result;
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
        fail("frame count must be an integer from 2 through 4294967295");
    errno = 0;
    unsigned long count = strtoul(argument, NULL, 10);
    if (errno != 0 || count < 2 || count > UINT32_MAX)
        fail("frame count must be an integer from 2 through 4294967295");
    return (uint32_t)count;
}

static unsigned char *read_source(const char *path, uint32_t frames, size_t *size)
{
    FILE *file = fopen(path, "rb");
    if (file == NULL || fseek(file, 0, SEEK_END) != 0)
        fail("could not open or seek raw input");
    long length = ftell(file);
    if (length <= 0 || (size_t)length % frames != 0 || fseek(file, 0, SEEK_SET) != 0)
        fail("input must contain the requested number of nonempty equal-size frames");

    *size = (size_t)length;
    unsigned char *source = allocate(*size);
    if (fread(source, 1, *size, file) != *size || fclose(file) != 0)
        fail("could not read raw input");
    return source;
}

static void xor_frame(unsigned char *output, const unsigned char *frame,
                      const unsigned char *previous, size_t size)
{
    for (size_t byte = 0; byte < size; ++byte)
        output[byte] = frame[byte] ^ previous[byte];
}

static size_t encode(const unsigned char *source, size_t size, uint32_t frames,
                     unsigned char *archive, size_t capacity, unsigned char *residual)
{
    size_t frame_bytes = size / frames;
    memcpy(archive, residual == NULL ? prefix_magic : xor_magic, sizeof(prefix_magic));
    for (size_t byte = 0; byte < sizeof(frames); ++byte)
        archive[sizeof(prefix_magic) + byte] = (unsigned char)(frames >> (byte * 8));

    ZSTD_CCtx *context = ZSTD_createCCtx();
    if (context == NULL)
        fail("could not allocate Zstandard encoder");
    check_zstd(ZSTD_CCtx_setParameter(context, ZSTD_c_compressionLevel, ZSTD_LEVEL));
    check_zstd(ZSTD_CCtx_setParameter(context, ZSTD_c_nbWorkers, 0));
    check_zstd(ZSTD_CCtx_setParameter(context, ZSTD_c_contentSizeFlag, 1));
    check_zstd(ZSTD_CCtx_setParameter(context, ZSTD_c_checksumFlag, 0));

    size_t position = HEADER_BYTES;
    for (size_t offset = 0; offset < size; offset += frame_bytes) {
        const unsigned char *frame = source + offset;
        if (offset != 0) {
            const unsigned char *previous = frame - frame_bytes;
            if (residual != NULL) {
                xor_frame(residual, frame, previous, frame_bytes);
                frame = residual;
            } else {
                check_zstd(ZSTD_CCtx_refPrefix(context, previous, frame_bytes));
            }
        }
        position += check_zstd(ZSTD_compress2(
            context, archive + position, capacity - position, frame, frame_bytes
        ));
    }

    ZSTD_freeCCtx(context);
    return position;
}

static size_t decode(const unsigned char *archive, size_t archive_size,
                     unsigned char *output, size_t capacity)
{
    if (archive_size < HEADER_BYTES)
        fail("invalid frame archive header");
    bool xored = memcmp(archive, xor_magic, sizeof(xor_magic)) == 0;
    if (!xored && memcmp(archive, prefix_magic, sizeof(prefix_magic)) != 0)
        fail("invalid frame archive magic");
    uint32_t frames = 0;
    for (size_t byte = 0; byte < sizeof(frames); ++byte)
        frames |= (uint32_t)archive[sizeof(prefix_magic) + byte] << (byte * 8);
    if (frames < 2)
        fail("invalid frame archive count");

    ZSTD_DCtx *context = ZSTD_createDCtx();
    if (context == NULL)
        fail("could not allocate Zstandard decoder");
    ZSTD_inBuffer input = {archive, archive_size, HEADER_BYTES};
    size_t frame_bytes = 0, written = 0;
    for (uint32_t frame = 0; frame < frames; ++frame) {
        unsigned long long size = ZSTD_getFrameContentSize(archive + input.pos, archive_size - input.pos);
        if (size == ZSTD_CONTENTSIZE_UNKNOWN || size == ZSTD_CONTENTSIZE_ERROR || size == 0)
            fail("invalid or missing Zstandard frame content size");
        if (frame == 0) {
            if (size > capacity / frames)
                fail("frame archive exceeds the output buffer");
            frame_bytes = (size_t)size;
        } else {
            if (size != frame_bytes)
                fail("archive has unequal frame lengths");
            if (!xored)
                check_zstd(ZSTD_DCtx_refPrefix(context, output + written - frame_bytes, frame_bytes));
        }

        ZSTD_outBuffer decoded = {output + written, frame_bytes, 0};
        size_t remaining;
        do {
            size_t previous_input = input.pos, previous_output = decoded.pos;
            remaining = check_zstd(ZSTD_decompressStream(context, &decoded, &input));
            if (remaining != 0 && input.pos == previous_input && decoded.pos == previous_output)
                fail("incomplete Zstandard frame in archive");
        } while (remaining != 0);
        if (decoded.pos != frame_bytes)
            fail("unexpected decoded Zstandard frame length");
        if (xored && frame != 0) {
            unsigned char *current = output + written;
            xor_frame(current, current, current - frame_bytes, frame_bytes);
        }
        written += decoded.pos;
    }

    if (input.pos != archive_size)
        fail("trailing bytes in frame archive");
    ZSTD_freeDCtx(context);
    return written;
}

static uint64_t now_ns(void)
{
    struct timespec time;
    if (clock_gettime(CLOCK_MONOTONIC, &time) != 0)
        fail("could not read monotonic clock");
    return (uint64_t)time.tv_sec * 1000000000 + (uint64_t)time.tv_nsec;
}

static int compare_times(const void *left, const void *right)
{
    uint64_t a = *(const uint64_t *)left;
    uint64_t b = *(const uint64_t *)right;
    return (a > b) - (a < b);
}

static double median_us(uint64_t samples[TIMING_SAMPLES])
{
    qsort(samples, TIMING_SAMPLES, sizeof(samples[0]), compare_times);
    return (double)samples[TIMING_SAMPLES / 2] / 1000.0;
}

int main(int argc, char **argv)
{
    bool xored = argc == 4 && strcmp(argv[3], "--xor-per-frame") == 0;
    if (argc != 3 && !xored)
        fail("usage: delta_zstd_prefix INPUT_PATH FRAME_COUNT [--xor-per-frame]");
    uint32_t frames = parse_frame_count(argv[2]);
    size_t size = 0;
    unsigned char *source = read_source(argv[1], frames, &size);
    size_t bound = check_zstd(ZSTD_compressBound(size / frames));
    if (bound > (SIZE_MAX - HEADER_BYTES) / frames)
        fail("archive buffer size overflow");
    size_t capacity = HEADER_BYTES + bound * frames;
    unsigned char *archive = allocate(capacity);
    unsigned char *restored = allocate(size);
    unsigned char *residual = xored ? allocate(size / frames) : NULL;

    size_t bytes = encode(source, size, frames, archive, capacity, residual);
    if (decode(archive, bytes, restored, size) != size || memcmp(source, restored, size) != 0)
        fail("frame archive warmup round-trip failed");

    uint64_t encode_ns[TIMING_SAMPLES], decode_ns[TIMING_SAMPLES];
    for (size_t sample = 0; sample < TIMING_SAMPLES; ++sample) {
        uint64_t start = now_ns();
        size_t encoded = encode(source, size, frames, archive, capacity, residual);
        encode_ns[sample] = now_ns() - start;
        if (encoded != bytes)
            fail("frame archive size changed between runs");

        start = now_ns();
        size_t decoded = decode(archive, bytes, restored, size);
        decode_ns[sample] = now_ns() - start;
        if (decoded != size || memcmp(source, restored, size) != 0)
            fail("frame archive timed round-trip failed");
    }

    printf("{\"bytes\":%zu,\"encode_us\":%.3f,\"decode_us\":%.3f,\"zstd_version\":\"%s\"}\n",
           bytes, median_us(encode_ns), median_us(decode_ns), ZSTD_versionString());
    free(source);
    free(archive);
    free(restored);
    free(residual);
    return EXIT_SUCCESS;
}
