/* SPDX-License-Identifier: MIT */
#include "video.h"
#include "display.h"
#ifdef UM_USE_MPP
#define MODULE_TAG "usbmon-video"
#include <rk_mpi.h>
#include <mpp_buffer.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

struct ready_frame { MppFrame frame; uint64_t output_us; };
#define VIDEO_SAME_IMAGE_PTS (1u << 10)

struct um_video {
    MppCtx ctx;
    MppApi *api;
    MppBufferGroup group;
    struct um_display *display;
    const struct um_geom *geom;
    pthread_t thread, presenter;
    pthread_mutex_t queue_lock;
    pthread_cond_t queue_changed;
    struct ready_frame queue[UM_HEVC_MAX_RESERVE + 2];
    unsigned head, count, reserve;
    bool input_done, presenter_started, queue_initialized;
    FILE *trace;
    unsigned marker_x, marker_y, marker_span;
    atomic_bool stop, failed, eos;
    unsigned submitted, previous_displayed;
    atomic_uint displayed;
    uint64_t bytes, previous_bytes, previous_ms;
    int last;
    uint8_t type;
};

static const char *codec_name(uint8_t type)
{
    return type == UM_TYPE_HEVC ? "HEVC" : "AVC";
}

static uint64_t video_clock_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static int show_frame(struct um_video *s, MppFrame frame, uint64_t decoded)
{
    if ((int)mpp_frame_get_width(frame) != s->geom->sw ||
        (int)mpp_frame_get_height(frame) != s->geom->sh) return -1;
    if (mpp_frame_get_info_change(frame)) {
        size_t bytes = mpp_frame_get_buf_size(frame);
        if (!bytes || bytes > (size_t)s->geom->sw * s->geom->sh * 5) return -1;
        if (!s->group && mpp_buffer_group_get_internal(&s->group, MPP_BUFFER_TYPE_DRM))
            return -1;
        if (mpp_buffer_group_limit_config(s->group, bytes, 24) ||
            s->api->control(s->ctx, MPP_DEC_SET_EXT_BUF_GROUP, s->group) ||
            s->api->control(s->ctx, MPP_DEC_SET_INFO_CHANGE_READY, NULL)) return -1;
        return 0;
    }
    MppBuffer buf = mpp_frame_get_buffer(frame);
    if (!buf || mpp_frame_get_errinfo(frame) || mpp_frame_get_discard(frame)) return -1;
    int fmt = mpp_frame_get_fmt(frame);
    if (fmt != MPP_FMT_YUV420SP) return -1;
    enum um_yuv_matrix matrix = mpp_frame_get_color_range(frame) == MPP_FRAME_RANGE_JPEG ?
        UM_BT601_FULL : mpp_frame_get_colorspace(frame) == MPP_FRAME_SPC_BT709 ?
        UM_BT709_LIMITED : UM_BT601_LIMITED;
    uint64_t dequeued = s->trace ? video_clock_us() : 0;
    int tag = (int)mpp_frame_get_pts(frame) & 1023;
    /* Optional source counter in the test pattern, sampled from decoded luma. */
    if (s->trace && s->marker_span) {
        const uint8_t *map = mpp_buffer_get_ptr(buf);
        if (map) {
            const uint8_t *row = map + s->marker_y * mpp_frame_get_hor_stride(frame);
            uint32_t code = 0;
            for (int i = 0; i < 32; i++)
                if (row[s->marker_x + (2u * i + 1u) * s->marker_span / 64u] > 128)
                    code |= UINT32_C(1) << i;
            if ((code >> 16) == 0xb64d) tag |= (int)(((code & 65535) + 1) << 10);
        }
    }
    uint64_t compose = s->trace ? video_clock_us() : 0;
    if (um_display_compose_video(s->display, mpp_buffer_get_fd(buf),
            mpp_frame_get_hor_stride(frame), mpp_frame_get_ver_stride(frame), fmt,
            s->geom, matrix)) return -1;
    uint64_t ready = s->trace ? video_clock_us() : 0;
    if (um_display_flip_tagged(s->display, tag)) return -1;
    if (s->trace) fprintf(s->trace, "D,%d,%llu,%llu,%llu,%llu,%llu\n", tag & 1023,
        (unsigned long long)decoded, (unsigned long long)dequeued, (unsigned long long)compose, (unsigned long long)ready,
        (unsigned long long)video_clock_us());
    atomic_fetch_add(&s->displayed, 1);
    return 0;
}

