# 运行环境与 API

[返回项目首页](../README.md) · [构建与发布](build.md) · [回调性能](callback-performance.md)

## 创建和关闭运行环境

`JsRuntime` 包含一个 V8 Isolate、一个 Context 和独立的模块表。同一实例内的脚本共享全局对象。需要隔离全局状态时创建不同的实例，需要保留脚本状态时复用同一个实例。

在创建线程上调用和关闭 `JsRuntime`。多个线程可以各自创建实例并行执行。跨线程访问会抛出 `IllegalStateException`。

使用 `use` 或 `try/finally` 管理生命周期。调用尚未返回或仍有协程等待 Promise 时，`close()` 会抛出 `IllegalStateException`。关闭运行环境前，请先结束关联的协程和回调。

需要从其他线程取消执行时，在创建线程取得 `js.interruptKey()`，将返回的整数交给发起取消的线程。调用 `interruptJs(key)` 会请求 V8 停止脚本。运行时关闭会注销这个编号，之后调用返回 `false`。宿主仍需在创建线程清理事件循环和资源。

`js.installValueCodec()` 在当前上下文安装 `__scoopSerialize`、`__scoopDeserialize` 和 `__scoopContinuation`。前两个函数用 V8 的序列化格式在值与 Uint8Array 之间转换，支持循环引用、BigInt 和类型化数组。跨线程时先复制字节，每个实例自行反序列化。第三个函数用于保存随 Promise 传递的上下文，传入新值时返回原先的值。宿主可在初始化后保存函数引用并删除全局入口。

