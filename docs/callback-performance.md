# JS 调 Scoop 的回调成本

**最大的开销来自原生代码进入 Scoop 托管闭包。** 对原来的二元加法，优化前同一份 V8 上从 C++ 槽位回调换成最小托管回调，耗时增加 51.45 ns。通用接口与 Node-API 的差值为 69.23 ns，这一步约占 74%。两个数来自下文的分层对照。它们是不同程序中位数的差，不能当作逐条指令的排他耗时。

## 5.7 倍从哪里来

[原报告](benchmarks.md) 的数字为 89.11 / 15.58 = 5.72。原程序的 JS 循环调用宿主 10 万次，传入 `i & 255` 和 `1` 并累加返回值。Node 端的 [C 扩展](../bench/addon.c) 通过 [Node-API](https://nodejs.org/api/n-api.html) 读取参数、执行加法、创建结果。[Node v26.15.0 的实现](https://github.com/nodejs/node/blob/v26.15.0/src/js_native_api_v8.cc) 使用 V8 的普通函数回调。C 扩展无需进入另一个托管运行时。

同机重跑原基准，每轮轮换启动三个新进程，21 轮中位数如下，单位为 ns/次。每个结果都校验总和 12,842,320。

| 原测项 | 修改前 | 修改后 | Node-API | 修改后 / Node |
|---|---:|---:|---:|---:|
| `registerFunction` | 83.10 | 70.43 | 14.98 | 4.70× |
| `registerBinaryFunction` | 77.42 | 66.52 | 14.02 | 4.75× |

两行的 Node 端调用同一个 C 函数，计时位置不同。只在同一行内比较。修改前后都使用 Scoop 0.1.0-alpha.5，另用旧版 alpha.4 程序复核，修改前各 13 轮通用回调分别为 82.56 与 82.11 ns。原始 5.72× 受环境和轮次影响。

## 分层对照

[专用程序](../bench/callbacks/src/main.scoop) 每个进程只测一种入口。JS 和 Node 共用 [loops.js](../bench/callbacks/loops.js) 的同一函数，先热身 131,072 次，再测 524,288 次，整数总和为 67,371,008。计时不含进程启动、注册、编译和输出。按轮次轮换起点和正反顺序。表中是 21 轮的中位数和修改后 P95，P95 是轮平均值的分位数。B/次只含 Scoop nursery 的增量，按每次调用四舍五入，V8 堆和 C++ 分配不在其中。

| 路径 | 修改前 ns | 修改后 ns | P95 ns | B/次 |
|---|---:|---:|---:|---:|
| 直接调用 V8 C++ 加法回调 | 6.40 | 6.37 | 6.62 | 0 |
| 经过实际桥接和 Wire 槽位，C++ 加法 | 13.92 | 9.91 | 10.22 | 0 |
| 同一槽位入口，最小 ForeignCallback，直接读写 Double | 65.37 | 61.03 | 62.43 | 32 |
| 固定二元闭包，使用 JsValue | 77.34 | 66.44 | 67.34 | 32 |
| 通用闭包，可保留 Array | 83.44 | 70.22 | 71.16 | 104 |
| 静态二元函数，禁用 Fast API | — | 21.00 | 21.49 | 0 |
| `registerStaticNumberFunction` | — | 17.72 | 18.39 | 0 |
| Node-API C 扩展 | — | 14.21 | 15.03 | — |

在这组较长的独立循环里，通用闭包耗时减少 15.8%，二元闭包减少 14.1%，两项都在 21 轮中全部快于配对的旧版。优化后通用闭包为 Node-API 的 4.94 倍，静态入口为 1.25 倍。不要将静态入口的数字用于估计任意闭包。

[纯原生驱动](../bench/callbacks/probe.cpp) 去掉了 V8。循环通过同一间接调用点传入两个数并读取结果，C++ 为 1.23 ns，静态 `@NoGC` 为 17.37 ns，可复用托管回调为 53.79 ns。改用小数分别为 1.23、17.29、53.82 ns。约 52 ns 的额外开销在没有 V8 时依然存在。该探针只链接到诊断程序。

## 已做的优化

- [C++ 回调](../native/values.cpp) 将常见的两个 Number 直接写入栈上槽位，直接设置数值返回值。[Scoop 端](../src/runtime.scoop) 同时解码两个数，固定回调不建数组，通用入口仍为每次调用提供独立数组。保留了原有的异常、引用归属和重入语义。
- 前八个参数里的字符串和 64 位内 BigInt 随回调传入，省掉逐参数的原生往返。字符串缓冲区属于当前帧。对象、超宽 BigInt 和第九个以后的参数仍按需读取。两个短字符串取 UTF-8 长度之和从 156.38 降至 132.65 ns，两个 BigInt 转整数求和从 115.10 降至 80.28 ns。
- 对纯数值函数增加[显式静态入口](../README.md#高频数值回调)。编译器生成的静态 C trampoline 仍保存并恢复浮点环境。只有原线程同步进入 V8 时才会调用该地址。普通 V8 入口严格检查参数个数和类型，优化后的调用点可使用 [V8 Fast API](https://github.com/v8/v8/blob/14.6.202.34/include/v8-fast-api-calls.h)。[参数个数匹配](https://github.com/v8/v8/blob/14.6.202.34/src/compiler/fast-api-calls.cc)和 [Number 类型检查](https://github.com/v8/v8/blob/14.6.202.34/src/compiler/simplified-lowering.cc)由 V8 处理。需要重入 JS、捕获状态或抛异常时继续使用托管入口。若业务本身能够合并多项操作，可用[批量传输](benchmarks.md)摊薄边界次数。

## 为什么还要测小数

21 轮中的小数组使用 `(i & 255) + 0.25` 和 `0.5`，总和为 67,239,936。通用闭包从 109.99 降至 97.26 ns，固定二元从 103.53 降至 95.44 ns。静态入口关闭 Fast API 为 37.73 ns，开启为 26.59 ns。Node-API 为 18.61 ns。

另做 13 轮交叉试验。令 `x = i & 255`，下表的每列都是同样的加法，单位为 ns/次。

| 输入 | 结果 | V8 C++ | 最小托管 | 通用闭包 | 静态入口 | Node-API |
|---|---|---:|---:|---:|---:|---:|
| x, 1 | 整数 | 6.38 | 60.61 | 69.79 | 17.50 | 14.15 |
| x + 0.5, 0.5 | 整数 | 7.29 | 85.15 | 92.88 | 26.43 | 15.50 |
| x, 0.75 | 小数 | 9.67 | 83.22 | 92.91 | 26.06 | 17.24 |
| x + 0.25, 0.5 | 小数 | 10.66 | 89.65 | 96.74 | 25.87 | 18.65 |

普通 V8 回调通过 [Number::New](https://github.com/v8/v8/blob/14.6.202.34/src/api/api.cc#L9524-L9534) 返回数值。可表示的小整数能用 Smi，其他数值通常需要 [HeapNumber](https://github.com/v8/v8/blob/14.6.202.34/src/heap/factory-base-inl.h#L50-L57)。第二行即使返回整数也显著变慢，纯原生驱动又几乎没有变化。仅靠返回值装箱无法解释全部差距。后续可对照 V8 优化代码中输入的表示、浮点累加与进入回调的 FPCR/FPSR 操作，当前数据不足以分配各自的责任。

## 托管边界的证据

- 已注册线程命中 [TLS 快速返回](https://github.com/scoop-lang/scoop/blob/6bce0696be079be4584a9f1736710ad47b106780/runtime/src/thread/foreign.c#L27-L41)。循环没有反复创建线程。每次托管调用仍需进入 managed 状态、处理 GC 握手、解析闭包并[登记原生根](https://github.com/scoop-lang/scoop/blob/6bce0696be079be4584a9f1736710ad47b106780/runtime/src/gc_binding/root_frames.c#L8-L36)，之后切换上下文、调用闭包并恢复。
- 在保留符号的 release 上用 macOS `sample` 每 1 ms 采样 3 秒，仅统计主线程。修改后通用加法的 2,222 个样本中，1,198 个包含 `scoop_runtime_float_enter/leave`（53.9%），其中 1,003 个经过 `fegetenv/fesetenv`。216 个经过 `pthread_mutex_lock/unlock`（9.7%）。纯原生循环调用最小托管回调时，2,353 个样本里浮点环境占 1,514 个（64.3%）。静态入口采样命中 `fastNumber` 和浮点适配，没有经过 `scoop_runtime_callback_invoke`。采样有指令停顿和归因偏差，栈内的采样占比不能当成优化后能节省的时间比例。
- 用 `gcNurseryState()` 在计时区间外读差值。最小托管和二元闭包每次均约 32 B，通用闭包额外 72 B。通用闭包每轮的 minor GC 次数中位数为 52，总暂停中位数为 127 µs，约占 0.34%。这只衡量 minor 暂停，分配、根维护和握手仍要消耗时间。静态入口没有逐次的 Scoop 堆分配。

## 给 Scoop 编译器和 runtime 的优化方案

以下是基于 [Scoop 6bce0696b](https://github.com/scoop-lang/scoop/tree/6bce0696be079be4584a9f1736710ad47b106780) 的建议。本次仅改 scoop-v8。建议先在 Scoop 自己的测试中建立和 [probe.cpp](../bench/callbacks/probe.cpp) 等价的同线程循环，按下面的顺序分开测量、验收。

1. **减少 AArch64 浮点环境的重复操作。** [当前实现](https://github.com/scoop-lang/scoop/blob/6bce0696be079be4584a9f1736710ad47b106780/runtime/src/platform/arch/aarch64_float_environment.c#L7-L24) 在保存完整 FPCR 之外调用一次 `fegetenv`、两次 `fesetenv`，还显式设置和还原 FPCR。这是静态和托管回调都能受益的一处。先确认 Darwin arm64 的 CRT 环境与 FPCR、FPSR 全部有效位的对应关系。原型只在等价的目标上直接读写寄存器，保存控制字和状态字，建立 Scoop 所需的舍入、陷阱、非正规数及异常标志状态，退出时逐位恢复。再单测初始值已符合合同时跳过冗余写的收益。即使入场状态相同，函数体也可能改变异常标志。保留退出恢复以及其他平台的实现。用非默认舍入、FTZ、NaN、次正规数、预置异常位、嵌套回调及异常退出做差分测试。
2. **缩短同线程可复用回调的管理路径。** [注册表](https://github.com/scoop-lang/scoop/blob/6bce0696be079be4584a9f1736710ad47b106780/runtime/src/callback.c#L300-L402) 在每次调用前后各加锁一次，维护活跃调用、所有权和首个失败。[线程切换](https://github.com/scoop-lang/scoop/blob/6bce0696be079be4584a9f1736710ad47b106780/runtime/src/thread/transitions.c#L51-L115) 又分别锁线程表，两处合计四对。解析 [GC handle](https://github.com/scoop-lang/scoop/blob/6bce0696be079be4584a9f1736710ad47b106780/runtime/src/gc/handles.c#L119-L128) 时至少再加一次根锁。先复用已读的 TLS 线程状态，将闭包和可选快照一次解析并登记到现有根帧。再对明确限定同线程且同步的 reusable 回调试验外层调用期间持有活跃引用，减少内层注册表访问。注册表可扩容，不能把表项地址跨调用缓存。保留原有 cookie 代次、失败记录、释放和嵌套语义。世界停止握手单独评估，必须证明遇到并发 GC 时的状态发布和唤醒正确。跨线程、one-shot、异常及竞争情况先走现有路径。
3. **减少空任务上下文的分配。** [MIR 回调适配器](https://github.com/scoop-lang/scoop/blob/6bce0696be079be4584a9f1736710ad47b106780/compiler/mir-lower/src/body/callbacks/adapter.rs#L98-L115) 每次执行 `fork`，再切换任务上下文。[LIR 降低](https://github.com/scoop-lang/scoop/blob/6bce0696be079be4584a9f1736710ad47b106780/compiler/lir-lower/src/function/task_context.rs#L47-L73) 为此分配并写入两个引用。在注册快照为空、无 execution 的路径试验按需物化独立 TaskContext。必须先隔离调用者的上下文，首次需要写入或观察任务身份时再创建。不能简单沿用调用线程当前的上下文。检查不同注册、递归、并发、任务派生和异常展开时的值及恢复顺序。验收指标为最小回调每次的 nursery 分配从 32 B 接近零，同时测吞吐。
4. **最后再看编译器的参数转发。** [C trampoline](https://github.com/scoop-lang/scoop/blob/6bce0696be079be4584a9f1736710ad47b106780/compiler/codegen/src/c_bridge.rs#L349-L411) 生成参数地址数组和结果槽，再进入统一网关。先看前面几项优化后的机器码和采样。若指针间接访问仍显著，再对常见标量签名试验定型转发，保留精确签名、根和异常约定。目前没有单独的测量支持把这里列为首要瓶颈。

每步都同时对照静态函数、空闭包、捕获闭包和真实 JS 循环，分别记录整数和小数。并发释放与重入、foreign thread、GC 移动、抛错和线程退出是必要正确性用例。普通托管回调会分配且允许重入，不能用 `@GCLeaf` 绕过这些边界。

## 重建复核

另在新目录从 `8051fe6` 导出源码，重建旧版桥接、诊断程序和原基准，再轮换跑 21 轮。独立基准的通用回调从 83.69 降至 70.21 ns，固定二元从 77.44 降至 66.44 ns，静态入口 17.79 ns，Node-API 14.34 ns。原基准的通用回调从 83.58 降至 70.92 ns，Node-API 15.13 ns。

完整基准还有两个需要注意的读数。对比原工作目录留下的旧构建，重复 `eval` 从 272.60 上升到 283.00 ns，按名称调用从 118.38 上升到 120.84 ns。换成新目录重建的旧版后，分别为 282.80 → 282.50 ns 和 136.00 → 122.32 ns。两项对旧构建的选择敏感，不能据此确认稳定的性能变化。缓存函数调用的两次对照均在 81 ns 左右。

## 复现

2026-12-16，Apple M4 Pro、64 GiB、macOS 27.3、arm64。Scoop 0.1.0-alpha.5，V8 14.6.202.34。Node.js v26.15.0 自带 14.6.202.34-node.58。两份引擎的补丁和编译选项有差异。没有锁定频率和核心，按同轮配对判断变化。Scoop 代码版本为 `f928284`，`a8c908f` 只改诊断程序，补充了小数交叉测试。基线 `8051fe6` 在 `c165dfc` 之上只加了测量代码。

按 [README](../README.md) 准备 V8、Node 及其配套头文件。在仓库根目录运行，保留每轮 JSON 于忽略目录。

```sh
./scripts/build_bridge.sh
./scripts/build_bridge.sh --probe
scoop build bench --release --keep-symbols -o .build/bench
scoop build bench/callbacks --release --keep-symbols -o .build/callbacks

base=$(mktemp -d "$PWD/.build/callback-base.XXXXXX")
git archive 8051fe6 | tar -xf - -C "$base"
mkdir -p "$base/.build"
ln -s "$PWD/.build/v8" "$base/.build/v8"
"$base/scripts/build_bridge.sh"
"$base/scripts/build_bridge.sh" --probe
scoop build "$base/bench" --release --keep-symbols -o .build/basebench
scoop build "$base/bench/callbacks" --release --keep-symbols -o .build/basecallbacks

python3 scripts/bench.py --rounds 21 --baseline .build/basebench
python3 scripts/bench_callbacks.py --rounds 21 --baseline .build/basecallbacks
python3 scripts/bench_callbacks.py --shapes --rounds 13 --out .build/shapes.json
```

单独采样时把 `array` 换成 `loop_managed` 可排除 V8，静态入口 `static` 运行较短，可将采样时间改为 1 秒。

```sh
.build/callbacks array fromHost profile >.build/profile.txt &
pid=$!
sample "$pid" 3 1 -file .build/array.sample
wait "$pid"
```

发布构建的 14 项核心测试、4 项异步测试和示例程序（输出 42）通过。回调相关 4 项测试分别在移动 GC 和高频 minor GC 下通过。压测开关只用于验证，性能测量关闭这些开关。
