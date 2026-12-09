"""Match Windows capture and USB receiver clocks to the RK3566 DRM page-flip events."""
import bisect
from collections import Counter, defaultdict
import json
import math
from pathlib import Path
import statistics
import sys

import numpy as np


def percent(samples):
    if not len(samples):
        return {}
    p50, p95, p99 = np.percentile(samples, [50, 95, 99])
    values = (p50, p95, p99, max(samples), np.mean(samples))
    return {name: round(float(n), 3) for name, n in zip(("p50", "p95", "p99", "max", "mean"), values)}


def calibration(data):
    def anchor(exchanges):
        fastest = sorted(exchanges, key=lambda r: r[2] - r[0])[:9]
        midpoint = statistics.median((begin + end) / 2 for begin, _, end in fastest)
        offset = statistics.median(board - (begin + end) / 2 for begin, board, end in fastest)
        half_rtt_ms = max(end - begin for begin, _, end in fastest) / 2e6
        return midpoint, offset, half_rtt_ms

    x1, y1, error1 = anchor(data["clock_before"])
    x2, y2, error2 = anchor(data["clock_after"])
    slope = (y2 - y1) / (x2 - x1)

    def host_ns_to_board_us(ns):
        return (ns + y1 + (ns - x1) * slope) / 1000

    return host_ns_to_board_us, {
        "before_half_RTT_ms": round(error1, 3), "after_half_RTT_ms": round(error2, 3),
        "clock_drift_ppm": round(slope * 1e6, 3),
    }


def index(records, timestamp_col):
    by_wire = defaultdict(list)
    for record in records:
        by_wire[record[0]].append((record[timestamp_col], record))
    for entries in by_wire.values():
        entries.sort(key=lambda item: item[0])
    return by_wire


def prior(by_wire, wire, time_us):
    # The 10-bit ID wraps in about 17 seconds at 60 fps.
    entries = by_wire[wire]
    pos = bisect.bisect_right(entries, time_us, key=lambda item: item[0]) - 1
    if pos >= 0 and time_us - entries[pos][0] < 900_000:
        return entries[pos][1]
    return None


def flip_time(event):
    return event[2] * 1_000_000 + event[3]