static uint64_t time_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

void um_video_report(struct um_video *s)
{
    uint64_t now = time_ms(), elapsed = now - s->previous_ms;
    if (elapsed < 5000) return;
    unsigned displayed = atomic_load(&s->displayed);
    um_info("usb=1 codec=%s submitted=%u rendered=%u (%.1f fps) payload=%.2f MB/s",
            codec_name(s->type), s->submitted, displayed, (displayed - s->previous_displayed) * 1000.0 / elapsed,
            (s->bytes - s->previous_bytes) / (1000.0 * elapsed));
    s->previous_displayed = displayed;
    s->previous_bytes = s->bytes;
    s->previous_ms = now;
}

/* Only decoded frames may be dropped. The decoder keeps every predictive reference. */
static void queue_frame(struct um_video *s, MppFrame frame, uint64_t output_us)
{
    pthread_mutex_lock(&s->queue_lock);
    const unsigned capacity = s->reserve + 2;
    if (s->count == capacity) {
        mpp_frame_deinit(&s->queue[s->head].frame);
        s->head = (s->head + 1) % capacity;
        --s->count;
    }
    unsigned tail = (s->head + s->count) % capacity;
    s->queue[tail] = (struct ready_frame){frame, output_us};
    ++s->count;
    pthread_cond_signal(&s->queue_changed);
    pthread_mutex_unlock(&s->queue_lock);
}

static void *present_loop(void *arg)
{
    struct um_video *s = arg;
    bool primed = false;
    uint64_t previous_output = 0;
    pthread_mutex_lock(&s->queue_lock);
    for (;;) {
        while (!s->count && !s->input_done) {
            pthread_cond_wait(&s->queue_changed, &s->queue_lock);
        }
        if (!s->count) break;
        uint64_t output_us = s->queue[s->head].output_us;
        bool after_idle = !previous_output || output_us > previous_output + 250000u;
        /* Show the first change on an idle desktop immediately. Build a small
         * reserve when motion resumes, without rebuffering on a late frame. */
        if (!after_idle && !primed && !s->input_done && s->count < s->reserve) {
            /* A static desktop may never send another frame. Bound initial delay. */
            uint64_t deadline = s->queue[s->head].output_us + (s->reserve - 1) * 16831u;
            struct timespec when = {deadline / 1000000u, (deadline % 1000000u) * 1000u};
            if (pthread_cond_timedwait(&s->queue_changed, &s->queue_lock, &when) == 0)
                continue;
        }
        primed = !after_idle;
        previous_output = output_us;
        struct ready_frame next = s->queue[s->head];
        s->head = (s->head + 1) % (s->reserve + 2);
        --s->count;
        pthread_mutex_unlock(&s->queue_lock);
        int bad = show_frame(s, next.frame, next.output_us);
        mpp_frame_deinit(&next.frame);
        pthread_mutex_lock(&s->queue_lock);
        if (bad) {
            atomic_store(&s->failed, true);
            break;
        }
    }
    pthread_mutex_unlock(&s->queue_lock);
    return NULL;
}

static void stop_presenter(struct um_video *s)
{
    if (!s->presenter_started) return;
    pthread_mutex_lock(&s->queue_lock);
    s->input_done = true;
    pthread_cond_signal(&s->queue_changed);
    pthread_mutex_unlock(&s->queue_lock);
    pthread_join(s->presenter, NULL);
    while (s->count) {
        mpp_frame_deinit(&s->queue[s->head].frame);
        s->head = (s->head + 1) % (s->reserve + 2);
        --s->count;
    }
    s->presenter_started = false;
}

