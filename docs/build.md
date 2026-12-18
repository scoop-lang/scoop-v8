# 构建与发布

[返回项目首页](../README.md) · [运行环境与 API](design.md)

## 平台与工具

在目标平台的原生环境中构建。四个目标使用相同版本的 V8，分别链接各系统的 C++ 标准库。

| 平台 | Scoop 目标 | 构建工具 |
| --- | --- | --- |
| macOS ARM64 | `aarch64-apple-darwin` | 完整 Xcode，含 Apple Clang 和 `libtool` |
| Linux x86-64 | `x86_64-unknown-linux-gnu` | glibc、libstdc++、Clang 22、LLVM 22、LLD 22、compiler-rt |
| Linux ARM64 | `aarch64-unknown-linux-gnu` | glibc、libstdc++、Clang 22、LLVM 22、LLD 22、compiler-rt、GN、Ninja |
| Windows x64 | `x86_64-pc-windows-msvc-ucrt` | Visual Studio C++ Build Tools、Windows SDK 10.0.26100.0、LLVM 22 |

使用 Scoop 0.1.0-alpha.8、Python 3.9 或更高版本、`curl` 和 `tar`。Windows 使用 Python 3.13 和安装在 `C:\Program Files\LLVM` 的 LLVM 22.1.8。当前支持的 Windows 目标使用 MSVC ABI 和动态 UCRT。

在 macOS 上用 `xcrun --find clang++` 检查当前选中的 Xcode。在 Ubuntu 26.04 上可用以下命令安装编译依赖。

```sh
sudo apt-get update
sudo apt-get install -y build-essential clang-22 llvm-22 lld-22 libclang-rt-22-dev patchelf generate-ninja ninja-build
```

## 从源码构建

在 [scoop-v8 源码仓库](https://github.com/scoop-lang/scoop-v8)的根目录运行命令。首次构建会下载 V8、固定提交的依赖源码，指定 `--pinned-tools` 时还会下载 V8 的 `DEPS` 指定的 GN 和 Ninja。下载遵循当前环境的 `https_proxy`。`-j` 控制并行编译任务数，可根据内存和 CPU 调整。

### macOS 和 Linux

```sh
python3 scripts/build_v8.py --pinned-tools -j 4
python3 scripts/build_bridge.py
scoop run examples/hello --release
scoop test . --release
scoop test asyncio --release
```

Linux ARM64 在 Ubuntu 26.04 使用系统的 `gn` 和 `ninja`，第一步运行 `python3 scripts/build_v8.py -j 4`。原生编译会设置 `target_cpu="arm64"`。运行 `asyncio` 的测试需要内核和容器策略允许 io_uring。

### Windows

在 x64 开发者 PowerShell 中执行。使用 `sco` 调用 Scoop 语言工具链。

```powershell
python scripts/build_v8.py --pinned-tools -j 4
python scripts/build_bridge.py
sco run examples/hello --release
sco test . --release
sco test asyncio --release
```

示例输出 `42`。两个测试命令分别运行同步库和协程扩展的测试。

### 增量构建

| 变更 | 需要执行的步骤 |
| --- | --- |
| Scoop 源码 | 直接运行相应的 `scoop build`、`scoop run` 或 `scoop test` |
| `native/` 下的 C++ 源码或头文件 | 重新执行 `build_bridge.py`，再构建应用 |
| V8 源码版本、GN 配置或原生工具链 | 在干净的构建目录中依次执行 `build_v8.py` 和 `build_bridge.py` |

`build_v8.py` 使用 [GN 配置](https://github.com/scoop-lang/scoop-v8/blob/main/scripts/release.gn)生成 `v8_monolith`，并将静态库、公开头文件、Inspector 生成的头文件、ABI 宏和许可文本保存在 `.build/engine/`。省略 `--pinned-tools` 时使用 `PATH` 上的 GN 和 Ninja。

`build_bridge.py` 使用同一组头文件和 ABI 宏编译桥接层。产物位于 `native/<目标>/`。macOS 和 Linux 生成 `libscoop_v8.a` 与 `libv8_monolith.a`，Windows 生成 `scoop_v8.lib` 与 `v8_monolith.lib`。引擎包含启动快照和 ICU 数据。随应用分发二进制时，请保留 `native/THIRD_PARTY_NOTICES.txt` 中的第三方许可声明。单文件应用可以使用 `v8ThirdPartyNotices()` 读取包中内嵌的声明。

### 为宿主的 C++ 扩展导出 SDK

需要直接操作 V8 句柄的宿主可以复用 CI 的 `v8-sdk-<目标>` 产物。也可以在构建引擎后执行以下命令，输出目录应为新目录。

```sh
python3 scripts/export_sdk.py target/v8-sdk
```

SDK 包含公开头文件、生成的 Inspector 头文件、`defines.rsp`、许可文本和标明 V8 版本与目标的 `sdk.json`。编译宿主的 C++ 代码时传入 `-isystem target/v8-sdk/include @target/v8-sdk/defines.rsp`，确保版本、架构和 ABI 宏与应用使用的 `scoop.v8` 一致。应用仍由 Cone 提供唯一的 V8 静态库。SDK 只在编译时使用。

## 在应用中引用

从源码使用时，按[应用依赖示例](../README.md#在应用中使用)将路径指向本地构建目录。使用 Registry 已发布的版本时，在 `Cone.toml` 中将路径依赖替换为对应版本号。Scoop PM 按目标获取原生归档，应用无需自行编译 V8。

在 macOS 上为应用启用 Hardened Runtime 时，请在签名设置中允许 V8 使用 JIT。

## CI 与 Registry

[CI](https://github.com/scoop-lang/scoop-v8/blob/main/.github/workflows/ci.yml) 在拉取请求和 `main` 分支推送时运行。四个宿主使用同一版本的 Scoop，分别构建原生库，运行两个 Cone 的测试和示例。CI 缓存 V8 引擎，每次从当前源码编译桥接层。打包任务汇集各平台产物，用 `scoop-pm` 生成 Registry 候选包。

[Release](https://github.com/scoop-lang/scoop-v8/blob/main/.github/workflows/release.yml) 按 Cone 分别发布。标签中的版本号对应各自 `Cone.toml` 的 `version` 字段。

| 标签格式 | 发布内容 |
| --- | --- |
| `scoop/scoop.v8/vVERSION` | 核心库源码和四个目标的独立原生归档 |
| `scoop/scoop.v8.asyncio/vVERSION` | 协程扩展源码，依赖 Registry 中的 `scoop.v8` |

先发布核心库，再发布依赖它的协程扩展。发布时为每个版本写入包详情，随后更新单包索引和 Registry 的搜索目录。手动运行 Release 并填写标签只生成候选包。推送匹配的标签才会写入 Registry。若同一提交已通过 `main` 的 CI，发布任务复用该测试结果。

发布使用仓库变量 `R2_ENDPOINT_URL`、`R2_BUCKET_NAME` 和 Actions 密钥 `R2_ACCESS_KEY_ID`、`R2_SECRET_ACCESS_KEY`。构建和测试无需这些凭据。
