/* Build:
 * cc -O3 -std=c11 -Wall -Wextra -Wpedantic -Werror standard_video_timing.c $(pkg-config --cflags --libs libavformat libavcodec libavutil) -o standard_video_timing
 */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
#include <libavutil/error.h>
#include <libavutil/imgutils.h>
#include <libavutil/mem.h>


enum { TIMING_SAMPLES = 3, IO_BUFFER_BYTES = 32768 };

typedef enum { FFV1, X264 } Method;

typedef struct {
    int width;
    int height;
    AVRational fps;
    size_t frame_bytes;
    size_t size;
    uint8_t *raw;
    uint8_t *restored;
} Clip;

typedef struct {
    uint8_t *data;
    int size;
} Container;

typedef struct {
    const uint8_t *data;
    int size;
    int position;
} MemoryInput;

static void fail(const char *message)
{
    fprintf(stderr, "%s\n", message);
    exit(EXIT_FAILURE);
}

static void require(const void *pointer)
{
    if (pointer == NULL)
        fail("could not allocate or find an FFmpeg resource");
}

static int check(int result, const char *operation)
{
    if (result < 0) {
        char detail[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(result, detail, sizeof(detail));
        fprintf(stderr, "%s failed: %s\n", operation, detail);
        exit(EXIT_FAILURE);
    }
    return result;
}

static int positive_int(const char *argument)
{
    if (*argument == '\0' || argument[strspn(argument, "0123456789")] != '\0')
        fail("geometry and frame rate must be positive integers");
    errno = 0;
    unsigned long value = strtoul(argument, NULL, 10);
    if (errno != 0 || value == 0 || value > INT_MAX)
        fail("geometry and frame rate must be positive integers");
    return (int)value;
}

static Clip load_clip(char **argv)
{
    Clip clip = {
        .width = positive_int(argv[2]),
        .height = positive_int(argv[3]),
        .fps = {positive_int(argv[4]), positive_int(argv[5])},
    };
    if (clip.width % 2 != 0 || clip.height % 2 != 0)
        fail("YUV420P input requires even dimensions");
    clip.frame_bytes = (size_t)check(
        av_image_get_buffer_size(AV_PIX_FMT_YUV420P, clip.width, clip.height, 1),
        "av_image_get_buffer_size"
    );

    FILE *file = fopen(argv[1], "rb");
    if (file == NULL || fseek(file, 0, SEEK_END) != 0)
        fail("could not open or seek raw video input");
    long length = ftell(file);
    if (length <= 0 || fseek(file, 0, SEEK_SET) != 0 || (size_t)length % clip.frame_bytes != 0)
        fail("input must contain complete YUV420P frames");
    clip.size = (size_t)length;
    clip.raw = malloc(clip.size);
    clip.restored = malloc(clip.size);
    require(clip.raw);
    require(clip.restored);
    if (fread(clip.raw, 1, clip.size, file) != clip.size || fclose(file) != 0)
        fail("could not read raw video input");
    return clip;
}

static AVCodecContext *open_encoder(Method method, AVFormatContext *mux, const Clip *clip)
{
    const AVCodec *codec = avcodec_find_encoder_by_name(method == FFV1 ? "ffv1" : "libx264");
    require(codec);
    AVCodecContext *encoder = avcodec_alloc_context3(codec);
    require(encoder);
    encoder->width = clip->width;
    encoder->height = clip->height;
    encoder->pix_fmt = AV_PIX_FMT_YUV420P;
    encoder->framerate = clip->fps;
    encoder->time_base = av_inv_q(clip->fps);
    encoder->thread_count = 1;
    encoder->flags |= AV_CODEC_FLAG_BITEXACT;
    if (mux->oformat->flags & AVFMT_GLOBALHEADER)
        encoder->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    AVDictionary *options = NULL;
    if (method == FFV1) {
        encoder->level = 3;
        encoder->slices = 4;
        encoder->gop_size = 12;
        check(av_dict_set(&options, "coder", "range_tab", 0), "set FFV1 coder");
        check(av_dict_set(&options, "context", "1", 0), "set FFV1 context");
        check(av_dict_set(&options, "slicecrc", "1", 0), "set FFV1 slice CRC");
    } else {
        check(av_dict_set(&options, "qp", "0", 0), "set libx264 QP");
        check(av_dict_set(&options, "preset", "medium", 0), "set libx264 preset");
    }
    check(avcodec_open2(encoder, codec, &options), "open video encoder");
    if (av_dict_count(options) != 0)
        fail("video encoder did not consume all requested options");
    av_dict_free(&options);
    return encoder;
}

static void copy_to_frame(const Clip *clip, AVFrame *frame, const uint8_t *raw)
{
    for (int plane = 0; plane < 3; ++plane) {
        int width = plane == 0 ? clip->width : clip->width / 2;
        int height = plane == 0 ? clip->height : clip->height / 2;
        av_image_copy_plane(frame->data[plane], frame->linesize[plane], raw, width, width, height);
        raw += (size_t)width * height;
    }
}

static void write_packets(AVCodecContext *encoder, AVFormatContext *mux, AVStream *stream,
                          AVPacket *packet)
{
    int result;
    while ((result = avcodec_receive_packet(encoder, packet)) >= 0) {
        packet->stream_index = stream->index;
        if (packet->duration == 0)
            packet->duration = 1;
        av_packet_rescale_ts(packet, encoder->time_base, stream->time_base);
        check(av_interleaved_write_frame(mux, packet), "write Matroska packet");
    }
    if (result != AVERROR(EAGAIN) && result != AVERROR_EOF)
        check(result, "receive compressed video packet");
}

static Container encode(const Clip *clip, Method method)
{
    AVFormatContext *mux = NULL;
    check(avformat_alloc_output_context2(&mux, NULL, "matroska", NULL), "allocate Matroska muxer");
    mux->flags |= AVFMT_FLAG_BITEXACT;
    check(avio_open_dyn_buf(&mux->pb), "open output memory stream");
    AVCodecContext *encoder = open_encoder(method, mux, clip);

    AVStream *stream = avformat_new_stream(mux, NULL);
    require(stream);
    stream->time_base = encoder->time_base;
    stream->avg_frame_rate = clip->fps;
    check(avcodec_parameters_from_context(stream->codecpar, encoder), "copy encoder parameters");
    /* Match the CLI's progressive, limited-range YUV420P track metadata. */
    stream->codecpar->field_order = AV_FIELD_PROGRESSIVE;
    stream->codecpar->color_range = AVCOL_RANGE_MPEG;
    check(av_dict_set(&stream->metadata, "encoder", method == FFV1 ? "Lavc ffv1" : "Lavc libx264", 0),
          "set Matroska encoder tag");
    check(avformat_write_header(mux, NULL), "write Matroska header");

    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    require(packet);
    require(frame);
    frame->format = encoder->pix_fmt;
    frame->width = clip->width;
    frame->height = clip->height;
    frame->duration = 1;
    check(av_frame_get_buffer(frame, 32), "allocate video frame buffer");

    for (size_t offset = 0; offset < clip->size; offset += clip->frame_bytes) {
        frame->pts = (int64_t)(offset / clip->frame_bytes);
        check(av_frame_make_writable(frame), "prepare writable video frame");
        copy_to_frame(clip, frame, clip->raw + offset);
        check(avcodec_send_frame(encoder, frame), "submit video frame");
        write_packets(encoder, mux, stream, packet);
    }
    check(avcodec_send_frame(encoder, NULL), "flush video encoder");
    write_packets(encoder, mux, stream, packet);
    check(av_write_trailer(mux), "write Matroska trailer");
    Container container = {0};
    container.size = check(avio_close_dyn_buf(mux->pb, &container.data), "close output memory stream");
    mux->pb = NULL;

    av_packet_free(&packet);
    av_frame_free(&frame);
    avcodec_free_context(&encoder);
    avformat_free_context(mux);
    return container;
}

static int read_memory(void *opaque, uint8_t *buffer, int count)
{
    MemoryInput *input = opaque;
    int remaining = input->size - input->position;
    if (remaining == 0)
        return AVERROR_EOF;
    count = count < remaining ? count : remaining;
    memcpy(buffer, input->data + input->position, (size_t)count);
    input->position += count;
    return count;
}

static int64_t seek_memory(void *opaque, int64_t offset, int whence)
{
    MemoryInput *input = opaque;
    whence &= ~AVSEEK_FORCE;
    if (whence == AVSEEK_SIZE)
        return input->size;

    int64_t base = 0;
    if (whence == SEEK_CUR)
        base = input->position;
    else if (whence == SEEK_END)
        base = input->size;
    else if (whence != SEEK_SET)
        return AVERROR(EINVAL);
    if (offset < -base || offset > input->size - base)
        return AVERROR(EINVAL);
    input->position = (int)(base + offset);
    return input->position;
}

static void copy_from_frame(const Clip *clip, const AVFrame *frame, uint8_t *raw)
{
    if (frame->width != clip->width || frame->height != clip->height
        || frame->format != AV_PIX_FMT_YUV420P)
        fail("video decoded with a different geometry or pixel format");
    for (int plane = 0; plane < 3; ++plane) {
        int width = plane == 0 ? clip->width : clip->width / 2;
        int height = plane == 0 ? clip->height : clip->height / 2;
        av_image_copy_plane(raw, width, frame->data[plane], frame->linesize[plane], width, height);
        raw += (size_t)width * height;
    }
}

static void read_frames(const Clip *clip, AVCodecContext *decoder, AVFrame *frame, size_t *written)
{
    int result;
    while ((result = avcodec_receive_frame(decoder, frame)) >= 0) {
        if (*written == clip->size)
            fail("video decoded with too many frames");
        copy_from_frame(clip, frame, clip->restored + *written);
        *written += clip->frame_bytes;
        av_frame_unref(frame);
    }
    if (result != AVERROR(EAGAIN) && result != AVERROR_EOF)
        check(result, "receive decoded video frame");
}

static void decode(const Clip *clip, Container container)
{
    MemoryInput input = {container.data, container.size, 0};
    uint8_t *buffer = av_malloc(IO_BUFFER_BYTES);
    require(buffer);
    AVIOContext *io = avio_alloc_context(buffer, IO_BUFFER_BYTES, 0, &input,
                                        read_memory, NULL, seek_memory);
    require(io);
    AVFormatContext *demux = avformat_alloc_context();
    require(demux);
    demux->pb = io;
    demux->flags |= AVFMT_FLAG_CUSTOM_IO;
    const AVInputFormat *format = av_find_input_format("matroska");
    require(format);
    check(avformat_open_input(&demux, NULL, format, NULL), "open input Matroska");

    const AVCodec *codec = NULL;
    int stream_index = check(
        av_find_best_stream(demux, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0), "find Matroska video"
    );
    AVCodecContext *decoder = avcodec_alloc_context3(codec);
    require(decoder);
    AVStream *stream = demux->streams[stream_index];
    check(avcodec_parameters_to_context(decoder, stream->codecpar), "read decoder parameters");
    decoder->pkt_timebase = stream->time_base;
    decoder->thread_count = 1;
    check(avcodec_open2(decoder, codec, NULL), "open video decoder");
    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    require(packet);
    require(frame);

    size_t written = 0;
    int result;
    while ((result = av_read_frame(demux, packet)) >= 0) {
        if (packet->stream_index == stream_index) {
            check(avcodec_send_packet(decoder, packet), "submit video packet");
            read_frames(clip, decoder, frame, &written);
        }
        av_packet_unref(packet);
    }
    if (result != AVERROR_EOF)
        check(result, "read Matroska packet");
    check(avcodec_send_packet(decoder, NULL), "flush video decoder");
    read_frames(clip, decoder, frame, &written);
    if (written != clip->size)
        fail("video decoded with too few frames");

    av_packet_free(&packet);
    av_frame_free(&frame);
    avcodec_free_context(&decoder);
    avformat_close_input(&demux);
    av_freep(&io->buffer);
    avio_context_free(&io);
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

static void verify_and_release(const Clip *clip, Container container)
{
    if (memcmp(clip->raw, clip->restored, clip->size) != 0)
        fail("video failed byte-exact YUV420P round-trip");
    av_free(container.data);
}

static void benchmark(const Clip *clip, Method method)
{
    Container warmup = encode(clip, method);
    decode(clip, warmup);
    int bytes = warmup.size;
    verify_and_release(clip, warmup);

    uint64_t encode_ns[TIMING_SAMPLES], decode_ns[TIMING_SAMPLES];
    for (size_t sample = 0; sample < TIMING_SAMPLES; ++sample) {
        uint64_t start = now_ns();
        Container container = encode(clip, method);
        encode_ns[sample] = now_ns() - start;
        if (container.size != bytes)
            fail("video container size changed between runs");

        start = now_ns();
        decode(clip, container);
        decode_ns[sample] = now_ns() - start;
        verify_and_release(clip, container);
    }
    qsort(encode_ns, TIMING_SAMPLES, sizeof(encode_ns[0]), compare_times);
    qsort(decode_ns, TIMING_SAMPLES, sizeof(decode_ns[0]), compare_times);
    printf("%s{\"id\":\"%s\",\"bytes\":%d,\"encode_us\":%.3f,\"decode_us\":%.3f}",
           method == FFV1 ? "" : ",\n",
           method == FFV1 ? "ffv1" : "x264_lossless", bytes,
           (double)encode_ns[TIMING_SAMPLES / 2] / 1000.0,
           (double)decode_ns[TIMING_SAMPLES / 2] / 1000.0);
}

int main(int argc, char **argv)
{
    if (argc != 6)
        fail("usage: standard_video_timing INPUT_PATH WIDTH HEIGHT FPS_NUM FPS_DEN");
    av_log_set_level(AV_LOG_ERROR);
    Clip clip = load_clip(argv);
    printf("{\"raw_bytes\":%zu,\"rows\":[\n", clip.size);
    benchmark(&clip, FFV1);
    benchmark(&clip, X264);
    puts("\n]}");
    free(clip.raw);
    free(clip.restored);
    return EXIT_SUCCESS;
}
