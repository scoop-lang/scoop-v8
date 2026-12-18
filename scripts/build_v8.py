"""Build the pinned upstream V8 monolith for the local host."""

import argparse
import hashlib
import os
import platform
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / ".build"
# Git Bash's tar interprets drive letters as remote hosts.
TAR = Path(os.environ["SystemRoot"]) / "System32/tar.exe" if os.name == "nt" else "tar"
ENGINE = BUILD / "engine"
NOTICES = "THIRD_PARTY_NOTICES.txt"
TARGETS = {
    ("Darwin", "arm64"): "aarch64-apple-darwin",
    ("Linux", "aarch64"): "aarch64-unknown-linux-gnu",
    ("Linux", "x86_64"): "x86_64-unknown-linux-gnu",
    ("Windows", "amd64"): "x86_64-pc-windows-msvc-ucrt",
}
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


def install_tools(deps):
    """Use the GN and Ninja revisions selected by this V8 release."""
    host = {
        "Darwin": "mac-arm64",
        "Windows": "windows-amd64",
        "Linux": "linux-arm64" if platform.machine() == "aarch64" else "linux-amd64",
    }[platform.system()]
    tools = BUILD / "tools"
    tools.mkdir(exist_ok=True)
    for name, package in [("gn", "gn/gn"), ("ninja", "infra/3pp/tools/ninja")]:
        version = re.search(rf"'{name}_version': '([^']+)'", deps)[1]
        archive = tools / (name + "-" + version.replace(":", "-") + ".zip")
        download(
            f"https://chrome-infra-packages.appspot.com/dl/{package}/{host}/+/{version}",
            archive,
        )
        binary = name + (".exe" if os.name == "nt" else "")
        with ZipFile(archive) as source:
            source.extract(binary, tools)
        (tools / binary).chmod(0o755)
    os.environ["PATH"] = str(tools) + os.pathsep + os.environ["PATH"]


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
    # re2's Python bindings contain a symlink that needs developer mode on Windows.
    skip = ["--exclude=python/LICENSE"] if path == "third_party/re2/src" else []
    run(TAR, "-xf", archive, "-C", target, *skip)


def configure():
    host = platform.system()
    config = (ROOT / "scripts/release.gn").read_text()
    if host == "Darwin":
        clang = Path(output("xcrun", "-f", "clang++"))
        config += 'target_cpu = "arm64"\nuse_lld = false\n'
    elif host == "Linux":
        clang = linux_clang()
        cpu = "arm64" if platform.machine() == "aarch64" else "x64"
        config += f'target_cpu = "{cpu}"\nuse_lld = true\nuse_sysroot = false\nuse_glib = false\n'
    else:
        clang = windows_clang()
        config += 'target_cpu = "x64"\nuse_lld = true\n'
    version = Path(output(clang, "-print-resource-dir")).name
    config += f'clang_base_path = "{clang.parent.parent.as_posix()}"\nclang_version = "{version}"\n'
    OUT.mkdir(exist_ok=True, parents=True)
    (OUT / "args.gn").write_text(config)
    (SRC / "build/config/gclient_args.gni").write_text(
        "checkout_src_internal = false\n"
    )


def output(*args, cwd=ROOT):
    return subprocess.check_output(args, cwd=cwd, text=True).strip()


def linux_clang():
    # Chromium uses indexless thin archives for its build tools, requiring
    # LLD. Keep ordinary ELF relocations for Scoop consumers using GNU ld.
    compiler = SRC / "build/config/compiler/BUILD.gn"
    compiler.write_text(
        compiler.read_text().replace(
            'cflags += [ "-Wa,--crel,--allow-experimental-crel" ]', ""
        )
    )
    # Debian/Ubuntu ship compiler-rt with an architecture suffix instead of
    # the target directory expected by Chromium. Keep the alias under .build.
    clang = shutil.which("clang++-22")
    if not clang:
        raise SystemExit("Clang 22, LLD and compiler-rt are required")
    prefix = BUILD / "llvm"
    runtime = Path(output(clang, "--rtlib=compiler-rt", "-print-libgcc-file-name"))
    version = Path(output(clang, "-print-resource-dir")).name
    alias = (
        prefix
        / f"lib/clang/{version}/lib/{platform.machine()}-unknown-linux-gnu/libclang_rt.builtins.a"
    )
    if not runtime.is_file():
        raise SystemExit(f"missing compiler-rt: {runtime}")
    alias.parent.mkdir(parents=True, exist_ok=True)
    for link, target in [
        (prefix / "bin", Path(clang).resolve().parent),
        (alias, runtime),
    ]:
        if link.is_symlink() and link.resolve() != target:
            link.unlink()
        if not link.exists():
            link.symlink_to(target)
    return prefix / "bin/clang++"


