"""Reproducible CPU/GPU probes with simultaneous, read-only game PresentMon capture.

Uses a frozen request, never writes game memory or sends input. The current game
keeps running. Output reports censored (time-budget) runs separately from ready.
"""
import argparse
import csv
import json
import pathlib
import statistics
import subprocess
import time
from collections import Counter


def frame_summary(path):
    if not path.exists():
        return {"available": False}
    with path.open(encoding="utf-8-sig", newline="") as file:
        rows = list(csv.DictReader(file))
    if not rows:
        return {"available": False}
    key = Counter(r["SwapChainAddress"] for r in rows).most_common(1)[0][0]
    rows = [r for r in rows if r["SwapChainAddress"] == key]
    values = sorted(float(r["MsBetweenPresents"]) for r in rows
                    if r["MsBetweenPresents"] not in ("", "NA") and float(r["MsBetweenPresents"]) > 0)
    if not values:
        return {"available": False}
    return {"available": True, "swapchain": key, "frames": len(values),
            "mean_ms": statistics.mean(values), "median_ms": statistics.median(values),
            "p95_ms": values[int((len(values)-1)*.95)], "p99_ms": values[int((len(values)-1)*.99)],
            "present_fps": 1000/statistics.mean(values)}


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--probe", required=True, type=pathlib.Path)
    p.add_argument("--game-root", required=True)
    p.add_argument("--request", required=True, type=pathlib.Path)
    p.add_argument("--presentmon", required=True, type=pathlib.Path)
    p.add_argument("--pid", required=True, type=int)
    p.add_argument("--out", required=True, type=pathlib.Path)
    p.add_argument("--seconds", default=40, type=int)
    args = p.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    frozen = json.loads(args.request.read_text(encoding="utf-8-sig"))
    results = {"input": frozen, "runs": []}
    for name, gpu in [("idle-before", None), ("cpu", False), ("idle-between", None), ("gpu", True), ("idle-after", None)]:
        csv_path = args.out / (name + ".csv")
        log = (args.out / (name + "-present.log")).open("w", encoding="utf-8")
        capture = subprocess.Popen([str(args.presentmon.resolve()), "--process_id", str(args.pid),
            "--timed", str(args.seconds), "--terminate_after_timed", "--no_console_stats",
            "--output_file", str(csv_path.resolve()), "--session_name", "EndfieldNavAB"],
            stdout=log, stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW)
        row = {"name": name}
        if gpu is not None:
            request = dict(frozen, gpu=gpu, lazy_validation=True, repeat=3)
            req_path = args.out / (name + "-input.json")
            req_path.write_text(json.dumps(request), encoding="utf-8")
            result_path = args.out / (name + "-result.json")
            with (args.out / (name + "-probe.log")).open("w", encoding="utf-8") as probe_log:
                begin = time.perf_counter()
                job = subprocess.run([str(args.probe.resolve()), args.game_root, str(req_path.resolve()),
                                     str(result_path.resolve())], stdout=probe_log, stderr=subprocess.STDOUT,
                                     creationflags=subprocess.CREATE_NO_WINDOW)
                row["process_ms"] = (time.perf_counter()-begin)*1000
                row["exit_code"] = job.returncode
            if result_path.exists():
                result = json.loads(result_path.read_text(encoding="utf-8"))
                row["route"] = {k: result[k] for k in ("status", "incomplete", "distance", "query_ms",
                    "build_ms", "collision_load_ms", "cached_query_ms", "profile")}
        capture.wait()
        log.close()
        row["frames"] = frame_summary(csv_path)
        results["runs"].append(row)
        (args.out / "comparison.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
        print(json.dumps({"name": name, "frames": row["frames"],
                          "query_ms": row.get("route", {}).get("query_ms")}), flush=True)


if __name__ == "__main__":
    main()
