# macOS ARM64 实测

测量日期为 2026-12-16。主机为 Apple M4 Pro、64 GiB、macOS 27.3，Xcode 27.3、Apple Clang 21、GN 2614 和 Ninja 1.13.2。使用安装版 Scoop 0.1.0-alpha.4（cab8a8b2b）、scoop.platform 0.1.1、Node.js v26.15.0。Scoop 静态链接上游 V8 14.6.202.34，Node 自带 14.6.202.34-node.58。两者均使用原生 arm64 和 JIT。Scoop 构建选项见 [release.gn](../scripts/release.gn)，两边的补丁和编译选项存在差异。

下面的表格保留最初的两版数据。针对 JS 调宿主的后续优化、当前结果、分层对照和编译器建议见[回调性能分析](callback-performance.md)。

## 读数

在同一台机器上轮换启动初版 Scoop、优化版 Scoop 与 Node 共 21 轮。每轮每个程序都使用新进程，校验所有输出。表中列出每轮每操作平均耗时的中位数和第 95 百分位数，越低越好。P95 描述轮次间的波动，不能当作单次调用的尾延迟。初版为本仓库 `39aee6a`，优化版为 `0a4c254`。空格处表示初版没有该接口或测项。

| 工作负载 | 单位 | Scoop 初版 | Scoop 优化 | Scoop P95 | Node | Node P95 |
|---|---|---:|---:|---:|---:|---:|
| 新进程求值 42 到退出 | ms | 27.22 | 27.03 | 28.86 | 50.34 | 51.63 |
| 第一次创建运行环境 | µs | 1192 | 1180 | 1214 | 285.71 | 301.00 |
| 第一次求值 | µs | 83 | 83 | 87 | 101.29 | 107.04 |
| 纯 JS 内核，每次迭代 | ns | 1.31 | 1.30 | 1.37 | 1.31 | 1.34 |
| 重复求值相同源码 | ns | 356.10 | 286.60 | 303.20 | 895.28 | 1739.97 |
| 重用已编译脚本 | ns | 100.22 | 64.52 | 65.72 | 194.98 | 218.32 |
| 对象属性读取 | ns | 154.69 | 76.09 | 106.70 | 60.17 | 74.73 |
| 按名称调用 JS | ns | 392.12 | 126.08 | 145.82 | 90.98 | 116.75 |
| 缓存函数后调用 JS | ns | 150.64 | 87.45 | 94.90 | 51.39 | 83.78 |
| JS 调用宿主通用加法回调 | ns | 141.39 | 89.11 | 100.97 | 15.58 | 17.76 |
| JS 调用宿主固定双参数回调 | ns | | 84.05 | 90.39 | 14.80 | 15.90 |
| 批量送入 JS，每个元素 | ns | | 0.75 | 0.89 | 0.63 | 0.69 |
| 批量送入宿主，每个元素 | ns | | 0.31 | 0.34 | 0.10 | 0.12 |
| 64 KiB 分配与双向复制 | µs | 13.78 | 13.44 | 14.20 | 9.58 | 11.52 |
| 64 KiB 双向复制，复用两端缓冲区 | µs | | 1.93 | 4.06 | 1.68 | 1.79 |
| 反复创建、求值、结束一次环境 | µs | 433.30 | 434.08 | 459.78 | 171.86 | 188.77 |

## 测量边界

* 新进程包括启动宿主、求值、写出结果与退出。先用单独的进程预热文件系统与代码签名缓存。机器同时有其他开发负载，未锁定频率或性能核。
* 首次创建在 Scoop 侧包含初始化共享 Platform、独立 Isolate 和 Context。Node 测的是已启动进程内的 `vm.createContext()`。重复创建在 Scoop 侧每次销毁一个独立 Isolate，Node 使用已有 Isolate 的 `vm.runInNewContext`，旧 Context 随后由 GC 回收。这两行所做的工作不同。
* 纯 JS 运行同一份 [workload.js](../bench/workload.js)。预热 6 次各 50 万轮，再运行 400 万轮 `Math.imul` 与 Uint32Array 读写，结果均为 256889515。其他热测项先执行测量次数的五分之一。重复源码允许引擎内部编译缓存。Node 通过 `vm.runInContext`、`vm.Script` 运行脚本，这包含 Node 的 JS 包装层成本。
* 标量路径使用同一个 JS 加法函数、相同输入和校验和。Node 侧实际编译 [Node-API C 扩展](../bench/addon.c)，用 `napi_call_function` 调 JS、用 `napi_create_function` 接收 JS 回调，以 native handle scope 管理每次调用。Scoop 侧要跨两个有 GC 的运行时。按名称 5 万次、缓存函数和回调各 10 万次。固定双参数行的 Node 侧与通用行使用相同 C 回调。
* 批量路径每次传 4096 字节，共 256 批，每个元素做相同的加一、累加。两端总和均为 134742016。Node 的批量送入 JS 由 JS 驱动，反向的 C 回调直接读 TypedArray，Scoop 反向回调取得独立副本。字节往返每轮共 512 次，两端分别复制 64 KiB。Node 使用两次 Uint8Array 构造或两次 `set`。这些数据展示可选写法的端到端开销，不宜单独推断引擎速度。
* 每种工作负载都有结果校验。批量对比保持计算规则相同，计时按元素归一化。表中没有把不同批量的总和当成逐项调用的总和。

