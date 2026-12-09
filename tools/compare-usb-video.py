"""Compare physical USB video captures made with windows-avc-probe.py."""
import argparse
from bisect import bisect_left, bisect_right
from collections import Counter, defaultdict
import json
from pathlib import Path
import re
from statistics import mean, median

START, STOP = 5, 65
DURATION = STOP - START


def analyze(path):
    data = json.loads(path.read_text(encoding="utf-8"))
    times, base = data["source_times_s"], data["base"]
    if data["seconds"] < STOP or (data["width"], data["height"], data["qp"]) != (1920, 1080, 34):
        raise ValueError(f"{path}: unexpected capture settings or duration")
    first_id = base + bisect_left(times, START)
    stop_id = base + bisect_left(times, STOP)
    flips = [f for f in data["flips"] if first_id <= f[4] < stop_id]
    if not flips or not data["topology_restored"]:
        raise ValueError(f"{path}: missing marked flips or unrestored display topology")
    received = data["received"]
    rx_by_id = defaultdict(list)
    for wire, size, idr, ts in received:
        rx_by_id[wire].append(ts)
    wire, seq, sec, usec, source = flips[0]
    arrivals = rx_by_id[wire]
    flip_start = sec * 1_000_000 + usec
    i = bisect_right(arrivals, flip_start) - 1
    if i < 0 or flip_start - arrivals[i] > 1_000_000:
        raise ValueError(f"{path}: first measured flip did not match a received access unit")
    # The wire ID wraps every 1024 packets. Match the closest preceding arrival,
    # then count ALL endpoint payloads during 60 seconds of the board's clock.
    rx_start = arrivals[i] - round((times[source - base] - START) * 1_000_000)
    rx_end = rx_start + DURATION * 1_000_000
    if received[0][3] > rx_start or received[-1][3] < rx_end:
        raise ValueError(f"{path}: incomplete receiver trace")
    rx = [r for r in received if rx_start <= r[3] < rx_end]
    payload = sum(r[1] for r in rx)
    seen = {f[4] for f in flips}
    bins = Counter(int((times[source_id - base] - START) // 5) for source_id in seen)
    def stamp(flip):
        return flip[2] * 1_000_000 + flip[3]

    vblank_span = flips[-1][1] - seq
    flip_span = (stamp(flips[-1]) - flip_start) / 1_000_000
    unique_times, observed = [], set()
    for event in flips:
        if event[4] not in observed:
            observed.add(event[4])
            unique_times.append(stamp(event))
    intervals = sorted((b - a) / 1000 for a, b in zip(unique_times, unique_times[1:]))
    mode = data["panel_mode"]
    clock = int(re.search(r"real_clk\[(\d+)\]", mode)[1]) * 1000
    totals = [int(re.search(rf"{axis}:[^\n]*? (\d+)\s*$", mode, re.M)[1]) for axis in ("H","V")]
    return {
        "file": path.name, "codec": data["codec"], "qp": data["qp"], "source_seed": data["source_seed"],
        "scroll_px_s": data["scroll_px_s"], "source_frames": stop_id - first_id,
        "received_access_units": len(rx), "payload_bytes": payload,
        "usb_video_MB_s": round(payload / DURATION / 1e6, 4),
        "usb_payload_plus_frame_headers_MB_s": round((payload + 16 * len(rx)) / DURATION / 1e6, 4),
        "rx_clock_window_us": [rx_start, rx_end],
        "rx_wire_discontinuities": sum(b[0] != (a[0] + 1) % 1024 for a,b in zip(rx,rx[1:])),
        "received_IDR_units": sum(r[2] for r in rx),
        "distinct_source_ids_on_panel": len(seen), "missing_source_ids": stop_id - first_id - len(seen),
        "repeat_source_flips": len(flips) - len(seen), "unique_panel_fps": round(len(seen) / DURATION, 3),
        "five_second_fps": [bins[j] / 5 for j in range(DURATION // 5)],
        "unique_frame_p95_ms": round(intervals[(len(intervals) - 1) * 95 // 100], 3),
        "unique_frame_max_ms": round(max(intervals), 3),
        "observed_vblank_Hz": round(vblank_span / flip_span, 4),
        "panel_timing_Hz": round(clock / (totals[0] * totals[1]), 6),
        "topology_restored": data["topology_restored"]
    }


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("captures", type=Path, nargs="+")
    args = parser.parse_args()
    runs = [analyze(path) for path in args.captures]
    if {r["codec"] for r in runs} != {"avc", "hevc"}:
        parser.error("Supply captures of both AVC and HEVC")
    if len({(r["source_seed"], r["scroll_px_s"]) for r in runs}) != 1:
        raise ValueError("Different source patterns")
    summary = {"measurement": "1920x1080 high-detail Windows extended desktop. Middle 60 seconds per 70-second run. Count all Annex B payload bytes at the physical USB endpoint, decimal MB. Match distinct decoded source IDs to DRM page-flip completions. Host rendered at 60 Hz. Fixed QP34, P4, GOP60, zero B frames and lookahead. Equal QP does not match perceptual quality.", "runs": runs, "by_codec": {}}
    for codec in ("avc", "hevc"):
        selected = [r for r in runs if r["codec"] == codec]
        total_bytes = sum(r["payload_bytes"] for r in selected)
        total_frames = sum(r["distinct_source_ids_on_panel"] for r in selected)
        count = len(selected) * DURATION
        summary["by_codec"][codec] = {
            "runs": len(selected), "measured_s": count,
            "payload_MB_s": total_bytes / count / 1e6,
            "payload_bytes_per_distinct_panel_frame": total_bytes / total_frames,
            "unique_panel_fps": total_frames / count,
            "run_fps_range": [min(r["unique_panel_fps"] for r in selected), max(r["unique_panel_fps"] for r in selected)],
            "median_run_MB_s": median(r["usb_video_MB_s"] for r in selected),
            "lowest_five_second_fps": min(min(r["five_second_fps"]) for r in selected),
            "observed_vblank_Hz": mean(r["observed_vblank_Hz"] for r in selected)
        }
    a, h = (summary["by_codec"][key] for key in ("avc", "hevc"))
    for key, name in (("payload_MB_s", "bandwidth_saving_percent"),
                      ("payload_bytes_per_distinct_panel_frame", "saving_per_distinct_panel_frame_percent")):
        summary[name] = 100 * (1 - h[key] / a[key])
    args.output.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(summary["by_codec"], indent=2))
    print("Bandwidth saving (%)", round(summary["bandwidth_saving_percent"], 2))


if __name__ == "__main__":
    main()
