/* Play the bundled 2160x1080, 30 fps Annex B clip using the USB renderer.
 * SPDX-License-Identifier: MIT */
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include "display.h"
#include "video.h"

enum { CLIP_WIDTH = 2160, CLIP_HEIGHT = 1080, CLIP_FPS = 30 };
static volatile sig_atomic_t stopping;

static void stop(int sig)
{
    (void)sig;
    stopping = 1;
}

static int handoff(const char *path)
{
    return stopping || access(path, F_OK) == 0;
}

static uint64_t monotonic_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static uint8_t *read_clip(const char *path, size_t *length)
{
    FILE *fp = fopen(path, "rb");
    uint8_t *data = NULL;
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) == 0) {
        long bytes = ftell(fp);
        if (bytes > 0 && bytes <= 32 * 1024 * 1024 && fseek(fp, 0, SEEK_SET) == 0) {
            data = malloc((size_t)bytes);
            if (data && fread(data, 1, (size_t)bytes, fp) == (size_t)bytes)
                *length = (size_t)bytes;
            else {
                free(data);
                data = NULL;
            }
        }
    }
    fclose(fp);
    return data;
}

/* FFmpeg inserts an access unit delimiter at the beginning of each frame.
 * Start codes can be three or four bytes. H.264 escapes them inside payloads. */
static size_t next_aud(const uint8_t *data, size_t size, size_t from)
{
    for (size_t i = from; i + 3 < size; i++)
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1 && (data[i + 3] & 31) == 9)
            return i > 0 && data[i - 1] == 0 ? i - 1 : i;
    return size;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "Usage: %s <boot-clover.h264> <handoff-marker>\n", argv[0]);
        return 2;
    }
    signal(SIGTERM, stop);
    signal(SIGINT, stop);
    if (handoff(argv[2])) return 0;

    size_t size = 0;
    uint8_t *data = read_clip(argv[1], &size);
    if (!data || next_aud(data, size, 0) != 0) {
        um_err("cannot read an AVC clip with frame delimiters from %s", argv[1]);
        free(data);
        return 1;
    }
    struct um_config cfg;
    um_config_defaults(&cfg);
    um_config_load(&cfg, "/etc/tspi-usbmon.conf");
    int pw, ph, result = 1;
    struct um_display *display = um_display_open(&cfg, &pw, &ph);
    struct um_geom geom;
    if (!display || um_geom_init(&geom, CLIP_WIDTH, CLIP_HEIGHT, cfg.rotate, pw, ph) < 0)
        goto out;
    struct um_video *video = NULL;
    unsigned frames = 0;
    uint64_t start = monotonic_ns();
    um_info("boot clip starting on %dx%d", pw, ph);
    for (size_t begin = 0; begin < size && !handoff(argv[2]);) {
        size_t end = next_aud(data, size, begin + 4);
        uint64_t at = start + (uint64_t)frames * 1000000000 / CLIP_FPS;
        struct timespec when = {.tv_sec = at / 1000000000, .tv_nsec = at % 1000000000};
        int err;
        do { err = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &when, NULL); }
        while (err == EINTR && !stopping);
        if (handoff(argv[2])) break;
        struct um_frame frame = {
            .data = data + begin, .len = end - begin, .width = CLIP_WIDTH,
            .height = CLIP_HEIGHT, .type = UM_TYPE_AVC, .id = frames & 1023
        };
        if (err || um_video_receive(&video, display, &geom, &frame, 0) < 0) {
            um_err("boot playback failed at frame %u", frames);
            goto done;
        }
        frames++;
        begin = end;
    }
    result = 0;
done:
    um_video_close(&video);
    um_info("boot clip finished: %u frames in %.3f s", frames, (monotonic_ns() - start) / 1e9);
    /* The last DRM framebuffer stays on screen without decoding or flipping.
     * Exit on handoff, or release the screen if the USB service never starts. */
    while (!result && !handoff(argv[2]) && monotonic_ns() - start < UINT64_C(30000000000))
        usleep(30000);
    um_geom_fini(&geom);
out:
    if (display) um_display_close(display);
    free(data);
    return result;
}
