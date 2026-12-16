# 性能基准

[返回项目首页](../README.md) · [回调性能](callback-performance.md) · [构建与发布](build.md)

本页比较 Scoop 嵌入 V8 和 Node.js 执行同一组工作负载时的耗时。表中数据来自 macOS ARM64，适合用于选择调用方式和估算数据传输成本。其他平台、硬件及脚本的结果会有所不同。

## 启动与运行环境

| 操作 | 单位 | Scoop 中位数 | Scoop P95 | Node.js 中位数 | Node.js P95 |
| --- | --- | ---: | ---: | ---: | ---: |
| 新进程求值并退出 | ms | 30.52 | 69.09 | 61.73 | 131.99 |
| 首次创建运行环境 | µs | 1244.00 | 1307.00 | 315.71 | 627.04 |
| 首次求值 | µs | 79.00 | 84.00 | 110.96 | 209.13 |
| 重复创建环境、求值并结束 | µs | 499.48 | 797.25 | 208.66 | 781.57 |

进程耗时从宿主启动计至输出 `42` 并退出。测量前各运行一次，预热文件系统和代码签名缓存。

首次创建 `JsRuntime` 的时间包含 V8 Platform、Isolate 和 Context 的初始化。Node.js 在启动后用 `vm.createContext()` 创建 Context。重复创建时，Scoop 每次都创建并关闭一个 Isolate，Node.js 通过 `vm.runInNewContext` 复用已有的 Isolate，由 GC 回收旧 Context。两者的生命周期成本不同。需要保留脚本状态时，复用同一 `JsRuntime` 可以省去重复初始化。

## 脚本执行与跨语言调用

单位为 ns/次。纯 JavaScript 一行按循环迭代计时。

| 操作 | Scoop 中位数 | Scoop P95 | Node.js 中位数 | Node.js P95 |
| --- | ---: | ---: | ---: | ---: |
| 纯 JavaScript 运算 | 1.40 | 2.59 | 1.40 | 6.90 |
| 重复求值相同源码 | 312.40 | 1005.70 | 1093.73 | 2507.12 |
| 复用已编译脚本 | 69.36 | 105.44 | 225.78 | 869.11 |
| 读取对象属性 | 79.09 | 99.71 | 63.88 | 76.62 |
| 按名称调用 JavaScript 函数 | 129.42 | 165.66 | 103.46 | 128.43 |
| 调用已缓存的 JavaScript 函数 | 94.06 | 116.24 | 56.18 | 168.81 |
| JavaScript 调用通用宿主回调 | 43.14 | 51.97 | 17.35 | 32.15 |
| JavaScript 调用二元宿主回调 | 38.36 | 58.86 | 16.93 | 53.92 |

- 相同源码重复求值时，V8 可以复用内部编译缓存。已知脚本会多次执行时，使用 [`js.compile` 和 `JsScript.run`](design.md#执行脚本和调用函数) 可以省去每次提交源码的开销。
- 按名称调用每次都查找当前的全局属性。缓存 `JsFunction` 后直接调用已取得的函数。若脚本可能替换全局函数，选择接口时需考虑这一差别。
- Node.js 通过 `vm.runInContext` 和 `vm.Script` 执行脚本，通过 [Node-API 扩展](https://github.com/scoop-lang/scoop-v8/blob/main/bench/addon.c) 读属性、调用函数和接收回调。两项宿主回调在 Node.js 侧使用同一个 C 函数。不同回调签名和参数类型的对比见[回调性能](callback-performance.md)。

## 二进制数据

| 操作 | 单位 | Scoop 中位数 | Scoop P95 | Node.js 中位数 | Node.js P95 |
| --- | --- | ---: | ---: | ---: | ---: |
| 批量传给 JavaScript | ns/字节 | 0.87 | 1.08 | 0.81 | 1.49 |
| 批量传给宿主 | ns/字节 | 0.32 | 0.35 | 0.14 | 0.16 |
| 分配缓冲区并双向复制 | µs/次 | 15044.92 | 20617.19 | 10816.81 | 13754.72 |
| 复用缓冲区并双向复制 | µs/次 | 2021.48 | 2718.75 | 1823.65 | 2256.59 |

批量运算每批传递 4,096 个字节，共 256 批。两端逐字节加一后累加，每轮总和为 134,742,016。Node.js 由 JavaScript 发起批量调用，反向的 C 回调直接读取 TypedArray。Scoop 回调先取得独立副本。表中包含对应的数据传递和计算成本。

每轮双向复制执行 512 次，每个方向复制 64 KiB。Scoop 复用缓冲区时调用 [`writeBytes` 和 `copyBytesTo`](design.md#二进制数据)，Node.js 使用两次 `Uint8Array.set`。两种写法都保留双向复制，省去了循环内创建数组的开销。

## 测量方法

在 Apple M4 Pro（64 GiB，macOS 27.3）上使用 Xcode 27.3、Apple Clang 21 和 Scoop 0.1.0-alpha.6 构建 release 程序。Scoop 静态链接 V8 14.6.202.34，Node.js v26.15.0 使用 14.6.202.34-node.58。两者均启用 JIT，引擎补丁和编译选项有差异。

[测量脚本](https://github.com/scoop-lang/scoop-v8/blob/main/scripts/bench.py) 每轮交替决定两个宿主的运行顺序。每个宿主分别在新进程中测量启动和其余工作负载，共 21 轮。脚本校验每项结果，按操作次数计算每轮平均耗时。表中的中位数与 P95 反映各轮平均值的分布，不能据此推算单次调用的尾延迟。未固定 CPU 核心或频率。

两个宿主使用同一份 [JavaScript 源码](https://github.com/scoop-lang/scoop-v8/blob/main/bench/workload.js)。纯 JavaScript 循环先执行 6 次各 50 万轮的预热。各循环测项再以正式次数的五分之一预热，随后开始计时。纯 JavaScript 测量 400 万次迭代，按名称调用 5 万次，缓存函数和宿主回调各 10 万次。

## 复现

[构建原生库](build.md#从源码构建)后，在仓库根目录执行以下命令。对照脚本使用 macOS 的 `xcrun` 和 `sysctl`。请安装 Node.js 和同版本的 Node-API 头文件，脚本在 Node.js 安装前缀的 `include/node` 目录中查找头文件。

```sh
scoop build bench --release -o .build/bench
python3 scripts/bench.py --rounds 21 --out .build/samples.json
```

控制台和 JSON 文件中的所有时间单位均为 ns/次。JSON 文件同时记录每轮数据和运行环境信息。可用 `--baseline <可执行文件>` 在同一轮中加入另一个 Scoop 构建进行比较。

若只需测量链接阶段，可在 macOS 上运行 [`scripts/measure_link.sh`](https://github.com/scoop-lang/scoop-v8/blob/main/scripts/measure_link.sh)。脚本先生成 `.slib`，使用 `jq` 从构建输出中读取依赖列表，再通过 `/usr/bin/time -l` 单独测量 `scoop link` 的耗时与峰值内存。
