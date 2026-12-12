"""Measure device GPU load during the four Android render benchmark scenes."""

import argparse
import itertools
import json
from pathlib import Path
import subprocess
import sys
import time
import uuid

from benchmark import shell


def render(adb, folder, name, cap):
    subprocess.run([sys.executable, "-X", "utf8", str(Path(__file__).with_name("benchmark.py")),
                    "--adb", adb[0], "--serial", adb[2], "--suite", "render",
                    "--frame-cap", str(cap), "--repeats", "1",
                    "--output", str(folder / (name + ".json")),
                    "--markdown", str(folder / (name + ".md"))], check=True)


def busy_percent(raw):
    windows = []
    for line, _ in itertools.groupby(raw.splitlines()):
        busy, total = map(int, line.split())
        if total > 0:
            windows.append((busy, total))
    if len(windows) < 19:
        raise ValueError(f"Only {len(windows)} valid KGSL windows, expected at least 19")
    start = (len(windows) - 19 + 1) // 2
    selected = windows[start:start + 19]
    return 100 * sum(b for b, _ in selected) / sum(t for _, t in selected)


def measure_busy(adb, folder, cap):
    name = f"kgsl-{cap}"
    raw = folder / (name + ".txt")
    command = "for i in $(seq 1 55); do cat /sys/class/kgsl/kgsl-3d0/gpubusy || exit 1; sleep 0.5; done"
    with raw.open("wb") as output, subprocess.Popen([*adb, "shell", command], stdout=output) as sampler:
        render(adb, folder, name, cap)
        if sampler.wait():
            raise RuntimeError("Could not read KGSL gpubusy")
    return busy_percent(raw.read_text())


def capture(adb, folder):
    remote = f"/data/misc/perfetto-traces/ellen-{uuid.uuid4().hex}.perfetto-trace"
    trace = folder / "gpu.perfetto-trace"
    config = Path(__file__).with_name("gpu.pbtxt").read_text(encoding="utf-8")
    with (folder / "producer.log").open("wb") as log, subprocess.Popen(
            [*adb, "shell", "cd /data/local/tmp && timeout 38 ./agi_launch_producer"],
            stdout=log, stderr=subprocess.STDOUT) as producer:
        time.sleep(3)
        if producer.poll() is not None or "gpu.counters" not in shell(adb, "perfetto", "--query"):
            raise RuntimeError("GPU producer unavailable. Check AGI validation and producer.log")
        with subprocess.Popen([*adb, "shell", "-T", "perfetto", "--txt", "-c", "-", "-o", remote],
                              stdin=subprocess.PIPE) as recorder:
            recorder.stdin.write(config.encode())
            recorder.stdin.close()
            time.sleep(0.5)
            if recorder.poll() is not None:
                raise RuntimeError("Perfetto failed to start")
            render(adb, folder, "traced", 0)
            if recorder.wait():
                raise RuntimeError("Perfetto recording failed")
        subprocess.run([*adb, "pull", remote, str(trace)], check=True)
        shell(adb, "rm", "-f", remote)
    return trace


def analyze(trace):
    from perfetto.trace_processor import TraceProcessor

    with TraceProcessor(trace=str(trace)) as tp:
        frames = next(iter(tp.query("""
            WITH frames AS (
                SELECT DISTINCT d.ts + d.dur AS t
                FROM actual_frame_timeline_slice a
                JOIN actual_frame_timeline_slice d USING(display_frame_token)
                WHERE a.layer_name LIKE '%PerformanceBenchmarkActivity%'
                  AND d.layer_name IS NULL AND d.dur > 0
            )
            SELECT (count(*)-1)*1e9/(max(t)-min(t)) AS fps, max(t)-min(t) AS span
            FROM frames WHERE t >= (SELECT max(t)-19000000000 FROM frames)
        """)))
        if not frames.span or frames.span < 18_000_000_000:
            raise RuntimeError("Incomplete FrameTimeline for PerformanceBenchmarkActivity")
        counters = tp.query("""
            WITH window_end AS (
                SELECT max(ts+dur) AS last_ts FROM actual_frame_timeline_slice
                WHERE layer_name LIKE '%PerformanceBenchmarkActivity%'
            )
            SELECT t.name AS name, count(*) AS samples, avg(c.value) AS mean
            FROM counter c JOIN counter_track t ON t.id=c.track_id CROSS JOIN window_end
            WHERE c.ts BETWEEN last_ts-19000000000 AND last_ts
              AND t.name IN ('% Shaders Busy', 'GPU % Bus Busy')
            GROUP BY t.name
        """)
        values = {row.name: {"samples": row.samples, "percent": row.mean} for row in counters}
        if len(values) != 2:
            raise RuntimeError("Missing Adreno counters. Check counter IDs and producer.log")
        return {"presented_fps": frames.fps, "counters": values}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--adb", default="adb")
    parser.add_argument("--serial", required=True)
    parser.add_argument("--output-dir", required=True, type=Path)
    args = parser.parse_args()
    adb = [args.adb, "-s", args.serial]
    folder = args.output_dir
    folder.mkdir(parents=True, exist_ok=True)
    summary = {"device": shell(adb, "getprop", "ro.product.model").strip()}
    for cap in (30, 0):
        summary[f"busy_percent_cap_{cap}"] = measure_busy(adb, folder, cap)
    summary.update(analyze(capture(adb, folder)))
    result = json.dumps(summary, indent=2)
    (folder / "summary.json").write_text(result + "\n", encoding="utf-8")
    print(result)


if __name__ == "__main__":
    main()
