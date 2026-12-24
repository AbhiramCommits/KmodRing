"""Collect the JSON lines of tests/bench_guest.sh into results/bench.json and print its tables.

Usage: python3 tools/collect.py LOG [LOG ...] [--out results/bench.json]
"""
import argparse
import json
import statistics

NAMES = {
    "write_read": "write() → ring → read(), 1 per call",
    "write_read64": "write() → ring → read(), 64 per call",
    "write_mmap": "write() → ring → mapping",
    "write_mmap_spin": "write() → ring → mapping, spinning",
    "pipe": "pipe",
    "shm_eventfd": "shared memory + eventfd",
    "shm_spin": "shared memory, spinning",
    "kernel_read": "kernel → ring → read(), 1 per call",
    "kernel_read64": "kernel → ring → read(), 64 per call",
    "kernel_mmap": "kernel → ring → mapping",
    "kernel_mmap_spin": "kernel → ring → mapping, spinning",
}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("logs", nargs="+")
    parser.add_argument("--out")
    args = parser.parse_args()
    runs, guest = [], None
    for path in args.logs:
        for line in open(path, errors="replace"):
            line = line.strip()
            if line.startswith('{"test"'):
                runs.append(json.loads(line))
            elif line.startswith("guest: ") and "CPUs" in line:
                guest = line[7:]
    groups = {}
    for run in runs:
        groups.setdefault((run["test"], run["way"], run["size"]), []).append(run)
    summary = []
    for (test, way, size), group in groups.items():
        row = {"test": test, "way": way, "size": size, "runs": len(group)}
        for key in ("records_per_s",) if test == "throughput" else ("p50_ns", "p99_ns"):
            values = [run[key] for run in group]
            row[key] = {"median": statistics.median(values), "min": min(values), "max": max(values)}
        summary.append(row)
    if args.out:
        with open(args.out, "w") as f:
            json.dump({"guest": guest, "summary": summary, "runs": runs}, f, indent=1)
            f.write("\n")
    sizes = sorted({row["size"] for row in summary})
    find = {(row["test"], row["way"], row["size"]): row for row in summary}
    for test, key, scale, title in (
        ("throughput", "records_per_s", 1e6, "Million records per second, median (lowest to highest)"),
        ("latency", "p50_ns", 1e3, "Latency in µs, median of the runs' p50"),
        ("latency", "p99_ns", 1e3, "Latency in µs, median of the runs' p99"),
    ):
        print(f"\n{title}\n")
        print("| | " + " | ".join(f"{size} B" for size in sizes) + " |\n|---" + "|---" * len(sizes) + "|")
        for way, name in NAMES.items():
            cells = []
            for size in sizes:
                value = find[test, way, size][key]
                cell = f"{value['median'] / scale:.2f}"
                if test == "throughput":
                    cell += f" ({value['min'] / scale:.2f} to {value['max'] / scale:.2f})"
                cells.append(cell)
            print(f"| {name} | " + " | ".join(cells) + " |")


if __name__ == "__main__":
    main()
