/*
 * udisp frame protocol parser (16-byte header + payload).
 *
 * Header layout (little endian), identical to the ESP32-P4 reference firmware:
 *   0..1   crc16      (unused by both host drivers, kept for compatibility)
 *   2      type       3 = JPEG, 4 = Annex B AVC, 5 = Annex B HEVC, 0xff = end
 *   3      cmd
 *   4..5   x
 *   6..7   y
 *   8..9   width
 *   10..11 height
 *   12..15 (frame_id & 0x3ff) | (payload_length << 10)
 *
 * SPDX-License-Identifier: MIT
 */
#include "usbmon.h"

#include <string.h>

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

bool um_hdr_parse(const uint8_t raw[UM_HDR_SIZE], uint32_t limit, struct um_frame_hdr *out)
{
    struct um_frame_hdr h;
    uint32_t packed;

    if (!raw)
        return false;

    h.type = raw[2];
    h.cmd = raw[3];
    h.x = le16(raw + 4);
    h.y = le16(raw + 6);
    h.width = le16(raw + 8);
    h.height = le16(raw + 10);
    packed = le32(raw + 12);
    h.id = (uint16_t)(packed & 0x3ffu);
    h.payload = packed >> 10;

    if (h.type == UM_TYPE_END) {
        if (h.payload != 0)
            return false;
        if (out)
            *out = h;
        return true;
    }

    if (h.type != UM_TYPE_JPEG && !um_is_video(h.type))
        return false;
    if (um_is_video(h.type)) {
        uint8_t cmd = h.type == UM_TYPE_HEVC ? UM_HEVC_ANNEX_B : UM_AVC_ANNEX_B;
        if (h.type == UM_TYPE_HEVC && (h.cmd == UM_HEVC_TIMED || h.cmd == UM_HEVC_TIMED_REPEAT)) {
            if (h.payload < UM_TIMING_BYTES + 5u) return false;
        } else if (h.cmd != cmd && !(h.type == UM_TYPE_HEVC && h.cmd == UM_HEVC_REPEAT)) return false;
        if (h.x || h.y) return false;
    }
    if (h.width < 8 || h.height < 8 || h.width > UM_MAX_DIM || h.height > UM_MAX_DIM)
        return false;
    if (h.x >= h.width || h.y >= h.height)
        return false;
    if (h.payload < (h.type == UM_TYPE_JPEG ? 128u : 5u) || h.payload > limit)
        return false;

    if (out)
        *out = h;
    return true;
}

/* Start decoding only at an IDR with all of its in-band parameter sets. */
bool um_video_starts_at_idr(uint8_t type, const uint8_t *data, size_t size)
{
    bool vps = false, sps = false, pps = false;
    for (size_t i = 0; i + 3 < size; ++i) {
        if (data[i] || data[i + 1] || data[i + 2] != 1) continue;
        uint8_t header = data[i + 3];
        if (header & 0x80) return false;
        if (type == UM_TYPE_HEVC) {
            if (i + 4 >= size || !(data[i + 4] & 7)) return false;
            unsigned nal = (header >> 1) & 63;
            if (nal <= 31) return (nal == 19 || nal == 20) && vps && sps && pps;
            if (nal == 32) vps = true;
            if (nal == 33) sps = true;
            if (nal == 34) pps = true;
        } else if (type == UM_TYPE_AVC) {
            unsigned nal = header & 31;
            if (nal >= 1 && nal <= 5) return nal == 5 && sps && pps;
            if (nal == 7) sps = true;
            if (nal == 8) pps = true;
        } else {
            return false;
        }
        i += 2;
    }
    return false;
}

void um_proto_init(struct um_proto *p, uint32_t limit)
{
    memset(p, 0, sizeof(*p));
    p->limit = limit;
}

void um_proto_reset(struct um_proto *p)
{
    p->have = 0;
}

enum um_proto_result um_proto_scan(struct um_proto *p, const uint8_t *data, size_t len,
                                   size_t *used, struct um_frame_hdr *out)
{
    *used = 0;

    while (*used < len) {
        size_t need = UM_HDR_SIZE - p->have;
        size_t avail = len - *used;
        size_t n = need < avail ? need : avail;

        memcpy(p->hdr + p->have, data + *used, n);
        p->have += n;
        *used += n;

        if (p->have < UM_HDR_SIZE)
            return UM_PROTO_NEED_MORE;

        if (um_hdr_parse(p->hdr, p->limit, out)) {
            p->have = 0;
            p->frames++;
            return UM_PROTO_HEADER;
        }

        /*
         * Invalid header: drop one byte and try again. This recovers from a
         * host that was unplugged in the middle of a frame or from a stray
         * short packet without losing the next valid header.
         */
        memmove(p->hdr, p->hdr + 1, UM_HDR_SIZE - 1);
        p->have = UM_HDR_SIZE - 1;
        p->resyncs++;
        return UM_PROTO_RESYNC;
    }

    return UM_PROTO_NEED_MORE;
}
