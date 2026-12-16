# scoop-v8

在 macOS ARM64 上用 Scoop 托管独立的 V8。同步库 `scoop.v8` 只依赖 core 和 platform，协程扩展 `scoop.v8.asyncio` 可单独使用。宿主程序静态链接 V8，运行时不依赖 Node.js。

[集成方案](docs/design.md) · [性能与复现](docs/benchmarks.md) · [回调性能分析](docs/callback-performance.md) · [可运行示例](examples/hello/src/main.scoop)

## 本机构建

需要原生 Apple Silicon 环境、完整 Xcode、Python 3、GN、Ninja 和 Scoop。本轮验证使用 Scoop 0.1.0-alpha.5。确保 `xcrun` 指向 Xcode，且 `gn`、`ninja`、`scoop` 在 PATH。下载使用当前 shell 的 `https_proxy`。在仓库根目录执行以下命令。

```sh
python3 scripts/build_v8.py -j 10
./scripts/build_bridge.sh
scoop build examples/hello --release -o .build/hello
.build/hello
scoop test . --release
scoop test asyncio --release
```

示例在 8 MiB 栈的工作线程上运行模块，通过宿主回调得到 `42`。V8 固定为 14.6.202.34，源码和构建缓存位于 `.build/`。GN 配置见 [release.gn](scripts/release.gn)。两份普通归档由脚本放在 `native/aarch64-apple-darwin/`，修改 C++ 后只需重跑第二步。生成的二进制不入 Git。分发引擎或二进制包前，请一并处理 V8、ICU 等第三方许可，查看 `.build/v8/LICENSE*` 与 `.build/v8/third_party/`。

在同级应用的 Cone.toml 中添加本地依赖。使用协程扩展时还需依赖 `scoop:scoop.asyncio` 0.1.2 和 `scoop:scoop.v8.asyncio`，路径为 `../scoop-v8/asyncio`。

```toml
[dependencies]
"scoop:scoop.core" = "0.1.0"
"scoop:scoop.platform" = "0.1.1"
"scoop:scoop.v8" = { path = "../scoop-v8" }
```

## 执行脚本与双向调用

```scoop
import scoop.v8.*

fun main() {
    JsRuntime().use { js ->
        js.registerFunction("add") { args ->
            JsValue.number(args[0].asInt() + args[1].asInt())
        }
        println(js.eval("add(20, 22)", "main.js").asInt())
        js.eval("function mul(x, y) { return x * y }")
        println(js.call("mul", 6, 7).asInt())
    }
}
```

* 一个 runtime 对应一个 Isolate 和一个 Context。在创建它的线程上调用和关闭。多个线程可分别创建实例。请用 `use` 或 `finally` 关闭 runtime，尤其是注册了宿主闭包的实例。闭包保活到 runtime 关闭，适合在初始化时注册。若函数只接受两个参数，`js.registerBinaryFunction("add") { a, b -> JsValue.number(a.asInt() + b.asInt()) }` 可省掉参数数组。
* 同一脚本多次执行用 `js.compile(source).use { script -> script.run() }`。固定函数可用 `js.get("mul").asFunction()` 复用。通过 `obj.callMethod` 或 `fn.apply` 指定接收者。JS 异常会抛出含文件、行列与栈的 `JsException`。回调抛出的异常可由 JS 捕获。
* `JsValue` 提供显式的类型分支。精确整数读取用 `asInt()`，BigInt 用 `asLong()` 或 `asULong()`，更大的 BigInt 用 `js.toJsString` 取十进制文本。对象、数组、函数、Promise 是同一引用的不同视图，关闭引用会使所有别名失效。运行期间可主动释放临时句柄，或在 Scoop GC 后由下一个调用回收。runtime 关闭会清空所有 JS 根。
* `js.newObject()`、`js.newArray()` 支持下标读写。对象支持 Symbol 键的 `getProperty` / `setProperty`。通过 `js.bytes(array)` 创建 Uint8Array，`view.copyBytes()` 复制视图范围。反复收发固定大小的数据可用 `view.writeBytes(input)` 和 `view.copyBytesTo(output)`，输入为 `Array<Byte>`，输出为 `MutableArray<Byte>`，长度须与视图的字节数相同。结构化文本可用 `parseJson` 和 `stringify`。

### 高频数值回调

对两个 JS Number 做纯数值计算时，可显式注册顶层 `@NoGC` 函数。JS 传入的参数必须恰好为两个 Number，错误会抛出 JS 异常。普通调用和 JIT 优化后的调用都遵守这一约定。

```scoop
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

`@Unsafe` 要求函数地址直到 runtime 关闭都有效。只传入上述静态函数地址，函数不能分配、抛错、调用 JS 或捕获对象。需要闭包、可变参数、异常处理或重入时使用 `registerBinaryFunction` 或 `registerFunction`。选型和复测命令见[回调性能分析](docs/callback-performance.md)。

## 模块、事件循环与调试

```scoop
import scoop.asyncio.*
import scoop.v8.*
import scoop.v8.asyncio.*

fun main() {
    JsRuntime().use { js ->
        eventLoop().run {
            js.registerAsyncFunction("lookup", this) { args ->
                yieldCoroutine()
                JsValue.number(args[0].asInt() + 1)
            }
            js.defineModule("service.js", "export const answer = await lookup(41)")
            println(js.evalAsync("import('./service.js').then(m => m.answer)").asInt())
        }
    }
}
```

* 先用 `defineModule` 登记源文本，再通过返回的 `JsModule.evaluate()`、`js.importModule` 或 JS 的 `import()` 得到命名空间 Promise。根路径为 `/`，相对导入从调用文件解析，裸名称从根解析。仅支持已登记的 JS 源模块，不隐式访问文件系统或网络。
* `js.deferred()` 提供 `promise`、`resolve`、`reject`。同步代码可读取 `state` 和 `result()`。调用结束时运行微任务。自建循环可调用 `js.pump()` 非阻塞地推进前台任务，并用 `js.takeUnhandledRejection()` 消费拒绝。异步代码在创建线程绑定的 `eventLoop().run` 中使用 `await()` 或 `evalAsync`。让整个作用域在 runtime 关闭前结束。活跃调用或等待者存在时关闭会抛出异常。取消等待会注销 Scoop 回调，底层 JS 工作可以继续。自带驱动的单线程宿主可用 `waitForSettlement()` 等待完成，自行在同一线程推进 `pump()`。
* `js.inspector.use` 提供 `dispatch(json)` 与 `receive()`，支持进程内 DevTools Protocol 请求和通知。使用方式见 [功能测试](tests/features.scoop)。暂停事件自动恢复，不提供网络服务或交互式断点循环。
* 这是受信任脚本宿主。没有 Node 的 `require`、内置网络和定时器，长时间运行的 JS 会占用当前线程。不要在应用进程内执行不可信脚本。
