/* Fstandard: ordinary Zstandard, or independent Zstandard-compressed XOR frames.
 *
 * ZXR1 format: four magic bytes, a little-endian uint32 frame count, and that
 * many complete Zstandard frames with their content sizes. The first carries
 * raw bytes. Each subsequent frame carries the bytewise XOR with the previous
 * raw frame, in the exact layout used by delta_zstd_prefix --xor-per-frame.
 */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <zstd.h>


enum {
    ZSTD_LEVEL = 3,
    COUNT_BYTES = 4,
    MAX_ZSTD_FRAME_HEADER_BYTES = 18,
    MAX_XOR_FRAME_BYTES = 64 * 1024 * 1024,
};

static const unsigned char xor_magic[] = {'Z', 'X', 'R', '1'};
static char *pending_output;

typedef struct {
    FILE *file;
    size_t capacity;
    unsigned char *buffer;
    ZSTD_inBuffer input;
} Reader;

static _Noreturn void fail(const char *message)
{
    fprintf(stderr, "Fstandard: %s\n", message);
    exit(EXIT_FAILURE);
}

static _Noreturn void file_error(const char *operation)
{
    perror(operation);
    exit(EXIT_FAILURE);
}

static void cleanup_output(void)
{
    if (pending_output != NULL) {
        unlink(pending_output);
        free(pending_output);
    }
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
        fail("could not allocate codec buffer");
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

static FILE *open_input(const char *path, struct stat *info)
{
    int descriptor = open(path, O_RDONLY | O_NONBLOCK);
    if (descriptor < 0 || fstat(descriptor, info) != 0)
        file_error("Fstandard: open input");
    if (!S_ISREG(info->st_mode) || info->st_size < 0)
        fail("input must be a regular file");
    FILE *file = fdopen(descriptor, "rb");
    if (file == NULL)
        file_error("Fstandard: open input stream");
    return file;
}

static void check_destination(const char *path, const struct stat *input)
{
    struct stat destination;
    if (stat(path, &destination) != 0) {
        if (errno != ENOENT)
            file_error("Fstandard: inspect destination");
        return;
    }
    if (input->st_dev == destination.st_dev && input->st_ino == destination.st_ino)
        fail("input and output refer to the same file");
}

static FILE *open_output(const char *path)
{
    static const char suffix[] = ".fstandard.XXXXXX";
    const char *separator = strrchr(path, '/');
    size_t directory = separator == NULL ? 0 : (size_t)(separator - path) + 1;
    if (directory > SIZE_MAX - sizeof(suffix))
        fail("destination path is too long");
    char *temporary = (char *)allocate(directory + sizeof(suffix));
    memcpy(temporary, path, directory);
    memcpy(temporary + directory, suffix, sizeof(suffix));

    int descriptor = mkstemp(temporary);
    if (descriptor < 0)
        file_error("Fstandard: create temporary output");
    pending_output = temporary;
    FILE *file = fdopen(descriptor, "wb");
    if (file == NULL)
        file_error("Fstandard: open output stream");
    return file;
}

static size_t read_bytes(FILE *file, unsigned char *buffer, size_t count)
{
    size_t size = fread(buffer, 1, count, file);
    if (ferror(file))
        file_error("Fstandard: read input");
    return size;
}

static void write_bytes(FILE *file, const unsigned char *buffer, size_t count)
{
    if (fwrite(buffer, 1, count, file) != count)
        file_error("Fstandard: write output");
}

static ZSTD_CCtx *create_encoder(void)
{
    ZSTD_CCtx *context = ZSTD_createCCtx();
    if (context == NULL)
        fail("could not allocate Zstandard encoder");
    check_zstd(ZSTD_CCtx_setParameter(context, ZSTD_c_compressionLevel, ZSTD_LEVEL));
    check_zstd(ZSTD_CCtx_setParameter(context, ZSTD_c_nbWorkers, 0));
    check_zstd(ZSTD_CCtx_setParameter(context, ZSTD_c_contentSizeFlag, 1));
    check_zstd(ZSTD_CCtx_setParameter(context, ZSTD_c_checksumFlag, 0));
    return context;
}

static void xor_frame(unsigned char *output, const unsigned char *frame,
                      const unsigned char *previous, size_t size)
{
    for (size_t byte = 0; byte < size; ++byte)
        output[byte] = frame[byte] ^ previous[byte];
}

static void encode_xor(FILE *input, FILE *output, unsigned long long size, uint32_t frames)
{
    if (size == 0 || size % frames != 0)
        fail("input must contain the requested number of nonempty equal-size frames");
    if (size / frames > MAX_XOR_FRAME_BYTES)
        fail("a ZXR1 frame cannot exceed 64 MiB");
    size_t frame_bytes = (size_t)(size / frames);
    size_t capacity = check_zstd(ZSTD_compressBound(frame_bytes));
    unsigned char *current = allocate(frame_bytes);
    unsigned char *previous = allocate(frame_bytes);
    unsigned char *residual = allocate(frame_bytes);
    unsigned char *packed = allocate(capacity);
    ZSTD_CCtx *context = create_encoder();

    write_bytes(output, xor_magic, sizeof(xor_magic));
    unsigned char count[COUNT_BYTES];
    for (size_t byte = 0; byte < sizeof(count); ++byte)
        count[byte] = (unsigned char)(frames >> (byte * 8));
    write_bytes(output, count, sizeof(count));

    for (uint32_t frame = 0; frame < frames; ++frame) {
        if (read_bytes(input, current, frame_bytes) != frame_bytes)
            fail("input ended before all expected frames");
        const unsigned char *plain = current;
        if (frame != 0) {
            xor_frame(residual, current, previous, frame_bytes);
            plain = residual;
        }
        size_t encoded = check_zstd(ZSTD_compress2(context, packed, capacity, plain, frame_bytes));
        write_bytes(output, packed, encoded);

        unsigned char *swap = previous;
        previous = current;
        current = swap;
    }
    if (read_bytes(input, current, 1) != 0)
        fail("input grew while reading frames");

    ZSTD_freeCCtx(context);
    free(packed);
    free(residual);
    free(previous);
    free(current);
}

static void encode_zstd(FILE *input, FILE *output, unsigned long long size)
{
    size_t source_capacity = ZSTD_CStreamInSize(), packed_capacity = ZSTD_CStreamOutSize();
    unsigned char *source = allocate(source_capacity);
    unsigned char *packed = allocate(packed_capacity);
    ZSTD_CCtx *context = create_encoder();
    check_zstd(ZSTD_CCtx_setPledgedSrcSize(context, size));

    bool end;
    do {
        size_t length = read_bytes(input, source, source_capacity);
        end = length < source_capacity;
        ZSTD_inBuffer plain = {source, length, 0};
        size_t remaining;
        do {
            ZSTD_outBuffer frame = {packed, packed_capacity, 0};
            remaining = check_zstd(ZSTD_compressStream2(
                context, &frame, &plain, end ? ZSTD_e_end : ZSTD_e_continue
            ));
            write_bytes(output, packed, frame.pos);
        } while (end ? remaining != 0 : plain.pos != plain.size);
    } while (!end);

    ZSTD_freeCCtx(context);
    free(packed);
    free(source);
}

static size_t available(const Reader *reader)
{
    return reader->input.size - reader->input.pos;
}

static void refill(Reader *reader)
{
    size_t retained = available(reader);
    memmove(reader->buffer, reader->buffer + reader->input.pos, retained);
    size_t added = read_bytes(reader->file, reader->buffer + retained, reader->capacity - retained);
    reader->input = (ZSTD_inBuffer){reader->buffer, retained + added, 0};
}

static size_t decode_step(Reader *reader, ZSTD_DCtx *context, ZSTD_outBuffer *output)
{
    if (available(reader) == 0)
        refill(reader);
    size_t before_input = reader->input.pos, before_output = output->pos;
    size_t remaining = check_zstd(ZSTD_decompressStream(context, output, &reader->input));
    if (remaining != 0 && reader->input.pos == before_input && output->pos == before_output)
        fail("incomplete or oversized Zstandard frame");
    return remaining;
}

static void decode_xor(Reader *reader, ZSTD_DCtx *context, FILE *output)
{
    unsigned char count[COUNT_BYTES];
    if (read_bytes(reader->file, count, sizeof(count)) != sizeof(count))
        fail("incomplete ZXR1 archive header");
    uint32_t frames = 0;
    for (size_t byte = 0; byte < sizeof(count); ++byte)
        frames |= (uint32_t)count[byte] << (byte * 8);
    if (frames < 2)
        fail("invalid ZXR1 frame count");

    size_t frame_bytes = 0;
    unsigned char *current = NULL, *previous = NULL;
    for (uint32_t frame = 0; frame < frames; ++frame) {
        if (available(reader) < MAX_ZSTD_FRAME_HEADER_BYTES)
            refill(reader);
        unsigned long long length = ZSTD_getFrameContentSize(
            reader->buffer + reader->input.pos, available(reader)
        );
        if (length == ZSTD_CONTENTSIZE_UNKNOWN || length == ZSTD_CONTENTSIZE_ERROR
            || length == 0 || length > MAX_XOR_FRAME_BYTES)
            fail("invalid or oversized ZXR1 frame content size");
        if (frame == 0) {
            frame_bytes = (size_t)length;
            current = allocate(frame_bytes);
            previous = allocate(frame_bytes);
        } else if (length != frame_bytes) {
            fail("ZXR1 frames have different content sizes");
        }

        ZSTD_outBuffer decoded = {current, frame_bytes, 0};
        while (decode_step(reader, context, &decoded) != 0) {
            /* A native frame may span multiple input chunks. */
        }
        if (decoded.pos != frame_bytes)
            fail("ZXR1 frame did not decode to its declared size");

        if (frame != 0)
            xor_frame(current, current, previous, frame_bytes);
        write_bytes(output, current, frame_bytes);
        unsigned char *swap = previous;
        previous = current;
        current = swap;
    }

    if (available(reader) == 0)
        refill(reader);
    if (available(reader) != 0)
        fail("trailing bytes in ZXR1 archive");
    free(previous);
    free(current);
}

static void decode_zstd(Reader *reader, ZSTD_DCtx *context, FILE *output)
{
    size_t capacity = ZSTD_DStreamOutSize();
    unsigned char *plain = allocate(capacity);
    refill(reader);
    if (available(reader) == 0)
        fail("empty input has no Zstandard frame");

    while (available(reader) != 0) {
        size_t remaining;
        do {
            ZSTD_outBuffer decoded = {plain, capacity, 0};
            remaining = decode_step(reader, context, &decoded);
            write_bytes(output, plain, decoded.pos);
        } while (remaining != 0);
        if (available(reader) == 0)
            refill(reader);
    }
    free(plain);
}

static void decode(FILE *input, FILE *output)
{
    unsigned char magic[sizeof(xor_magic)];
    bool xored = read_bytes(input, magic, sizeof(magic)) == sizeof(magic)
        && memcmp(magic, xor_magic, sizeof(magic)) == 0;
    if (!xored && fseeko(input, 0, SEEK_SET) != 0)
        file_error("Fstandard: rewind input");

    ZSTD_DCtx *context = ZSTD_createDCtx();
    if (context == NULL)
        fail("could not allocate Zstandard decoder");
    Reader reader = {.file = input, .capacity = ZSTD_DStreamInSize()};
    reader.buffer = allocate(reader.capacity);
    if (xored)
        decode_xor(&reader, context, output);
    else
        decode_zstd(&reader, context, output);

    free(reader.buffer);
    ZSTD_freeDCtx(context);
}

int main(int argc, char **argv)
{
    static const char usage[] = "usage: Fstandard encode [--frames N] INPUT OUTPUT\n"
                                "       Fstandard decode INPUT OUTPUT";
    if (argc == 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        puts(usage);
        return EXIT_SUCCESS;
    }
    bool encoding = argc > 1 && strcmp(argv[1], "encode") == 0;
    bool decoding = argc > 1 && strcmp(argv[1], "decode") == 0;
    uint32_t frames = 0;
    if (encoding && argc == 6 && strcmp(argv[2], "--frames") == 0)
        frames = parse_frame_count(argv[3]);
    else if ((!encoding && !decoding) || argc != 4)
        fail(usage);

    const char *input_path = argv[argc - 2], *output_path = argv[argc - 1];
    struct stat input_info;
    FILE *input = open_input(input_path, &input_info);
    check_destination(output_path, &input_info);
    if (atexit(cleanup_output) != 0)
        fail("could not register temporary output cleanup");
    FILE *output = open_output(output_path);

    if (decoding)
        decode(input, output);
    else if (frames != 0)
        encode_xor(input, output, (unsigned long long)input_info.st_size, frames);
    else
        encode_zstd(input, output, (unsigned long long)input_info.st_size);

    if (fclose(input) != 0)
        file_error("Fstandard: close input");
    if (fclose(output) != 0)
        file_error("Fstandard: close temporary output");
    check_destination(output_path, &input_info);
    if (rename(pending_output, output_path) != 0)
        file_error("Fstandard: replace destination");
    free(pending_output);
    pending_output = NULL;
    return EXIT_SUCCESS;
}