static void *output_loop(void *arg)
{
    struct um_video *s = arg;
    while (!atomic_load(&s->stop) && !atomic_load(&s->failed)) {
        MppFrame frame = NULL;
        MPP_RET ret = s->api->decode_get_frame(s->ctx, &frame);
        if (!frame) {
            if (ret && ret != MPP_ERR_TIMEOUT && ret != MPP_NOK) break;
            if (!ret) usleep(1000);
            continue;
        }
        int end = mpp_frame_get_eos(frame);
        int bad = 0;
        if (!end || mpp_frame_get_buffer(frame)) {
            uint64_t decoded = (s->reserve || s->trace) ? video_clock_us() : 0;
            if (!mpp_frame_get_info_change(frame) && mpp_frame_get_buffer(frame) &&
                !mpp_frame_get_errinfo(frame) && !mpp_frame_get_discard(frame)) {
                /* NVENC may use a repeated image as a predictive reference.
                 * Decode it in sequence and omit only the redundant page flip. */
                if (!(mpp_frame_get_pts(frame) & VIDEO_SAME_IMAGE_PTS)) {
                    if (s->reserve) {
                        queue_frame(s, frame, decoded);
                        frame = NULL;
                    } else {
                        bad = show_frame(s, frame, decoded);
                    }
                }
            } else {
                if (s->reserve && !mpp_frame_get_info_change(frame)) bad = 1;
                else bad = show_frame(s, frame, decoded);
            }
        }
        if (frame) mpp_frame_deinit(&frame);
        if (bad) break;
        if (end) { atomic_store(&s->eos, 1); return NULL; }
    }
    if (!atomic_load(&s->stop)) {
        um_warn("%s decode or presentation failed; waiting for next IDR", codec_name(s->type));
        atomic_store(&s->failed, 1);
    }
    return NULL;
}

static void destroy(struct um_video *s)
{
    stop_presenter(s);
    if (s->queue_initialized) {
        pthread_cond_destroy(&s->queue_changed);
        pthread_mutex_destroy(&s->queue_lock);
    }
    if (s->ctx) { s->api->reset(s->ctx); mpp_destroy(s->ctx); }
    if (s->group) mpp_buffer_group_put(s->group);
    um_display_set_trace(s->display, NULL);
    if (s->trace) fclose(s->trace);
    free(s);
}

static void configure_trace_marker(struct um_video *s)
{
    /* Default marker in an extended desktop. A clone may have letterboxing. */
    if (s->geom->sw >= 272 && s->geom->sh >= 24) {
        s->marker_x = 16;
        s->marker_y = 20;
        s->marker_span = 256;
    }
    if (s->type != UM_TYPE_HEVC) return;
    int fd = open("/tmp/tspi-hevc-marker-roi", O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return;
    struct stat st;
    char text[64];
    ssize_t n = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) ? read(fd, text, sizeof(text) - 1) : 0;
    close(fd);
    if (n <= 0) return;
    text[n] = 0;
    unsigned x, y, span;
    if (sscanf(text, "%u %u %u", &x, &y, &span) == 3 &&
        x < (unsigned)s->geom->sw && y < (unsigned)s->geom->sh &&
        span >= 32 && span <= (unsigned)s->geom->sw - x) {
        s->marker_x = x;
        s->marker_y = y;
        s->marker_span = span;
    }
}

static struct um_video *open_video(struct um_display *display, const struct um_geom *geom, uint8_t type, unsigned reserve)
{
    struct um_video *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->display = display;
    s->geom = geom;
    s->last = -1;
    s->type = type;
    s->previous_ms = time_ms();
    RK_U32 split = 0, immediate = 1;
    RK_S64 timeout = 30;
    if (mpp_create(&s->ctx, &s->api) ||
        s->api->control(s->ctx, MPP_DEC_SET_PARSER_SPLIT_MODE, &split) ||
        s->api->control(s->ctx, MPP_SET_OUTPUT_TIMEOUT, &timeout) ||
        mpp_init(s->ctx, MPP_CTX_DEC, type == UM_TYPE_HEVC ? MPP_VIDEO_CodingHEVC : MPP_VIDEO_CodingAVC) ||
        s->api->control(s->ctx, MPP_DEC_SET_IMMEDIATE_OUT, &immediate))
        goto fail;
    /* Opt-in, RAM-backed timing capture. Never record frame contents. */
    const char *path = type == UM_TYPE_HEVC ? "/tmp/tspi-hevc-present.csv" : "/tmp/tspi-h264-present.csv";
    int fd = open(path, O_WRONLY | O_APPEND | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd >= 0) {
        struct stat st;
        if (!fstat(fd, &st) && S_ISREG(st.st_mode)) s->trace = fdopen(fd, "a");
        if (!s->trace) close(fd);
    }
    um_display_set_trace(display, s->trace);
    if (s->trace) configure_trace_marker(s);
    s->reserve = type == UM_TYPE_HEVC ? reserve : 0;
    if (s->reserve) {
        pthread_condattr_t attr;
        if (s->reserve > UM_HEVC_MAX_RESERVE || pthread_condattr_init(&attr)) goto fail;
        int rc = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
        if (!rc) {
            rc = pthread_mutex_init(&s->queue_lock, NULL);
            if (!rc) {
                rc = pthread_cond_init(&s->queue_changed, &attr);
                if (rc) pthread_mutex_destroy(&s->queue_lock);
            }
        }
        pthread_condattr_destroy(&attr);
        if (rc) goto fail;
        s->queue_initialized = true;
        if (pthread_create(&s->presenter, NULL, present_loop, s)) goto fail;
        s->presenter_started = true;
    }
    if (pthread_create(&s->thread, NULL, output_loop, s)) goto fail;
    um_info("%s Annex B -> MPP -> RGA -> DRM started", codec_name(type));
    return s;
fail:
    um_warn("could not start %s decoder", codec_name(type));
    destroy(s);
    return NULL;
}

