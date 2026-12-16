# Scoop 嵌入 V8 的方案

首个交付目标为 macOS ARM64 上可独立运行的 Scoop 应用。宿主负责文件、网络、计时、协程和调试传输。JavaScript 侧只获得 ECMAScript、V8 默认内建能力与宿主主动注册的函数和模块。应用无需启动 Node.js，也无需修改 Scoop 编译器、GC 或调度器。

## 构建与边界

```text
Scoop 应用 ── scoop.v8.asyncio（可选）
    │             │
    └─────── scoop.v8
                  │ @Extern / @CLayout / ForeignCallback
             C ABI 桥接层
                  │ V8 C++ API
             v8_monolith
```

固定 V8 14.6.202.34 与 DEPS 中的依赖提交。使用 Xcode、GN 和 Ninja 生成 release 静态库，内含启动快照、ICU 数据、Inspector 和 WebAssembly。使用系统 libc++，与本机 Node 的布局一致，关闭指针压缩和 V8 Sandbox。关闭需要 Rust 工具链的 Temporal。适用于受信任脚本，禁止把同进程执行当作不可信代码隔离。应用启用 Hardened Runtime 时需根据签名配置处理 JIT entitlement。

C++ 仅操作 V8 和平台资源，通过 C ABI 传递固定宽度的值、指针和 UTF-8 字节数。桥接层与 V8 一起预编译，按 triple 绑定静态库，普通 Cone 消费方无需知道 C++ 编译宏。升级引擎时重新构建二者，复核 ABI 与性能。源码和二进制分发应带上 V8 和依赖的许可证。

## 所有权与执行

* 进程共享一次初始化的 V8 Platform。每个 JsRuntime 独占一个 Isolate、一个 Context 和自己的模块表。独立实例可并行。同一实例的所有操作和 close 只在创建线程执行，禁止从回调内部关闭。延迟任务由宿主在该线程推进。线程上首个独占实例保持进入状态，额外实例按调用进入与退出。实例交错使用时会恢复之前的 Isolate。
* 按 pthread 的真实栈边界设置栈限制，为 C++、异常和回调预留空间。工作线程可用 scoop.platform 的 ThreadAttributes 显式设置栈大小。递归越界应成为可捕获的 JS RangeError。
* 用 use 或 try/finally 确定性关闭 runtime。V8 临时对象只存在于 HandleScope。跨调用的引用由 Global 保活，单个句柄可以显式释放。Scoop 的 release 钩子只提交句柄回收请求，GC 线程不操作 V8。所有者在调用边界清理，关闭时重置所有剩余 Global，并允许 Scoop 包装对象更晚回收。
* 标量复制传递，区分 undefined、null、Boolean、Number（保留 NaN 和负零）、BigInt 与字符串。不能无损转成 64 位的 BigInt 保留 V8 引用。字符串带长度，可含 NUL，孤立代理项输出为 U+FFFD。字节用 Uint8Array 等视图按实际范围复制，指针不跨借用期。引用禁止跨 runtime 混用。
* JS 调用宿主时，前八个参数中的原始值随回调一次传入，文本缓冲区归当前调用帧所有。对象、超宽 BigInt 和超出八项的参数按需读取，避免为未读取的值创建持久句柄。通用回调可保留整个参数数组，固定二元回调严格检查参数个数。
* 通过可复用 ForeignCallback 保活闭包。JS 回调允许同步重入；捕获 Scoop 异常并显式转为 JS Error。TryCatch 将 JS 异常的消息、文件、行列和栈传回 Scoop，业务失败后运行环境可继续使用。关闭时先解除 V8 一侧的可达性，再释放回调注册。

纯数值二元函数另有显式入口 `registerStaticNumberFunction`。参数是顶层 `@NoGC` 函数的 C ABI 地址，必须在整个 runtime 生命周期有效。函数不捕获、不分配、不抛异常、不调用 JS。只有创建线程在 Scoop 同步进入 V8 期间才能调用这个静态入口。JS 端严格要求两个 Number。普通入口负责校验和抛错，V8 优化调用点可以通过 Fast API 使用相同的静态地址。两条路径均使用编译器生成的浮点环境适配。

## 模块、异步和调试

以宿主登记的模块名作为虚拟路径。静态 import 和动态 import() 共用相对路径解析、模块缓存和求值状态，支持循环引用、import.meta.url 与顶层 await。宿主可在执行前用自己的加载策略提供源文本，解析器本身不读取磁盘或网络。

最外层执行结束后推进微任务。宿主可显式泵送 V8 前台任务，读取未处理的拒绝，并创建可由 Scoop 兑现或拒绝的 Promise。独立的 asyncio Cone 在单线程事件循环上把等待转换为挂起，并让 suspend 函数返回 JS Promise。等待须让出执行权，取消等待不应销毁仍由 JS 使用的对象。关闭前由宿主结束关联协程。实际实现用 V8 的 Promise reaction 按登记编号唤醒等待者，取消后解绑。等待期间前台队列空闲时轮询间隔从 1 ms 退避到 16 ms。JS 或 Scoop 主动兑现会直接唤醒对应协程。

Inspector 使用进程内会话，接收协议 JSON，输出响应和通知。由宿主选择传输方式，不监听端口。没有交互式调试器时避免在断点无限等待。

## 验收与性能

1. 用真实 Scoop release 可执行文件求值 42，确认静态链接与无需外置数据。
2. 覆盖转换、异常恢复、双向调用及嵌套、对象和二进制、GC、线程归属与栈限制。
3. 覆盖模块缓存与错误、Promise 与协程双向完成、Inspector 执行。
4. 记录归档、程序体积、构建时间与峰值内存，测量冷启动、热调用、纯 JS、两方向边界、数据传递与重复创建销毁。与同机 Node.js 用同一工作负载、校验和、预热和多轮采样对照。保留优化前基线，针对实测热点重测。

参考 [V8 嵌入指南](https://v8.dev/docs/embed)、[GN 构建指南](https://v8.dev/docs/build-gn)、[Inspector 集成](https://v8.dev/docs/inspector) 与 [V8 对不可信代码的建议](https://v8.dev/docs/untrusted-code-mitigations)。
