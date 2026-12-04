/* Browser bridge for the native benchmark codecs.
 *
 * Encoders return an archive allocated with malloc; callers own the result.
 * Decoders write to a caller-supplied buffer. All four entry points return
 * the number of bytes processed, or -1 on invalid input or a codec error.
 */

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <blosc2.h>
#include <zstd.h>

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#define FRAMEZ_EXPORT EMSCRIPTEN_KEEPALIVE
#else
#define FRAMEZ_EXPORT
#endif


enum {
    BLOSC_LEVEL = 2,
    BLOSC_CHUNK_FRAMES = 16,
    BLOSC_METADATA_BYTES = 12,
    PREFIX_HEADER_BYTES = 8,
    ZSTD_LEVEL = 3,
};

static const char frame_geometry[] = "equal-frames";
static const unsigned char prefix_magic[] = {'Z', 'P', 'R', '1'};

static bool valid_input(const unsigned char *input, int bytes, int frames)
{
    return input != NULL && frames >= 2 && bytes >= frames && bytes % frames == 0;
}

static void write_u32_be(unsigned char *destination, uint32_t value)
{
    for (unsigned byte = 0; byte < 4; ++byte)
        destination[byte] = (unsigned char)(value >> (8 * (3 - byte)));
}

static uint32_t read_u32_be(const unsigned char *source)
{
    uint32_t value = 0;
    for (unsigned byte = 0; byte < 4; ++byte)
        value = (value << 8) | source[byte];
    return value;
}

static void init_blosc(void)
{
    static bool initialized = false;
    if (!initialized) {
        blosc2_init();
        blosc2_set_nthreads(1);
        initialized = true;
    }
}

FRAMEZ_EXPORT int framez_blosc_encode(const unsigned char *input, int bytes, int frames,
                                     unsigned char **result)
{
    if (result == NULL)
        return -1;
    *result = NULL;
    if (!valid_input(input, bytes, frames))
        return -1;

    int32_t frame_bytes = bytes / frames;
    uint64_t chunk_bytes = (uint64_t)frame_bytes * BLOSC_CHUNK_FRAMES;
    if (chunk_bytes > BLOSC2_MAX_BUFFERSIZE)
        return -1;

    init_blosc();
    blosc2_cparams compression = BLOSC2_CPARAMS_DEFAULTS;
    compression.compcode = BLOSC_ZSTD;
    compression.clevel = BLOSC_LEVEL;
    compression.typesize = 1;
    compression.nthreads = 1;
    compression.blocksize = frame_bytes;
    compression.filters[BLOSC2_MAX_FILTERS - 1] = BLOSC_DELTA;
    blosc2_dparams decompression = BLOSC2_DPARAMS_DEFAULTS;
    decompression.nthreads = 1;
    blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
    storage.contiguous = true;
    storage.cparams = &compression;
    storage.dparams = &decompression;

    blosc2_schunk *archive = blosc2_schunk_new(&storage);
    if (archive == NULL)
        return -1;
    int encoded = -1;
    unsigned char metadata[BLOSC_METADATA_BYTES];
    write_u32_be(metadata, (uint32_t)frame_bytes);
    write_u32_be(metadata + 4, (uint32_t)frames);
    write_u32_be(metadata + 8, BLOSC_CHUNK_FRAMES);
    if (blosc2_meta_add(archive, frame_geometry, metadata, sizeof(metadata)) < 0)
        goto done;

    for (int offset = 0; offset < bytes;) {
        int32_t remaining = bytes - offset;
        int32_t used = (uint64_t)remaining < chunk_bytes ? remaining : (int32_t)chunk_bytes;
        if (blosc2_schunk_append_buffer(archive, input + offset, used) < 0)
            goto done;
        offset += used;
    }

    unsigned char *serial = NULL;
    bool caller_owns_serial = false;
    int64_t serial_size = blosc2_schunk_to_buffer(archive, &serial, &caller_owns_serial);
    if (serial != NULL && serial_size > 0 && serial_size <= INT_MAX) {
        if (caller_owns_serial) {
            *result = serial;
            serial = NULL;
        } else {
            *result = malloc((size_t)serial_size);
            if (*result != NULL)
                memcpy(*result, serial, (size_t)serial_size);
        }
        if (*result != NULL)
            encoded = (int)serial_size;
    }
    if (caller_owns_serial)
        free(serial);

done:
    blosc2_schunk_free(archive);
    return encoded;
}

