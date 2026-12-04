/* In-memory C-Blosc2 Delta + Zstandard reference for equal-size raw frames. */
#define _POSIX_C_SOURCE 200809L
#include <blosc2.h>
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { TIMING_REPEATS = 7, METADATA_BYTES = 12, BLOSC_CLEVEL = 2, ZSTD_LEVEL = 3 };
static const char METALAYER[] = "equal-frames";

typedef struct {
    uint8_t *data;
    size_t size;
    uint32_t frames;
    uint32_t chunk_frames;
    uint32_t frame_bytes;
} Input;

typedef struct {
    blosc2_schunk *owner;
    uint8_t *data;
    int64_t size;
    bool needs_free;
} Frame;

static void fail(const char *message)
{
    fprintf(stderr, "%s\n", message);
    exit(EXIT_FAILURE);
}

static uint32_t parse_count(const char *text)
{
    char *end;
    errno = 0;
    unsigned long count = strtoul(text, &end, 10);
    if (*text == '-' || end == text || *end != '\0' || errno || count == 0 || count > UINT32_MAX)
        fail("frame counts must be positive 32-bit integers");
    return (uint32_t)count;
}

static Input load_input(const char *path, uint32_t frames, uint32_t chunk_frames)
{
    FILE *file = fopen(path, "rb");
    if (!file || fseek(file, 0, SEEK_END) != 0)
        fail("could not open or seek input");
    long length = ftell(file);
    if (length <= 0 || fseek(file, 0, SEEK_SET) != 0)
        fail("could not determine a nonzero input size");
    if ((uintmax_t)length % frames || chunk_frames > frames)
        fail("input must contain equal-sized frames and at least one full chunk");
    uintmax_t frame_bytes = (uintmax_t)length / frames;
    if (frame_bytes * chunk_frames > BLOSC2_MAX_BUFFERSIZE)
        fail("chunk exceeds the C-Blosc2 buffer limit");

    uint8_t *data = malloc((size_t)length);
    if (!data || fread(data, 1, (size_t)length, file) != (size_t)length || fclose(file) != 0)
        fail("could not read input");
    return (Input){data, (size_t)length, frames, chunk_frames, (uint32_t)frame_bytes};
}

static void write_u32(uint8_t *destination, uint32_t number)
{
    for (unsigned index = 0; index < 4; ++index)
        destination[index] = (uint8_t)(number >> (8 * (3 - index)));
}

static uint32_t read_u32(const uint8_t *source)
{
    uint32_t number = 0;
    for (unsigned index = 0; index < 4; ++index)
        number = (number << 8) | source[index];
    return number;
}

static Frame encode(const Input *input)
{
    blosc2_cparams compression = BLOSC2_CPARAMS_DEFAULTS;
    compression.compcode = BLOSC_ZSTD;
    /* C-Blosc2 maps levels below 9 to clevel * 2 - 1 for Zstandard. */
    compression.clevel = BLOSC_CLEVEL;
    compression.typesize = 1;
    compression.nthreads = 1;
    compression.blocksize = (int32_t)input->frame_bytes;
    compression.filters[BLOSC2_MAX_FILTERS - 1] = BLOSC_DELTA;
    blosc2_dparams decompression = BLOSC2_DPARAMS_DEFAULTS;
    decompression.nthreads = 1;
    blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
    storage.contiguous = true;
    storage.cparams = &compression;
    storage.dparams = &decompression;

    Frame frame = {0};
    frame.owner = blosc2_schunk_new(&storage);
    if (!frame.owner)
        fail("could not allocate the encoding super-chunk");

    uint8_t metadata[METADATA_BYTES];
    write_u32(metadata, input->frame_bytes);
    write_u32(metadata + 4, input->frames);
    write_u32(metadata + 8, input->chunk_frames);
    if (blosc2_meta_add(frame.owner, METALAYER, metadata, METADATA_BYTES) < 0)
        fail("could not store frame geometry");

    const size_t chunk_bytes = (size_t)input->frame_bytes * input->chunk_frames;
    for (size_t offset = 0; offset < input->size;) {
        size_t remaining = input->size - offset;
        size_t used = remaining < chunk_bytes ? remaining : chunk_bytes;
        if (blosc2_schunk_append_buffer(frame.owner, input->data + offset, (int32_t)used) < 0)
            fail("could not append a compressed chunk");
        offset += used;
    }

    frame.size = blosc2_schunk_to_buffer(frame.owner, &frame.data, &frame.needs_free);
    if (frame.size <= 0 || !frame.data)
        fail("could not serialize the contiguous super-chunk");
    return frame;
}

static void release_frame(Frame frame)
{
    if (frame.needs_free)
        free(frame.data);
    blosc2_schunk_free(frame.owner);
}