def analyze(path, pooled=None):
    data = json.loads(path.read_text(encoding="utf-8"))
    if not data["topology_restored"] or data["codec"] != "hevc":
        raise ValueError(f"{path}: expected a complete, clock-calibrated HEVC capture")
    times = data["source_times_s"]
    base = data["base"]
    origin = data["source_clock_origin_s"]
    host_hz = data["host_qpc_hz"]
    to_board, error = calibration(data)
    qpc_us = lambda tick: to_board(tick * 1e9 / host_hz)
    low, high = 5, round(data["seconds"]) - 5
    span = high - low
    if span < 5:
        raise ValueError("Need a full five-second bin after warm-up and cool-down")
    start, end = (to_board((origin + offset) * 1e9) for offset in (low, high))
    source_count = bisect.bisect_left(times, high) - bisect.bisect_left(times, low)
    flips = sorted(data["flips"], key=flip_time)
    ref1, ref2 = (min(flips, key=lambda f: abs(flip_time(f) - t)) for t in (start, end))
    panel_hz = (ref2[1] - ref1[1]) * 1e6 / (flip_time(ref2) - flip_time(ref1))

    def first_vblank(boundary, ref):
        return ref[1] + math.ceil((boundary - flip_time(ref)) * panel_hz / 1e6)

    slots = first_vblank(end, ref2) - first_vblank(start, ref1)
    previous = next((f[-1] for f in reversed(flips) if flip_time(f) < start), None)
    window = [f for f in flips if start <= flip_time(f) < end]
    marked = [f for f in window if base <= f[-1] < base + len(times)]
    if not data["timings"]:
        if "_Time1" in data["configuration"].splitlines()[0] or not marked:
            raise ValueError(f"{path}: missing expected frame records")
        seen = {previous}
        new = []
        for flip in marked:
            if flip[-1] not in seen:
                new.append(flip)
                seen.add(flip[-1])
        bins = [sum(start + i*1e6 <= flip_time(f) < start + (i+5)*1e6 for f in new) / 5
                for i in range(0, span-4, 5)]
        transfers = [r for r in data["received"] if start <= r[3] < end]
        latency = [(flip_time(f) - to_board((origin + times[f[-1]-base]) * 1e9)) / 1000 for f in marked]
        return {
            "file": path.name, "mode": "HEVC normal USB packets (0xa2/negotiated 0xa4), board-only presentation trace",
            "configuration": data["configuration"].splitlines()[0], "configured_qp": data.get("qp"), "seconds": span,
            "clock_calibration": error, "marked_flips": len(marked), "unmarked_flips": len(window)-len(marked),
            "coverage": len(marked) / len(window), "input_frames": source_count, "app_source_fps": source_count/span,
            "vblank_hz": panel_hz, "vblank_slots": slots, "unique_frames": len(new),
            "unique_panel_fps": len(new)/span, "missed_refreshes": slots-len(new),
            "same_source_flips": len(marked)-len(new), "worst_5s_fps": min(bins), "fps_5s": bins,
            "usb_payload_MB_s": sum(r[1] for r in transfers)/span/1e6, "endpoint_fps": len(transfers)/span,
            "stage_ms": {"app_to_scanout": percent(latency)}, "topology_restored": data["topology_restored"],
        }
    submitted = index(data["timings"], 8)
    decoded = index(data["decoded"], 1)
    received = index(data["received"], 3)
    rows = []
    stages = defaultdict(list)
    for event in marked:
        wire, sequence, _, _, source = event
        flip = flip_time(event)
        # D is emitted after drmModePageFlip returns. A scheduler delay can put
        # its final userspace timestamp just after the interrupt timestamp.
        output = prior(decoded, wire, flip + 3000)
        if output is None:
            continue
        packet = prior(submitted, wire, output[1])
        rx = prior(received, wire, output[1])
        if packet is None or rx is None:
            continue
        _, acquire, capture, encode, send, _, os_id, first, complete, submit, accepted = packet
        acquired, captured, encoded, sent = map(qpc_us, (acquire, capture, encode, send))
        produced = to_board((origin + times[source - base]) * 1e9)
        ready = output[1]
        dequeued = ready if len(output) == 5 else output[2]
        compose, composed, queued = output[-3:]
        intervals_us = {
            "app_to_acquire": acquired - produced, "capture": captured - acquired,
            "encode": encoded - captured, "prepare_send": sent - encoded,
            "usb": complete - sent, "usb_to_first_chunk": first - sent, "usb_remaining": complete - first,
            "rx_to_submit": submit - complete, "submit_API": accepted - submit,
            "MPP_submit_to_output": ready - submit, "decoded_playout_queue": dequeued - ready,
            "marker_overhead": compose - dequeued, "RGA": composed - compose,
            "wait_prev_flip_and_queue": queued - composed, "queue_to_scanout": flip - queued,
            "RGA_done_to_scanout": flip - composed, "acquire_to_scanout": flip - acquired,
            "app_to_scanout": flip - produced,
        }
        for name, value in intervals_us.items():
            stages[name].append(value / 1000)
        rows.append(dict(source=source, sequence=sequence, flip=flip, acquired=acquired,
                         direct=bool(os_id & (1 << 32)), exact=bool(os_id & (1 << 33)),
                         os_id=os_id & 0xffffffff, idr=bool(rx[2]), size=rx[1],
                         usb=(complete - sent) / 1000))
    if not rows:
        raise ValueError(f"{path}: no complete frame matched a physical flip")

    unique, seen = [], {previous}
    for row in rows:
        if row["source"] not in seen:
            unique.append(row)
            seen.add(row["source"])
    gaps = [b["sequence"] - a["sequence"] - 1 for a, b in zip(unique, unique[1:])]
    # Count full five-second windows on the physical display clock.
    bins = [sum(start + i*1e6 <= row["flip"] < start + (i+5)*1e6 for row in unique) / 5
            for i in range(0, span-4, 5)]
    idrs = [r for r in rows if r["idr"]]
    inter = [r for r in rows if not r["idr"]]
    if pooled is not None:
        for name, values in stages.items():
            pooled[name].extend(values)
        pooled["IDR_usb"].extend(r["usb"] for r in idrs)
        pooled["P_usb"].extend(r["usb"] for r in inter)

    packets = [r for r in data["timings"] if start <= qpc_us(r[1]) < end]
    transfers = [r for r in data["received"] if start <= r[3] < end]
    targets = np.diff([r[5] for r in packets]) * 1000 / host_hz
    acquired = np.array([qpc_us(r[1]) for r in packets])
    encoded = np.array([qpc_us(r[3]) for r in packets])
    near_idr = sum(gap for i, gap in enumerate(gaps, 1) if gap > 0 and
                   any(r["idr"] for r in unique[max(0, i-2):i+2]))
    return {
        "file": path.name, "configuration": data["configuration"].splitlines()[0], "configured_qp": data.get("qp"),
        "n": len(rows), "marked_flips": len(marked), "coverage": len(rows) / len(marked),
        "seconds": span, "clock_calibration": error, "input_frames": source_count,
        "direct_gpu_fraction": sum(r["direct"] for r in rows) / len(rows),
        "exact_compare_fraction": sum(r["exact"] for r in rows) / len(rows),
        "app_source_fps": source_count / span, "host_sent_fps": len(packets) / span,
        "nvenc_frame_avg_qp_histogram": dict(Counter((r[6] >> 36) & 63 for r in packets if r[6] & (1 << 35))),
        "host_marked_repeated_images": sum(bool(r[6] & (1 << 34)) for r in packets),
        "endpoint_fps": len(transfers) / span, "usb_payload_MB_s": sum(r[1] for r in transfers) / span / 1e6,
        "unique_frames": len(unique), "unique_panel_fps": len(unique) / span, "vblank_hz": panel_hz,
        "vblank_slots": slots, "missed_refreshes": slots - len(unique),
        "same_source_flips": len(rows) - len(unique), "unmarked_flips": len(window) - len(marked),
        "jumps": dict(Counter(gaps)), "worst_5s_fps": min(bins), "fps_5s": bins,
        "host_acquire_interval_ms": percent(np.diff(acquired) / 1000),
        "host_encode_end_to_next_acquire_ms": percent((acquired[1:] - encoded[:-1]) / 1000),
        "os_target_interval_ms": percent(targets), "os_target_gaps_over_24ms": int(sum(targets > 24)),
        "stage_ms": {name: percent(samples) for name, samples in stages.items()},
        "idr": {"count": len(idrs), "bytes": percent([r["size"] for r in idrs]),
                "usb_ms": percent([r["usb"] for r in idrs])},
        "p_frame": {"bytes": percent([r["size"] for r in inter]), "usb_ms": percent([r["usb"] for r in inter])},
        "missed_slots_at_or_near_IDR": near_idr, "topology_restored": data["topology_restored"],
    }


if __name__ == "__main__":
    for filename in sys.argv[1:]:
        path = Path(filename)
        result = analyze(path)
        path.with_suffix(".summary.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
        print(path.name, "fps", result["unique_panel_fps"], "miss", result["missed_refreshes"],
              "5s", result["worst_5s_fps"], "coverage", result["coverage"], "clock", result["clock_calibration"])
        print({k: (v["p50"], v["p95"]) for k, v in result["stage_ms"].items()})