FRAMEZ_EXPORT int framez_blosc_decode(const unsigned char *packed, int bytes,
                                     unsigned char *destination, int expected)
{
    if (packed == NULL || destination == NULL || bytes <= 0 || expected <= 0)
        return -1;

    init_blosc();
    /* The pinned library only reads the cframe; its legacy API takes uint8_t*. */
    blosc2_schunk *archive = blosc2_schunk_from_buffer((uint8_t *)packed, bytes, false);
    if (archive == NULL)
        return -1;
    blosc2_schunk_avoid_cframe_free(archive, true);

    int decoded = -1;
    unsigned char *metadata = NULL;
    int32_t length = 0;
    if (blosc2_meta_get(archive, frame_geometry, &metadata, &length) < 0
        || metadata == NULL || length != BLOSC_METADATA_BYTES)
        goto done;

    uint32_t frame_bytes = read_u32_be(metadata);
    uint32_t frames = read_u32_be(metadata + 4);
    uint32_t chunk_frames = read_u32_be(metadata + 8);
    uint64_t chunk_bytes = (uint64_t)frame_bytes * chunk_frames;
    if (frame_bytes == 0 || frames < 2 || chunk_frames != BLOSC_CHUNK_FRAMES
        || chunk_bytes > BLOSC2_MAX_BUFFERSIZE || (uint64_t)frame_bytes * frames != (uint64_t)expected
        || archive->nbytes != expected || blosc2_schunk_frame_len(archive) != bytes
        || archive->nchunks != (int64_t)(1U + (frames - 1U) / chunk_frames))
        goto done;

    int offset = 0;
    for (int64_t chunk = 0; chunk < archive->nchunks; ++chunk) {
        int32_t remaining = expected - offset;
        int32_t used = (uint64_t)remaining < chunk_bytes ? remaining : (int32_t)chunk_bytes;
        int written = blosc2_schunk_decompress_chunk(archive, chunk, destination + offset, used);
        if (written != used)
            goto done;
        offset += written;
    }
    if (offset == expected)
        decoded = expected;

done:
    free(metadata);
    blosc2_schunk_free(archive);
    return decoded;
}

FRAMEZ_EXPORT int framez_prefix_encode(const unsigned char *input, int bytes, int frames,
                                      unsigned char **result)
{
    if (result == NULL)
        return -1;
    *result = NULL;
    if (!valid_input(input, bytes, frames))
        return -1;

    size_t frame_bytes = (size_t)(bytes / frames);
    size_t bound = ZSTD_compressBound(frame_bytes);
    if (ZSTD_isError(bound) || bound > (INT_MAX - PREFIX_HEADER_BYTES) / (size_t)frames)
        return -1;
    size_t capacity = PREFIX_HEADER_BYTES + bound * (size_t)frames;
    unsigned char *archive = malloc(capacity);
    ZSTD_CCtx *context = ZSTD_createCCtx();
    int encoded = -1;
    if (archive == NULL || context == NULL)
        goto done;

    if (ZSTD_isError(ZSTD_CCtx_setParameter(context, ZSTD_c_compressionLevel, ZSTD_LEVEL))
        || ZSTD_isError(ZSTD_CCtx_setParameter(context, ZSTD_c_nbWorkers, 0))
        || ZSTD_isError(ZSTD_CCtx_setParameter(context, ZSTD_c_contentSizeFlag, 1))
        || ZSTD_isError(ZSTD_CCtx_setParameter(context, ZSTD_c_checksumFlag, 0)))
        goto done;

    memcpy(archive, prefix_magic, sizeof(prefix_magic));
    for (unsigned byte = 0; byte < 4; ++byte)
        archive[sizeof(prefix_magic) + byte] = (unsigned char)((uint32_t)frames >> (byte * 8));
    size_t position = PREFIX_HEADER_BYTES;
    for (size_t offset = 0; offset < (size_t)bytes; offset += frame_bytes) {
        if (offset != 0 && ZSTD_isError(ZSTD_CCtx_refPrefix(context, input + offset - frame_bytes, frame_bytes)))
            goto done;
        size_t used = ZSTD_compress2(context, archive + position, capacity - position,
                                     input + offset, frame_bytes);
        if (ZSTD_isError(used))
            goto done;
        position += used;
    }
    *result = archive;
    archive = NULL;
    encoded = (int)position;

done:
    free(archive);
    ZSTD_freeCCtx(context);
    return encoded;
}

FRAMEZ_EXPORT int framez_prefix_decode(const unsigned char *packed, int bytes,
                                      unsigned char *destination, int expected)
{
    if (packed == NULL || destination == NULL || bytes < PREFIX_HEADER_BYTES || expected <= 0
        || memcmp(packed, prefix_magic, sizeof(prefix_magic)) != 0)
        return -1;
    uint32_t frames = 0;
    for (unsigned byte = 0; byte < 4; ++byte)
        frames |= (uint32_t)packed[sizeof(prefix_magic) + byte] << (8 * byte);
    if (frames < 2 || frames > (uint32_t)expected || (uint32_t)expected % frames != 0)
        return -1;

    ZSTD_DCtx *context = ZSTD_createDCtx();
    if (context == NULL)
        return -1;
    int decoded = -1;
    size_t frame_bytes = (uint32_t)expected / frames;
    ZSTD_inBuffer input = {packed, (size_t)bytes, PREFIX_HEADER_BYTES};
    for (uint32_t frame = 0; frame < frames; ++frame) {
        unsigned char *current = destination + frame * frame_bytes;
        unsigned long long size = ZSTD_getFrameContentSize(
            (const unsigned char *)input.src + input.pos, input.size - input.pos
        );
        if (size != frame_bytes || (frame != 0
            && ZSTD_isError(ZSTD_DCtx_refPrefix(context, current - frame_bytes, frame_bytes))))
            goto done;

        ZSTD_outBuffer output = {current, frame_bytes, 0};
        size_t remaining;
        do {
            size_t previous_input = input.pos, previous_output = output.pos;
            remaining = ZSTD_decompressStream(context, &output, &input);
            if (ZSTD_isError(remaining) || (remaining != 0
                && input.pos == previous_input && output.pos == previous_output))
                goto done;
        } while (remaining != 0);
        if (output.pos != frame_bytes)
            goto done;
    }
    if (input.pos == input.size)
        decoded = expected;

done:
    ZSTD_freeDCtx(context);
    return decoded;
}
