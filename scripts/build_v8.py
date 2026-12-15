"""Build the pinned upstream V8 monolith for the local Apple Silicon host."""

import argparse
import hashlib
import platform
import re
import subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / ".build"
SRC = BUILD / "v8"
OUT = SRC / "out/release"
VERSION = "14.6.202.34"
SHA = "b7ebbadb4018d15c24de9813ba5ef82c23e8d3a1592b05ae20ce2fda8247e4ca"
DEPS = [
    "build",
    "buildtools",
    "third_party/abseil-cpp",
    "third_party/dragonbox/src",
    "third_party/fast_float/src",
    "third_party/fp16/src",
    "third_party/simdutf",
    "third_party/googletest/src",
    "third_party/highway/src",
    "third_party/icu",
    "third_party/jinja2",
    "third_party/markupsafe",
    "third_party/zlib",
    "third_party/jsoncpp/source",
    "third_party/re2/src",
    "tools/clang",
    "third_party/llvm-libc/src",
    "third_party/cpu_features/src",
]


def run(*args, cwd=ROOT):
    subprocess.run(args, check=True, cwd=cwd)


def download(url, archive):
    if not archive.exists():
        tmp = archive.with_suffix(".part")
        run("curl", "-fsSL", "--retry", "4", url, "-o", tmp)
        tmp.replace(archive)


def fetch(item):
    path, repo, revision = item
    target = SRC / path
    archive = BUILD / (path.replace("/", "-") + "-" + revision + ".tar.gz")
    if target.is_dir() and archive.is_file():
        return
    print(f"{path} {revision}", flush=True)
    download(
        f"https://chromium.googlesource.com/{repo}/+archive/{revision}.tar.gz", archive
    )
    target.mkdir(exist_ok=True, parents=True)
    run("tar", "-xf", archive, "-C", target)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-j", type=int, default=10)
    args = parser.parse_args()
    if platform.system() != "Darwin" or platform.machine() != "arm64":
        parser.error("requires macOS arm64")
    BUILD.mkdir(exist_ok=True)
    archive = BUILD / f"v8-{VERSION}.tar.gz"
    download(f"https://codeload.github.com/v8/v8/tar.gz/refs/tags/{VERSION}", archive)
    if hashlib.sha256(archive.read_bytes()).hexdigest() != SHA:
        raise SystemExit(f"unexpected V8 tarball: {archive}")
    if not SRC.exists():
        run("tar", "-xf", archive, "-C", BUILD)
        (BUILD / f"v8-{VERSION}").rename(SRC)

    # Use the release's exact Git dependencies, without downloading Chromium CI
    # tools, platform SDKs, Rust or browser test corpora.
    deps = (SRC / "DEPS").read_text()
    jobs = []
    for path in DEPS:
        spec = deps.split("  '" + path + "':", 1)[1][:250]
        match = re.search(
            r"Var\('chromium_url'\) \+ '/([^']+)'\s*\+ '@' \+ '([a-f0-9]{40})'", spec
        )
        if not match:
            raise SystemExit(f"missing pin for {path}")
        jobs.append((path, match[1].removesuffix(".git"), match[2]))
    with ThreadPoolExecutor(max_workers=6) as pool:
        list(pool.map(fetch, jobs))

    (SRC / "build/config/gclient_args.gni").write_text(
        "checkout_src_internal = false\n"
    )
    OUT.mkdir(exist_ok=True, parents=True)
    clang = Path(subprocess.check_output(["xcrun", "-f", "clang++"], text=True).strip())
    version = Path(
        subprocess.check_output([clang, "-print-resource-dir"], text=True).strip()
    ).name
    config = (ROOT / "scripts/release.gn").read_text()
    config += (
        f'clang_base_path = "{clang.parent.parent}"\nclang_version = "{version}"\n'
    )
    (OUT / "args.gn").write_text(config)
    run("gn", "gen", OUT, "--fail-on-unused-args", cwd=SRC)
    run("ninja", "-C", OUT, f"-j{args.j}", "v8_monolith")
    if (OUT / "obj/libv8_monolith.a").open("rb").read(8) != b"!<arch>\n":
        raise SystemExit("expected a regular static archive")


if __name__ == "__main__":
    main()
