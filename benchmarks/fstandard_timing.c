/* Exercise the shipped codec with memory-backed streams to exclude disk I/O. */
#define main fstandard_cli_main
#include "../fstandard.c"
#undef main

#include <time.h>

enum { TIMING_SAMPLES = 7 };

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

static FILE *memory_input(void *data, size_t bytes)
{
    FILE *stream = fmemopen(data, bytes, "rb");
    if (stream == NULL)
        file_error("could not open in-memory input");
    return stream;
}

static FILE *memory_output(char **data, size_t *bytes)
{
    FILE *stream = open_memstream(data, bytes);
    if (stream == NULL)
        file_error("could not open in-memory output");
    return stream;
}

static void close_stream(FILE *stream)
{
    if (fclose(stream) != 0)
        file_error("could not close benchmark stream");
}

static size_t round_trip(unsigned char *raw, size_t raw_bytes, uint32_t frames,
                         uint64_t *encode_ns, uint64_t *decode_ns, const char *archive_path)
{
    char *archive = NULL, *restored = NULL;
    size_t archive_bytes = 0, restored_bytes = 0;
    FILE *input = memory_input(raw, raw_bytes);
    FILE *output = memory_output(&archive, &archive_bytes);

    uint64_t start = now_ns();
    encode_xor(input, output, raw_bytes, frames);
    close_stream(output);
    *encode_ns = now_ns() - start;
    close_stream(input);

    input = memory_input(archive, archive_bytes);
    output = memory_output(&restored, &restored_bytes);
    start = now_ns();
    decode(input, output);
    close_stream(output);
    *decode_ns = now_ns() - start;
    close_stream(input);

    if (restored_bytes != raw_bytes || memcmp(raw, restored, raw_bytes) != 0)
        fail("benchmark round-trip changed the original bytes");
    if (archive_path != NULL) {
        FILE *archive_file = fopen(archive_path, "wb");
        if (archive_file == NULL)
            file_error("could not open benchmark archive");
        write_bytes(archive_file, (unsigned char *)archive, archive_bytes);
        close_stream(archive_file);
    }
    free(restored);
    free(archive);
    return archive_bytes;
}

int main(int argc, char **argv)
{
    if (argc != 3 && argc != 4)
        fail("usage: fstandard_timing INPUT FRAMES [ARCHIVE]");
    uint32_t frames = parse_frame_count(argv[2]);
    struct stat input_info;
    FILE *input = open_input(argv[1], &input_info);
    if (input_info.st_size <= 0 || (uintmax_t)input_info.st_size > SIZE_MAX)
        fail("benchmark input is empty or too large");
    size_t raw_bytes = (size_t)input_info.st_size;
    unsigned char *raw = allocate(raw_bytes);
    if (read_bytes(input, raw, raw_bytes) != raw_bytes)
        fail("could not read the entire benchmark input");
    close_stream(input);

    uint64_t unused_encode, unused_decode;
    size_t archive_bytes = round_trip(raw, raw_bytes, frames, &unused_encode, &unused_decode,
                                      argc == 4 ? argv[3] : NULL);
    uint64_t encode_ns[TIMING_SAMPLES], decode_ns[TIMING_SAMPLES];
    for (size_t index = 0; index < TIMING_SAMPLES; ++index) {
        if (round_trip(raw, raw_bytes, frames, &encode_ns[index], &decode_ns[index], NULL) != archive_bytes)
            fail("benchmark archive size changed between runs");
    }
    printf("{\"bytes\":%zu,\"encode_us\":%.3f,\"decode_us\":%.3f,\"timing_repeats\":%d,\"verified\":true}\n",
           archive_bytes, median_us(encode_ns), median_us(decode_ns), TIMING_SAMPLES);
    free(raw);
    return EXIT_SUCCESS;
}
