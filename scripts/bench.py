"""Interleave fresh Scoop and Node processes and check every result."""

import argparse
import json
import math
import subprocess
import time
from pathlib import Path
from statistics import median

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / ".build"
EXPECTED = {
    "open": 1,
    "first": 42,
    "kernel": 256889515,
    "eval": 420000,
    "compiled": 2100000,
    "property": 4200000,
    "named": 6417960,
    "to_js": 12842320,
    "to_host": 12842320,
    "pair_host": 12842320,
    "bytes": 3584,
    "reuse_bytes": 3584,
    "batch_js": 134742016,
    "batch_host": 134742016,
    "cycles": 80,
}


def run(*args):
    return subprocess.check_output(args, cwd=ROOT, text=True).strip()


def addon():
    headers = run(
        "node",
        "-p",
        "require('node:path').resolve(process.execPath, '../../include/node')",
    )
    subprocess.run(
        [
            "xcrun",
            "clang",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-O3",
            "-bundle",
            "-undefined",
            "dynamic_lookup",
            f"-I{headers}",
            ROOT / "bench/addon.c",
            "-o",
            BUILD / "addon.node",
        ],
        check=True,
    )


def sample(command, legacy=False):
    start = time.perf_counter_ns()
    answer = run(*command, "cold")
    cold = time.perf_counter_ns() - start
    if answer != "42":
        raise ValueError(answer)
    result = {"cold": cold}
    for line in run(*command).splitlines():
        key, elapsed, count, checksum = line.split()
        if key in result or int(checksum) != EXPECTED[key] or int(count) <= 0:
            raise ValueError(line)
        result[key] = int(elapsed) / int(count)
    expected = EXPECTED.keys() | {"cold"}
    if legacy and "pair_host" not in result:
        expected -= {"batch_js", "batch_host", "reuse_bytes", "pair_host"}
    if result.keys() != expected:
        raise ValueError(result)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rounds", type=int, default=11)
    parser.add_argument("--binary", type=Path, default=BUILD / "bench")
    parser.add_argument("--out", type=Path, default=BUILD / "samples.json")
    parser.add_argument(
        "--baseline", type=Path, help="Earlier bench build (including 39aee6a)"
    )
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error("rounds must be positive")
    addon()
    commands = {"scoop": [args.binary.resolve()], "node": ["node", "bench/node.cjs"]}
    if args.baseline:
        commands["before"] = [args.baseline.resolve()]
    # Prime code signatures and filesystem caches outside the measurements.
    for command in commands.values():
        if run(*command, "cold") != "42":
            raise RuntimeError(command)
    results = {name: [] for name in commands}
    for i in range(args.rounds):
        names = list(commands)
        offset = i % len(names)
        for name in names[offset:] + names[:offset]:
            results[name].append(sample(commands[name], name == "before"))
    record = {
        "ns_per_op": results,
        "node": run("node", "--version"),
        "v8_node": run("node", "-p", "process.versions.v8"),
        "scoop": run("scoop", "--version"),
        "cpu": run("sysctl", "-n", "machdep.cpu.brand_string"),
        "os": run("sw_vers", "-productVersion"),
    }
    args.out.write_text(json.dumps(record, indent=2) + "\n")
    print("ns/op            Scoop     p95         Node      p95   Scoop/Node    Before")
    for key in results["scoop"][0]:
        s, n = (
            sorted(row[key] for row in runs)
            for runs in (results["scoop"], results["node"])
        )
        k = math.ceil(args.rounds * 0.95) - 1
        before = [row[key] for row in results.get("before", []) if key in row]
        base = f"{median(before):10.2f}" if before else ""
        print(
            f"{key:10} {median(s):10.2f} {s[k]:10.2f} {median(n):10.2f} {n[k]:10.2f} {median(s) / median(n):7.2f} {base}"
        )


if __name__ == "__main__":
    main()