## 性能分析和取舍

用 macOS `sample` 在 release 保留符号的进程上以 1 ms 间隔采样 3 秒，分阶段回看调用栈，并用同一套循环复测。排除等待任务的 V8 工作线程后，初版热点包括原生切换时的 `fesetenv`、临时内存分配、V8 上下文切换与重复的属性名转换。

1. 将按名称查找和调用合并成一次原生操作，避免临时 Global 与二次跨语言。缓存最近一个短属性名在 V8 中的内部化字符串，避免任意键长期驻留。按名称调用降 68%，属性读取降 51%。
2. 线程空闲时创建的首个实例保持 Isolate 与 Context 到关闭。额外的实例按调用进入和退出。每个操作仍有独立 HandleScope、TryCatch，最外层仍跑微任务。常用的零至两参数保存在栈上。缓存函数调用降 42%，已编译脚本降 36%。
3. 通用回调在进入 Scoop 时同时传递前八个简单标量和结果槽。引用、字符串及其余参数按需转换。通用路径耗时降 37%，固定两个参数可进一步免掉临时数组。采样中主要的剩余差距在 ForeignCallback 的受管线程切换、浮点环境恢复、根管理和 V8 自身调用成本。不能在可执行 JS、分配或回调的入口上随意声明 GCLeaf。
4. 读二进制时临时保活 V8 backing store，直接复制为 Scoop 数组。反复分配大数组仍有成本。使用 `writeBytes` 和 `copyBytesTo` 后，64 KiB 往返从 13.44 µs 降为 1.93 µs。循环内可以优先在同一侧完成计算，或批量传递数据。
5. Promise 通过 V8 reaction 精确唤醒对应等待者。取消会注销回调，迟到的结果不访问过期上下文。宿主事件循环在前台队列空闲时退避，Scoop 主动兑现时不必等下一轮定时器。

这组结果支持在现有 Scoop 应用中嵌入长期复用的 V8 实例。纯 JS 计算接近，当时的 JS 到宿主通用回调约为 Node-API 的 5.7 倍，后续改进见[回调性能分析](callback-performance.md)。新建运行环境也有可观成本，不建议每个请求都新建 Isolate。

## 构建与资源

* V8 普通归档 106,358,960 B（101.43 MiB），桥接归档 98,104 B。默认 release 的 hello 为 43,719,184 B，基准程序为 43,852,464 B。性能采样时两个 Scoop 程序均额外保留符号。
* [单独链接脚本](../scripts/measure_link.sh) 先生成 .slib，再用 `/usr/bin/time -l scoop link` 计时。本机单次为 2.50 s，峰值 RSS 1,317 MiB，未计入 V8 编译和 Scoop 源码编译。用 `otool -L` 检查 hello，仅依赖 libSystem、CoreFoundation、libc++。
* 单独的 `cycles` 模式在外层实例存活时预热 200 次，再创建、运行、关闭 1000 个实例，校验和 2000。一次独立运行峰值 RSS 为 19.23 MiB。macOS `leaks -atExit` 报告 0 leaks，同时提示目标不可调试、只读内存可见性受限。这是针对该工作负载的观察。
* 验收覆盖 12 个核心测试、4 个异步测试，包含异步 WebAssembly 编译与 Atomics.waitAsync 超时。另以移动 GC 运行回调重入和取消测试，以频繁 minor GC 运行句柄回收测试。默认工作线程和 8 MiB 工作线程都能将深递归转换为可捕获的 RangeError。初版只给创建参数传栈限制时曾发生 SIGBUS，V8 初始化会重置栈保护值，首次进入后再次设置已修复。

## 复现

先按 [项目说明](../README.md) 准备归档。Node 需要配套的 Node-API 头文件，脚本从可执行文件所在前缀的 `include/node` 查找。以下命令只需要当前版本。

```sh
scoop build bench --release --keep-symbols -o .build/bench
python3 scripts/bench.py --rounds 21
./scripts/measure_link.sh
/usr/bin/time -l .build/linked-bench cycles
leaks -quiet -atExit -- .build/linked-bench cycles
.build/bench profile >.build/profile.log &
sample $! 3 1 -file .build/profile.sample
```

要复测初版，可在临时目录导出该提交的源码并复用同一份已构建的 V8。下列路径在仓库根目录解析。原始逐轮数据保存在 `.build/`，不提交日志。

```sh
mkdir -p .build
base=$(mktemp -d "$PWD/.build/before.XXXXXX")
git archive 39aee6a | tar -xf - -C "$base"
mkdir -p "$base/.build"
ln -s "$PWD/.build/v8" "$base/.build/v8"
"$base/scripts/build_bridge.sh"
scoop build "$base/bench" --release --keep-symbols -o .build/baseline
python3 scripts/bench.py --rounds 21 --baseline .build/baseline --out .build/final.json
```
