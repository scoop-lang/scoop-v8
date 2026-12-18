"""Build the native Scoop bridge against the staged V8 monolith."""

import argparse
import os
import platform
import shutil
from pathlib import Path

from build_v8 import BUILD, ENGINE, NOTICES, ROOT, TARGETS, run


def library(name):
    return f"{name}.lib" if os.name == "nt" else f"lib{name}.a"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--probe", action="store_true", help="build the callback benchmark probe"
    )
    args = parser.parse_args()
    host = platform.system()
    target = TARGETS.get((host, platform.machine().lower()))
    if not target:
        parser.error("requires macOS arm64, Linux x64/arm64 or Windows x64")
    if not (ENGINE / "defines.rsp").is_file():
        parser.error("run scripts/build_v8.py first")

    flags = [
        "-O3",
        "-std=c++20",
        "-fno-exceptions",
        "-fno-rtti",
        "-DNDEBUG",
        "-Wall",
        "-Wextra",
        "-Wno-missing-field-initializers",
        "-Werror",
        "-isystem",
        ENGINE / "include",
        f"@{ENGINE / 'defines.rsp'}",
    ]
    if host == "Darwin":
        compiler = ["xcrun", "clang++", "-mmacosx-version-min=12.0"]
        archiver = ["xcrun", "libtool", "-static", "-o"]
    elif host == "Linux":
        compiler = ["clang++-22", "-fPIC"]
        archiver = ["llvm-ar-22", "rcs"]
    else:
        llvm = Path(os.environ["ProgramFiles"]) / "LLVM/bin"
        compiler = [llvm / "clang++.exe", "-fms-runtime-lib=dll"]
        archiver = [llvm / "lld-link.exe", "/lib", "/nologo"]

    objects = []
    work = BUILD / "bridge"
    work.mkdir(exist_ok=True)
    native = ROOT / "native"
    if args.probe:
        dest = ROOT / "bench/callbacks/native" / target
        sources = [ROOT / "bench/callbacks/probe.cpp"]
        name = "callback_probe"
    else:
        dest = native / target
        sources = sorted(native.glob("*.cpp"))
        name = "scoop_v8"
    dest.mkdir(parents=True, exist_ok=True)
    for source in sources:
        obj = work / (source.stem + (".obj" if os.name == "nt" else ".o"))
        run(*compiler, *flags, "-c", source, "-o", obj)
        objects.append(obj)
    archive = dest / library(name)
    archive.unlink(missing_ok=True)
    run(*archiver, f"/out:{archive}" if os.name == "nt" else archive, *objects)
    if not args.probe:
        shutil.copy2(ENGINE / library("v8_monolith"), dest)
        shutil.copy2(ENGINE / NOTICES, native)


if __name__ == "__main__":
    main()