static int64_t decode(Frame frame, uint8_t *destination, size_t capacity, bool inspect_blocks)
{
    blosc2_schunk *reader = blosc2_schunk_from_buffer(frame.data, frame.size, false);
    if (!reader)
        fail("could not open the serialized super-chunk");
    blosc2_schunk_avoid_cframe_free(reader, true);

    uint8_t *metadata = NULL;
    int32_t metadata_size = 0;
    if (blosc2_meta_get(reader, METALAYER, &metadata, &metadata_size) < 0
        || metadata_size != METADATA_BYTES)
        fail("missing or malformed frame geometry");
    const uint32_t frame_bytes = read_u32(metadata);
    const uint32_t frames = read_u32(metadata + 4);
    const uint32_t chunk_frames = read_u32(metadata + 8);
    free(metadata);

    const uint64_t raw_bytes = (uint64_t)frame_bytes * frames;
    const uint64_t chunk_bytes = (uint64_t)frame_bytes * chunk_frames;
    if (raw_bytes != capacity || chunk_bytes == 0 || chunk_bytes > BLOSC2_MAX_BUFFERSIZE
        || reader->nbytes != (int64_t)capacity
        || reader->nchunks != (int64_t)(1U + (frames - 1U) / chunk_frames))
        fail("serialized geometry disagrees with the decoded size or chunk count");

    int64_t copied_chunks = 0;
    size_t offset = 0;
    for (int64_t index = 0; index < reader->nchunks; ++index) {
        size_t remaining = capacity - offset;
        int32_t expected = (int32_t)(remaining < chunk_bytes ? remaining : chunk_bytes);
        if (inspect_blocks) {
            uint8_t *chunk = NULL;
            bool needs_free = false;
            int packed = blosc2_schunk_get_chunk(reader, index, &chunk, &needs_free);
            int32_t block = 0;
            int32_t unpacked = 0;
            if (packed < BLOSC_MIN_HEADER_LENGTH || blosc2_cbuffer_sizes(chunk, &unpacked, NULL, &block) < 0
                || block != (int32_t)frame_bytes || unpacked != expected)
                fail("C-Blosc2 chunk did not use one frame per block");
            int flags = 0;
            size_t typesize = 0;
            blosc1_cbuffer_metainfo(chunk, &typesize, &flags);
            if (typesize != 1)
                fail("C-Blosc2 chunk did not use byte-wise Delta");
            if (flags & BLOSC_MEMCPYED)
                ++copied_chunks;
            else if (!(flags & BLOSC_DODELTA))
                fail("compressed C-Blosc2 chunk does not have the Delta flag");
            if (needs_free)
                free(chunk);
        }
        int decoded = blosc2_schunk_decompress_chunk(reader, index, destination + offset, expected);
        if (decoded != expected)
            fail("could not decode the expected chunk length");
        offset += (size_t)decoded;
    }

    blosc2_schunk_free(reader);
    if (offset != capacity)
        fail("decoded byte count does not match the serialized geometry");
    return copied_chunks;
}

static uint64_t now_ns(void)
{
    struct timespec time;
    if (clock_gettime(CLOCK_MONOTONIC, &time) != 0)
        fail("could not read the monotonic clock");
    return (uint64_t)time.tv_sec * UINT64_C(1000000000) + (uint64_t)time.tv_nsec;
}

static int compare_times(const void *left, const void *right)
{
    uint64_t a = *(const uint64_t *)left;
    uint64_t b = *(const uint64_t *)right;
    return (a > b) - (a < b);
}

static double median_us(uint64_t samples[TIMING_REPEATS])
{
    qsort(samples, TIMING_REPEATS, sizeof(samples[0]), compare_times);
    return samples[TIMING_REPEATS / 2] / 1000.0;
}

int main(int argc, char **argv)
{
    if (argc != 4)
        fail("usage: delta_blosc_bench INPUT_PATH FRAME_COUNT CHUNK_FRAMES");
    Input input = load_input(argv[1], parse_count(argv[2]), parse_count(argv[3]));
    uint8_t *restored = malloc(input.size);
    if (!restored)
        fail("could not allocate the decoded buffer");

    blosc2_init();
    blosc2_set_nthreads(1);
    Frame frame = encode(&input);
    int64_t copied_chunks = decode(frame, restored, input.size, true);
    if (memcmp(input.data, restored, input.size) != 0)
        fail("C-Blosc2 byte-exact round trip failed");

    uint64_t encode_times[TIMING_REPEATS];
    uint64_t decode_times[TIMING_REPEATS];
    for (int index = 0; index < TIMING_REPEATS; ++index) {
        uint64_t start = now_ns();
        Frame repeat = encode(&input);
        encode_times[index] = now_ns() - start;
        if (repeat.size != frame.size || memcmp(repeat.data, frame.data, (size_t)frame.size) != 0)
            fail("C-Blosc2 produced inconsistent serialized bytes");
        release_frame(repeat);

        start = now_ns();
        decode(frame, restored, input.size, false);
        decode_times[index] = now_ns() - start;
        if (memcmp(input.data, restored, input.size) != 0)
            fail("timed C-Blosc2 decode failed byte-exact verification");
    }

    printf("{\"bytes\":%" PRId64 ",\"encode_us\":%.3f,\"decode_us\":%.3f,"
           "\"block_bytes\":%" PRIu32 ",\"chunk_frames\":%" PRIu32 ",\"chunks\":%" PRId64 ","
           "\"copied_chunks\":%" PRId64 ",\"threads\":1,\"blosc_clevel\":%d,\"zstd_level\":%d,"
           "\"timing_repeats\":%d,"
           "\"blosc2_version\":\"%s\",\"verified\":true}\n",
           frame.size, median_us(encode_times), median_us(decode_times), input.frame_bytes,
           input.chunk_frames, frame.owner->nchunks, copied_chunks, BLOSC_CLEVEL, ZSTD_LEVEL, TIMING_REPEATS,
           blosc2_get_version_string());
    release_frame(frame);
    blosc2_destroy();
    free(restored);
    free(input.data);
    return 0;
}
