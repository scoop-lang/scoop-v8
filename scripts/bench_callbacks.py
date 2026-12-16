"""Measure one monomorphic JS call site or one native loop per fresh process."""

import argparse
import json
import math
from pathlib import Path
from statistics import median

from bench import BUILD, addon, run

N = 524288
# All inputs are dyadic. Use exact sums, including for non-integral returns.
CHECKS = {
    "fromHost": N * 257 // 2,
    "fromFraction": N * 513 // 4,
    "fractionalToInt": N * 257 // 2,
    "intToFraction": N * 513 // 4,
    "fromText": N * 7,
    "fromBig": N * 42,
}
LOOPS = ("loop_c", "loop_static", "loop_managed")
JS_NUMERIC = (
    "v8",
    "wire",
    "managed",
    "pair",
    "array",
    "static_slow",
    "static",
    "node",
)
CASES = {
    "fromHost": (*LOOPS, *JS_NUMERIC),
    "fromFraction": (*LOOPS, *JS_NUMERIC),
    "fromText": ("text",),
    "fromBig": ("big",),
}


def sample(binary, mode, workload):
    if mode == "node":
        line = run("node", "bench/callbacks/node.cjs", workload)
    else:
        line = run(binary, mode, workload)
    name, elapsed, n, checksum, *counters = line.split()
    if name != mode or (int(n), int(checksum)) != (N, CHECKS[workload]):
        raise ValueError(line)
    gc = None
    if counters:
        allocated, minor, pause = map(int, counters)
        gc = {"bytes_per_op": allocated / N, "minor_count": minor, "pause_ns": pause}
    return int(elapsed) / N, gc


def stats(data):
    p95 = sorted(data)[math.ceil(len(data) * 0.95) - 1]
    return f"{median(data):8.2f} {p95:8.2f}"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rounds", type=int, default=21)
    parser.add_argument("--binary", type=Path, default=BUILD / "callbacks")
    control = parser.add_mutually_exclusive_group()
    control.add_argument(
        "--baseline", type=Path, help="Build of the diagnostic target at 8051fe6"
    )
    control.add_argument(
        "--shapes",
        action="store_true",
        help="Cross integral and fractional operands and results",
    )
    parser.add_argument("--out", type=Path, default=BUILD / "callbacks.json")
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error("rounds must be positive")
    addon()
    commands = {}
    cases = CASES
    if args.shapes:
        cases = dict.fromkeys(
            ("fromHost", "fractionalToInt", "intToFraction", "fromFraction"), JS_NUMERIC
        )
    for workload, modes in cases.items():
        for mode in modes:
            key = f"{workload}.{mode}"
            commands[key] = (args.binary.resolve(), mode, workload)
            if args.baseline and mode not in (*LOOPS, "node", "static", "static_slow"):
                commands[key + ".before"] = (args.baseline.resolve(), mode, workload)
    samples = {key: [] for key in commands}
    nursery = {}
    names = list(commands)
    for i in range(args.rounds):
        # Reverse paired order on alternate runs, rotating the first test.
        order = names[i % len(names) :] + names[: i % len(names)]
        if i % 2:
            order.reverse()
        for key in order:
            elapsed, gc = sample(*commands[key])
            samples[key].append(elapsed)
            if gc is not None:
                nursery.setdefault(key, []).append(gc)
    args.out.write_text(
        json.dumps(
            {
                "ns_per_op": samples,
                "nursery": nursery,
                "rounds": args.rounds,
                "scoop": run("scoop", "--version"),
                "node": run("node", "--version"),
                "v8_node": run("node", "-p", "process.versions.v8"),
            },
            indent=2,
        )
        + "\n"
    )
    print("ns/op                         median     p95    before     p95    B/op")
    for key, values in samples.items():
        if key.endswith(".before"):
            continue

        before = samples.get(key + ".before")
        old = stats(before) if before else " " * 17
        memory = ""
        if key in nursery:
            memory = f"{median(row['bytes_per_op'] for row in nursery[key]):8.2f}"
        print(f"{key:27} {stats(values)} {old} {memory}")


if __name__ == "__main__":
    main()