V8 按当前线程的实际栈边界限制 JavaScript 递归深度。深递归会触发可捕获的 `RangeError`。宿主可以通过 `ThreadAttributes(stackSize = 8388608L)` 为工作线程预留 8 MiB 栈空间，详见[工作线程示例](https://github.com/scoop-lang/scoop-v8/blob/main/examples/hello/src/main.scoop)。

## 执行脚本和调用函数

| 操作 | 方法 |
| --- | --- |
| 执行源码并取得最后一个表达式的值 | `js.eval(source, file)` |
| 重复执行同一段源码 | `js.compile(source, file)` 返回 `JsScript`，每次调用 `run()` |
| 读写全局属性 | `js.get(name)` 和 `js.set(name, value)` |
| 按全局名称调用 | `js.call(name, args...)` |
| 复用同一个函数 | `js.get(name).asFunction()` 返回 `JsFunction`，每次调用 `call(...)` |
| 指定 JavaScript 的 `this` | `obj.callMethod(name, args...)` 或 `fn.apply(receiver, args)` |

下面的两次执行共享同一个全局变量，依次输出 `41` 和 `42`。

```scoop
package example

import scoop.v8.*

fun main() {
    JsRuntime().use { js ->
        js.eval("var count = 40")
        js.compile("++count", "counter.js").use { script ->
            println(script.run().asInt())
            println(script.run().asInt())
        }
    }
}
```

编译或执行 JavaScript 失败时抛出 `JsException`。通过 `message`、`file`、`line`、`column` 和 `stack` 定位错误。为 `eval` 和 `compile` 指定有意义的文件名，便于关联脚本和异常栈。捕获异常后可以继续使用当前实例。

## 值转换和引用

| JavaScript 值 | Scoop 表示和读取方式 |
| --- | --- |
| `undefined`、`null` | `JsValue.Undefined` 和 `JsValue.Null` 是两个不同的值 |
| Boolean | `asBoolean()` |
| Number | `asDouble()` 保留 NaN 和负零。`asInt()` 只接受能精确表示为 `Int` 的整数 |
| BigInt | `asLong()` 或 `asULong()`。超出 64 位范围时使用 `js.toJsString(value)` 获取十进制文本 |
| String | `asString()`，支持内嵌 NUL，孤立代理项在转为 UTF-8 时替换为 U+FFFD |
| Object、Array、Function、Promise | 分别通过 `asObject()`、`asArray()`、`asFunction()` 和 `asPromise()` 访问 |

类型不匹配时，读取方法会抛出 `IllegalArgumentException`。显式的 JavaScript 字符串转换使用 `js.toJsString(value)`。JSON 编解码使用 `js.parseJson(source)` 和 `js.stringify(value)`。

对象引用属于创建它的运行环境，不能传给其他实例。对同一 `JsValue` 取出的不同视图共享句柄。关闭其中一个视图后，其余视图也随之失效。在长循环中及时关闭临时引用可以减少 V8 中保留的对象。

`js.newObject()` 和 `js.newArray()` 创建对象和数组。普通属性可用下标读写。使用 Symbol 作为键时，调用 `getProperty` 和 `setProperty`。

## 二进制数据

`js.bytes(input)` 将 `Array<Byte>` 复制为 JavaScript 的 `Uint8Array`。`copyBytes()` 返回独立副本。读取子视图时只复制视图覆盖的字节。

反复传输相同大小的数据时，可以重用两端的缓冲区。用 `writeBytes(input)` 写入已有视图，用 `copyBytesTo(output)` 将内容复制到 `MutableArray<Byte>`。两种操作都要求缓冲区长度与视图的字节数一致。

## JavaScript 调用 Scoop

`registerFunction` 接收完整的参数数组。`registerBinaryFunction` 接收两个独立参数，省去参数数组的分配。两种回调都可以捕获状态、同步调用 JavaScript 和抛出异常。回调抛出的异常会转换为 JavaScript 可捕获的 `Error`。

已注册的闭包由 `JsRuntime` 保持引用直到关闭。同名注册会替换全局属性，JavaScript 之前保存的函数引用仍能调用原闭包。

### 静态数值函数

`registerStaticNumberFunction` 接受签名为 `(Double, Double) -> Double` 的静态函数指针。JavaScript 调用者必须传入两个 Number。调用点满足 V8 的优化条件时可以使用 Fast API。

```scoop
package example

import scoop.v8.*

@NoGC
private fun addNumbers(a: Double, b: Double): Double = a + b

fun main() {
    JsRuntime().use { js ->
        @Unsafe {
            js.registerStaticNumberFunction("add", ::addNumbers)
        }
        println(js.eval("add(40.5, 1.5)").asInt())
    }
}
```

调用方负责保证函数地址在整个运行环境生命周期内有效。函数必须是无捕获的顶层 `@NoGC` 函数，不能分配对象、抛出异常或重入 JavaScript。需要这些能力时使用托管闭包接口。

## ES 模块

`defineModule(name, source)` 将源码登记到当前实例的虚拟模块表。`JsModule.evaluate()` 和 `js.importModule(name)` 都返回 Promise，成功时结果是模块命名空间对象。

需要同步求值的宿主可以调用 `js.importModuleSync(name)`，直接取得模块命名空间 `JsObject`。它复用异步导入的解析、链接和模块实例。只要模块图中包含顶层 `await`，同步导入就会在求值前抛出 `JsException`。调用方仍可以通过异步导入执行该模块图。

静态 `import` 和动态 `import()` 共享同一套解析规则、模块缓存和求值状态。默认路径以 `/` 为根。`./` 和 `../` 相对导入方解析，裸名称从根解析。模块支持循环引用、`import.meta.url` 和顶层 `await`。宿主负责提供源文本和外部资源，运行环境没有 Node.js 的 `require` 或内置文件加载器。

宿主可以在首次登记或导入模块前调用一次 `js.setModuleLoader(resolve, load)`。两个回调都在当前实例的创建线程上同步执行，不能在回调中递归加载模块。

- `resolve(specifier, referrer)` 返回非空的规范名称。入口和 `defineModule` 的 `referrer` 为 `None`，静态和动态导入会传入引用方的资源名。解析器需要自行处理相对地址。返回值同时用作缓存键、异常中的资源名和 `import.meta.url`。
- `load(name)` 接收规范名称，返回源码。已经通过 `defineModule` 登记的源码优先，缓存命中时不再调用 `load`。若加载抛出异常，则不缓存该次失败。动态导入的异常会拒绝 `import()` 返回的 Promise。

默认加载器及 `setModuleLoader` 拒绝带属性的导入。需要接受导入属性时，改用 `js.setModuleLoaderWithAttributes(resolve, load, validate)`。静态和动态导入在解析后为每一项属性调用 `validate(name, key, value)`，命中模块缓存时同样校验。宿主可以检查 `with { type: "json" }` 是否指向 JSON 资源，抛出异常即可拒绝导入。属性不参与缓存键，宿主仍需在 `load` 中提供可编译的 ES 模块源码。

例如可以把两个名称映射到同一个内置模块。以下片段在现有的 `JsRuntime` 实例上运行。

```scoop
js.setModuleLoader(
    { name, _ -> if (name == "math") "app:math" else name },
    { name ->
        if (name != "app:math") throw IllegalArgumentException(Some(name))
        "export const answer = 42"
    }
)
println(js.importModule("math").result().asObject()["answer"].asInt())
```

## Promise 和事件循环

最外层脚本调用结束时会处理微任务。`js.pump(limit)` 非阻塞地执行微任务和已就绪的前台任务，默认最多处理 32 个前台任务。需要等待 WebAssembly 编译等后台工作时，应持续在创建线程上推进前台任务。

`js.hasPendingBackgroundTasks` 查询 V8 报告的后台工作，例如 WebAssembly 编译。它不统计宿主定时器、未完成的 Promise 或所有延迟前台任务。宿主决定退出时，若模块仍在等待，可用 `js.stalledTopLevelAwait()` 取得一处顶层 `await` 的 `JsException` 诊断。无法定位时返回 `None`。查询不会取消求值。

### 读取和完成 Promise

`promise.state` 返回 `Pending`、`Fulfilled` 或 `Rejected`。`result()` 立即读取结果。若 Promise 仍在等待或已被拒绝，该调用抛出 `JsException`。`js.takeUnhandledRejection()` 取出一个尚未处理的拒绝原因，队列为空时返回 `None`。

要从 Scoop 完成异步操作，调用 `js.deferred()` 创建 `JsDeferred`，向 JavaScript 返回它的 `promise`。操作结束时调用 `resolve(value)` 或 `reject(reason)`，然后关闭 `JsDeferred`。每个实例只能完成一次。

### 使用协程等待结果

在创建线程的 `eventLoop().run` 中使用 `promise.await()` 或 `js.evalAsync(...)`。`evalAsync` 对普通值直接返回，遇到 Promise 时挂起等待。`registerAsyncFunction` 将挂起函数绑定到给定协程作用域，调用时向 JavaScript 返回 Promise。参见[异步示例](../README.md#等待-promise)。

如果宿主已经统一调用 `js.pump()`，可用 `promise.await(pump = false)` 等待结果，避免为每个请求或流数据块启动额外的轮询协程。宿主仍须在所属事件循环上驱动 V8 前台任务。

已有事件循环的宿主可以用 `waitForSettlement()` 挂起等待，在同一线程的事件循环中调用 `pump()` 推进任务，恢复后调用 `result()` 读取结果。取消等待会注销对应的回调，JavaScript 仍可继续完成该操作。

## Inspector

每个运行环境提供一个按需创建的进程内 [V8 Inspector](https://v8.dev/docs/inspector) 会话。通过 `js.inspector.use` 管理会话，使用 `dispatch(json)` 发送 DevTools Protocol 请求，用 `receive()` 依次读取响应和通知。队列为空时返回 `None`。

宿主负责调试传输。会话不监听网络端口，收到暂停事件时会自动恢复执行。完整的协议调用见 [Inspector 示例](../tests/features.scoop)。

## 原生实现

`scoop.v8` 使用 `@Extern` 和 `@CLayout` 与[桥接层](../native/engine.hpp)交换固定宽度的值、句柄和带长度的 UTF-8 数据。进程共享一个 V8 Platform。每次操作使用独立的 `HandleScope` 和异常捕获范围，跨调用保留的引用由 V8 `Global` 持有。

Scoop GC 回收包装对象时只提交释放请求。创建线程在调用边界处理这些请求，关闭运行环境时清空其余持久句柄并释放已注册的回调。这样，回收线程无需进入 V8。

引擎启用了 ICU、WebAssembly 和 Inspector。当前构建关闭了指针压缩、V8 Sandbox 和 Temporal。应用应只执行受信任的脚本。有关隔离边界，请参阅 [V8 对不可信代码的建议](https://v8.dev/docs/untrusted-code-mitigations)。
