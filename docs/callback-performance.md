# JavaScript 回调性能

[返回项目首页](../README.md) · [回调接口](design.md#javascript-调用-scoop) · [性能基准](benchmarks.md)

在向 JavaScript 暴露宿主函数时，优先根据参数和函数行为选择接口。下表列出三个接口在二元加法基准中的耗时中位数和 Scoop 新生代分配量。

| 接口 | 适用条件 | 整数 ns/次 | 小数 ns/次 | 整数 B/次 |
| --- | --- | ---: | ---: | ---: |
| `registerFunction` | 任意数量的参数，可保留参数数组 | 44.61 | 74.65 | 72 |
| `registerBinaryFunction` | 两个参数，可捕获状态 | 37.59 | 73.07 | 0 |
| `registerStaticNumberFunction` | 无捕获的顶层 `@NoGC` 数值函数 | 9.85 | 27.72 | 0 |

`registerBinaryFunction` 保留闭包捕获、异常传播和同步重入能力，省去了每次调用构造参数数组的开销。`registerStaticNumberFunction` 只接受两个 Number，使用它时须满足[静态函数约束](design.md#静态数值函数)。如果计算可以合并，使用[批量传输](benchmarks.md#二进制数据)还能减少跨语言调用次数。

## 调用路径

以下各项均在同一个 JavaScript 循环中执行加法。单位为 ns/次，列出 21 轮的中位数和 P95。

| JavaScript 调用的目标 | 整数中位数 | 整数 P95 | 小数中位数 | 小数 P95 |
| --- | ---: | ---: | ---: | ---: |
| V8 C++ 直接回调 | 7.39 | 10.38 | 13.90 | 34.93 |
| 通过桥接层调用 C++ | 11.31 | 19.17 | 17.76 | 29.89 |
| 通过桥接层调用最小托管回调 | 34.19 | 46.80 | 66.87 | 92.81 |
| 固定二元闭包 | 37.59 | 54.46 | 73.07 | 146.67 |
| 通用闭包 | 44.61 | 77.05 | 74.65 | 125.51 |
| 静态函数，关闭 Fast API | 13.24 | 20.94 | 44.00 | 56.14 |
| 静态函数，允许 Fast API | 9.85 | 11.78 | 27.72 | 35.27 |
| Node-API C 扩展 | 20.88 | 58.12 | 27.56 | 45.37 |

[对照程序](https://github.com/scoop-lang/scoop-v8/blob/main/bench/callbacks/probe.cpp) 在同一份 V8 上安装三种回调。第一种直接在 C++ 中解包并相加。第二种通过 [C++ 桥接层](../native/values.cpp) 的参数槽传递数值，仍由 C++ 做加法。第三种通过可复用的 `ForeignCallback` 进入 Scoop，直接读写槽中的 `Double`，不构造 `JsValue` 参数数组。

整数测项中，从 C++ 槽位回调到最小托管回调，耗时中位数由 11.31 ns 增至 34.19 ns。使用固定二元闭包时为 37.59 ns，使用通用闭包时为 44.61 ns。进入 Scoop 托管回调的增量大于这两种闭包接口之间的差值。不同路径分别运行，这些差值只能用于比较完整调用路径。

静态函数可由 V8 在合适的调用点使用 Fast API。关闭 Fast API 的对照组通过 `--no-turbo-fast-api-calls` 运行同一个静态函数。两组结果反映这一选项对该工作负载的影响，实际应用中能否使用 Fast API 取决于 V8 的优化决策。

### 排除 JavaScript 循环

下表由 C++ 循环通过同一个间接调用点传入两个数并读取返回值。每种路径各运行 21 轮，列出中位数。这里没有 JavaScript 执行、V8 参数转换或 JIT 优化。

| 被调函数 | 整数 ns/次 | 小数 ns/次 |
| --- | ---: | ---: |
| C++ 函数 | 1.37 | 1.37 |
| Scoop 静态 `@NoGC` 函数 | 10.57 | 10.56 |
| Scoop 可复用托管回调 | 26.93 | 26.85 |

## 参数类型与结果类型

令 `x = i & 255`。下表使用 13 轮独立测量，将输入是否含小数与结果是否为整数分开比较。单位为 ns/次，列出中位数。

| 输入 | 结果 | V8 C++ | 二元闭包 | 通用闭包 | 静态函数 | Node-API |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| `x, 1` | 整数 | 7.27 | 38.89 | 43.60 | 10.21 | 17.06 |
| `x + 0.5, 0.5` | 整数 | 11.88 | 70.82 | 81.73 | 27.64 | 27.42 |
| `x, 0.75` | 小数 | 15.36 | 76.92 | 77.04 | 25.70 | 22.10 |
| `x + 0.25, 0.5` | 小数 | 18.08 | 73.33 | 73.52 | 27.97 | 26.13 |

即使结果同为整数，使用小数参数时二元闭包的中位数也从 38.89 ns 增至 70.82 ns。纯 C++ 驱动下的托管回调对两组输入耗时接近。估算实际开销时应使用有代表性的 JavaScript 参数和返回值。

另外两组固定二元闭包分别处理字符串和 BigInt。读取 `"ABC"` 与 `"defg"` 并计算 UTF-8 总字节数的中位数为 112.21 ns，将 `40n` 和 `2n` 转为 `Long` 后相加为 53.61 ns。两组都向 JavaScript 返回 Number。

## 测量方法

硬件和工具版本见[测量环境](benchmarks.md#测量方法)。[测量脚本](https://github.com/scoop-lang/scoop-v8/blob/main/scripts/bench_callbacks.py) 为每个调用路径和工作负载启动独立进程，逐轮轮换起点、交替正序与逆序。Scoop 和 Node.js 运行相同的 [JavaScript 循环](https://github.com/scoop-lang/scoop-v8/blob/main/bench/callbacks/loops.js)。Node.js 通过 [Node-API C 扩展](https://github.com/scoop-lang/scoop-v8/blob/main/bench/addon.c) 调用宿主。

每个进程预热 131,072 次，再测量 524,288 次调用。整数输入为 `x` 与 `1`，小数输入为 `x + 0.25` 与 `0.5`。每轮分别校验总和 67,371,008 和 67,239,936。计时包含循环和累加，不含进程启动、函数注册、脚本加载与输出。P95 表示各轮平均耗时的第 95 百分位数。

B/次由计时区间前后 `gcNurseryState()` 的分配字节数之差除以调用次数得到，只统计 Scoop 新生代。V8 堆、原生内存和栈空间均不计入。

## 复现

按[性能基准](benchmarks.md#复现)准备 macOS 上的原生库和 Node.js 头文件。在仓库根目录运行以下命令。`--probe` 生成的对照库只链接到回调基准程序。

```sh
python3 scripts/build_bridge.py --probe
scoop build bench/callbacks --release -o .build/callbacks
python3 scripts/bench_callbacks.py --rounds 21 --out .build/callbacks.json
python3 scripts/bench_callbacks.py --shapes --rounds 13 --out .build/shapes.json
```

`.build/callbacks.json` 和 `.build/shapes.json` 记录各轮耗时、Scoop 新生代计数和版本信息。要单独运行一个工作负载，可执行 `.build/callbacks pair fromHost` 查看固定二元闭包的整数结果。