static int submit(struct um_video *s, MppPacket packet)
{
    for (int i = 0; i < 250 && !atomic_load(&s->failed); ++i) {
        MPP_RET ret = s->api->decode_put_packet(s->ctx, packet);
        if (!ret) return 0;
        if (ret != MPP_ERR_BUFFER_FULL && ret != MPP_NOK && ret != MPP_ERR_TIMEOUT) break;
        usleep(1000);
    }
    return -1;
}

void um_video_close(struct um_video **stream)
{
    struct um_video *s = *stream;
    if (!s) return;
    MppPacket eos = NULL;
    if (!atomic_load(&s->failed) && !mpp_packet_init(&eos, NULL, 0)) {
        mpp_packet_set_eos(eos);
        if (!submit(s, eos))
            for (int i = 0; i < 300 && !atomic_load(&s->eos) && !atomic_load(&s->failed); ++i)
                usleep(1000);
        mpp_packet_deinit(&eos);
    }
    atomic_store(&s->stop, 1);
    pthread_join(s->thread, NULL);
    stop_presenter(s);
    um_display_drain(s->display);
    um_info("%s closed submitted=%u rendered=%u", codec_name(s->type), s->submitted, atomic_load(&s->displayed));
    destroy(s);
    *stream = NULL;
}

int um_video_receive(struct um_video **stream, struct um_display *display,
                   const struct um_geom *geom, const struct um_frame *frame, unsigned reserve)
{
    struct um_video *s = *stream;
    if (frame->width != geom->sw || frame->height != geom->sh) return -1;
    if (s && (s->type != frame->type || atomic_load(&s->failed) || ((s->last + 1) & 1023) != frame->id)) {
        um_warn("%s stream reset at frame %d -> %u", codec_name(s->type), s->last, frame->id);
        um_video_close(stream);
        s = NULL;
    }
    if (!s) {
        if (!um_video_starts_at_idr(frame->type, frame->data, frame->len)) return -1;
        s = *stream = open_video(display, geom, frame->type, reserve);
        if (!s) return -1;
    }
    MppPacket packet = NULL;
    if (mpp_packet_init(&packet, frame->data, frame->len)) return -1;
    mpp_packet_set_pts(packet, frame->id | (s->last >= 0 && frame->same_image ? VIDEO_SAME_IMAGE_PTS : 0));
    if (s->trace) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        fprintf(s->trace, "RX,%u,%zu,%d,%lld\n", frame->id, frame->len,
                um_video_starts_at_idr(frame->type, frame->data, frame->len),
                (long long)now.tv_sec * 1000000 + now.tv_nsec / 1000);
    }
    uint64_t start = s->trace ? video_clock_us() : 0;
    int ret = submit(s, packet);
    if (s->trace && frame->timing.complete_us) {
        uint64_t done = video_clock_us();
        const uint64_t *h = frame->timing.host;
        fprintf(s->trace, "T,%u,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n", frame->id,
            (unsigned long long)h[0], (unsigned long long)h[1], (unsigned long long)h[2],
            (unsigned long long)h[3], (unsigned long long)h[4], (unsigned long long)h[5],
            (unsigned long long)frame->timing.first_read_us, (unsigned long long)frame->timing.complete_us,
            (unsigned long long)start, (unsigned long long)done);
    }
    mpp_packet_deinit(&packet);
    if (ret) atomic_store(&s->failed, 1);
    else { s->last = frame->id; s->submitted++; s->bytes += frame->len; }
    return ret;
}
#else
void um_video_close(struct um_video **s) { (void)s; }
void um_video_report(struct um_video *s) { (void)s; }
int um_video_receive(struct um_video **s, struct um_display *d, const struct um_geom *g,
                   const struct um_frame *f, unsigned reserve)
{ (void)reserve; (void)s; (void)d; (void)g; (void)f; return -1; }
#endif
