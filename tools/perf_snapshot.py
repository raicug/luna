import argparse
import json
import pathlib
import platform
import sys


def results(path):
    data = json.loads(pathlib.Path(path).read_text(encoding="utf-8"))
    return {
        entry["name"]: {
            "bound_ns": entry["bound_ns"],
            "delta_ns": entry["delta_ns"],
        }
        for entry in data["results"]
    }


def main():
    parser = argparse.ArgumentParser(
        description="Compare Luna benchmark and binary size snapshots."
    )
    parser.add_argument("--results", required=True)
    parser.add_argument("--binary")
    parser.add_argument("--build-seconds-file")
    parser.add_argument("--baseline")
    parser.add_argument("--record")
    parser.add_argument("--strict", action="store_true")
    parser.add_argument("--tolerance", type=float, default=0.30)
    args = parser.parse_args()

    snapshot = {
        "platform": platform.platform(),
        "benchmarks": results(args.results),
    }
    if args.binary:
        snapshot["binary_bytes"] = pathlib.Path(args.binary).stat().st_size
    if args.build_seconds_file:
        snapshot["build_seconds"] = float(
            pathlib.Path(args.build_seconds_file).read_text().strip()
        )
    if args.record:
        pathlib.Path(args.record).write_text(
            json.dumps(snapshot, indent=2) + "\n", encoding="utf-8"
        )

    warnings = []
    if args.baseline:
        baseline = json.loads(
            pathlib.Path(args.baseline).read_text(encoding="utf-8")
        )
        same_platform = baseline.get("platform") == snapshot["platform"]
        print("Benchmark reference:", baseline.get("platform", "unknown"))
        for name, current in snapshot["benchmarks"].items():
            old = baseline.get("benchmarks", {}).get(name)
            if not old:
                continue
            previous = old["bound_ns"]
            now = current["bound_ns"]
            change = (now - previous) / previous * 100 if previous > 0 else 0
            if (previous >= 10 and
                    now > previous * (1 + args.tolerance) and
                    now - previous > 10):
                warnings.append(f"{name}: {previous:.1f} -> {now:.1f} ns")
            print(f"{name}: {change:+.1f}%")
        for key, title in (
            ("binary_bytes", "Binary size"),
            ("build_seconds", "Build time"),
        ):
            if key in snapshot:
                print(f"{title}: {snapshot[key]:.2f}")
            if key in snapshot and key in baseline:
                before, after = baseline[key], snapshot[key]
                if before > 0:
                    change = (after - before) / before * 100
                    print(f"  vs baseline: {change:+.1f}%")
                    if after > before * (1 + args.tolerance):
                        warnings.append(f"{title}: {before} -> {after}")
        if not same_platform:
            print("Different build platform: comparisons are informative only.")
        if warnings:
            print("Potential regressions:")
            for warning in warnings:
                print(" -", warning)
        if args.strict and same_platform and warnings:
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