def windows_clang():
    # Use the local SDK, including VS Build Tools installations outside the
    # default VS 2022 Community/Professional/Enterprise directories.
    os.environ["DEPOT_TOOLS_WIN_TOOLCHAIN"] = "0"
    vswhere = (
        Path(os.environ["ProgramFiles(x86)"])
        / "Microsoft Visual Studio/Installer/vswhere.exe"
    )
    vs = os.environ.get("VSINSTALLDIR") or output(
        vswhere,
        "-latest",
        "-products",
        "*",
        "-requires",
        "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
        "-property",
        "installationPath",
    )
    if not vs:
        raise SystemExit("Visual Studio C++ Build Tools are required")
    os.environ["vs2022_install"] = vs
    os.environ["GYP_MSVS_OVERRIDE_PATH"] = vs
    # Source tarballs have the tagged commit's mtime, but no gclient hooks.
    (SRC / "build/util/LASTCHANGE.committime").write_text(
        str(int((SRC / "DEPS").stat().st_mtime))
    )
    # Match Scoop's /MD CRT, including the C++ standard library.
    crt = SRC / "build/config/win/BUILD.gn"
    crt.write_text(
        crt.read_text().replace(
            'configs = [ ":static_crt" ]', 'configs = [ ":dynamic_crt" ]'
        )
    )
    # Snapshot tools run on the build host. Skip bundling the optional SDK
    # debugger DLLs used by Chromium's standalone desktop test programs.
    tools = SRC / "build/toolchain/win/BUILD.gn"
    tools.write_text(
        tools.read_text().replace(
            "if (current_toolchain == default_toolchain) {",
            "if (is_component_build && current_toolchain == default_toolchain) {",
        )
    )
    # MSVC's std::function inherits operator() from a base class. V8's
    # FunctionRef cannot deduce its signature. Pass the two local lambdas
    # directly as the FunctionRef expected by RetryCustomAllocate.
    backing = SRC / "src/objects/backing-store.cc"
    source = backing.read_text(encoding="utf-8")
    parameter = "const std::function<bool()>& fn"
    if parameter in source:
        backing.write_text(
            source.replace(parameter, "base::FunctionRef<bool()> fn"), encoding="utf-8"
        )
    # Chromium's Windows compiler rules require a path without spaces.
    llvm = Path(os.environ["ProgramFiles"]) / "LLVM"
    link = BUILD / "llvm"
    if not link.exists():
        run("cmd.exe", "/c", "mklink", "/J", link, llvm)
    return link / "bin/clang.exe"


def stage_engine(archive):
    # This directory is all CI needs to cache. The bridge is always rebuilt.
    ENGINE.mkdir(exist_ok=True)
    shutil.copy2(archive, ENGINE / archive.name)
    for directory in (SRC / "include", OUT / "gen/include"):
        shutil.copytree(directory, ENGINE / "include", dirs_exist_ok=True)
    defines = output(
        "gn",
        "desc",
        OUT,
        "//:v8_monolith",
        "defines",
        f"--script-executable={sys.executable}",
        cwd=SRC,
    )
    flags = [f"-D{d}" for d in defines.splitlines() if d.startswith(("V8_", "CPPGC_"))]
    if not flags:
        raise SystemExit("no V8 ABI definitions found")
    (ENGINE / "defines.rsp").write_text("\n".join(flags) + "\n", encoding="utf-8")

    paths = [*SRC.glob("LICENSE*"), *SRC.glob("third_party/*/LICENSE*")]
    for dep in DEPS:
        if dep.startswith("third_party/") and dep.count("/") > 1:
            paths.extend((SRC / dep).glob("LICENSE*"))
    with (ENGINE / NOTICES).open("wb") as stream:
        for path in sorted(paths):
            stream.write(
                f"\n--- V8 {VERSION} / {path.relative_to(SRC).as_posix()} ---\n\n".encode()
            )
            stream.write(path.read_bytes())
            stream.write(b"\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-j", type=int, default=10)
    parser.add_argument(
        "--pinned-tools",
        action="store_true",
        help="download GN and Ninja from V8's DEPS",
    )
    args = parser.parse_args()
    if (platform.system(), platform.machine().lower()) not in TARGETS:
        parser.error("requires macOS arm64, Linux x64/arm64 or Windows x64")
    BUILD.mkdir(exist_ok=True)
    archive = BUILD / f"v8-{VERSION}.tar.gz"
    download(f"https://codeload.github.com/v8/v8/tar.gz/refs/tags/{VERSION}", archive)
    if hashlib.sha256(archive.read_bytes()).hexdigest() != SHA:
        raise SystemExit(f"unexpected V8 tarball: {archive}")
    if not SRC.exists():
        run(TAR, "-xf", archive, "-C", BUILD)
        (BUILD / f"v8-{VERSION}").rename(SRC)

    # Use the release's exact Git dependencies, without downloading Chromium CI
    # tools, platform SDKs, Rust or browser test corpora.
    deps = (SRC / "DEPS").read_text()
    if args.pinned_tools:
        install_tools(deps)
    jobs = []
    for path in DEPS + (["tools/win"] if os.name == "nt" else []):
        spec = deps.split("  '" + path + "':", 1)[1][:250]
        match = re.search(
            r"Var\('chromium_url'\) \+ '/([^']+)'\s*\+ '@' \+ '([a-f0-9]{40})'", spec
        )
        if not match:
            raise SystemExit(f"missing pin for {path}")
        jobs.append((path, match[1].removesuffix(".git"), match[2]))
    with ThreadPoolExecutor(max_workers=6) as pool:
        list(pool.map(fetch, jobs))

    configure()
    run(
        "gn",
        "gen",
        OUT,
        "--fail-on-unused-args",
        f"--script-executable={sys.executable}",
        cwd=SRC,
    )
    run("ninja", "-C", OUT, f"-j{args.j}", "v8_monolith")
    archive = (
        OUT / "obj" / ("v8_monolith.lib" if os.name == "nt" else "libv8_monolith.a")
    )
    with archive.open("rb") as source:
        if source.read(8) != b"!<arch>\n":
            raise SystemExit("expected a regular static archive")
    stage_engine(archive)


if __name__ == "__main__":
    main()
