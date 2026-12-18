"""Export the matching V8 headers and ABI flags for a native embedder."""

import argparse
import json
import platform
import re
import shutil
from pathlib import Path

from build_v8 import ENGINE, NOTICES, TARGETS, VERSION


def export_sdk(engine, dest, target):
    include = engine / "include"
    for header in ("v8.h", "inspector/Runtime.h"):
        if not (include / header).is_file():
            raise SystemExit(f"Missing {header}. Build the engine first.")
    fields = re.findall(
        r"^#define V8_(?:MAJOR_VERSION|MINOR_VERSION|BUILD_NUMBER|PATCH_LEVEL) +(\d+)",
        (include / "v8-version.h").read_text(encoding="utf-8"),
        re.MULTILINE,
    )
    if ".".join(fields) != VERSION:
        raise SystemExit(f"Expected V8 {VERSION} in {engine}")
    flags = (engine / "defines.rsp").read_text(encoding="utf-8").split()
    arch = "ARM64" if target.startswith("aarch64-") else "X64"
    system = {"darwin": "MACOS", "linux": "LINUX", "windows": "WIN"}[
        target.split("-")[2]
    ]
    if not {f"-DV8_TARGET_ARCH_{arch}", f"-DV8_TARGET_OS_{system}"}.issubset(flags):
        raise SystemExit(f"Engine ABI flags do not match {target}")
    # A fresh destination prevents stale generated headers from earlier SDKs.
    dest.mkdir(parents=True, exist_ok=False)
    shutil.copytree(include, dest / "include")
    for name in ("defines.rsp", NOTICES):
        shutil.copy2(engine / name, dest / name)
    metadata = {"target": target, "v8": VERSION}
    (dest / "sdk.json").write_text(json.dumps(metadata) + "\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    target = TARGETS.get((platform.system(), platform.machine().lower()))
    if not target:
        parser.error("Unsupported host")
    export_sdk(ENGINE, args.destination, target)
    print(f"V8 {VERSION} {target} SDK: {args.destination}")


if __name__ == "__main__":
    main()
