# scoop-v8

在 Scoop 应用中运行 JavaScript。应用可以执行脚本和 ES 模块、向 JavaScript 注册 Scoop 函数，也可以在协程中等待 Promise。V8 静态链接到宿主程序，部署时无需 Node.js 或单独的启动快照。

| Cone | 用途 |
| --- | --- |
| `scoop.v8` | 脚本、模块、对象、二进制数据、宿主回调、Promise 和 Inspector |
| `scoop.v8.asyncio` | 在 `scoop.asyncio` 事件循环中等待 Promise，向 JavaScript 暴露挂起函数 |

支持 macOS ARM64、Linux x86-64 / ARM64（glibc）和 Windows x64（MSVC UCRT）。使用 V8 14.6.202.34，配套 Scoop 0.2.0-alpha.1。各平台的工具和构建命令见[构建指南](docs/build.md)。

> **只执行受信任的脚本。** JavaScript 在应用进程内运行，V8 Sandbox 已关闭。脚本可以调用宿主暴露的能力，长时间运行的脚本也会占用当前线程。

## 从 Registry 安装依赖

使用 `scoop pm search v8 --refresh` 查看两个包，用 `scoop pm info scoop:scoop.v8` 查看版本、作者和目标平台。在 `Cone.toml` 中按需声明直接使用的库。

```toml
[dependencies]
"scoop:scoop.v8" = "0.2.0"
"scoop:scoop.v8.asyncio" = "0.2.0"
```

## 运行示例

在仓库根目录[构建 V8 和桥接库](docs/build.md)后运行[示例程序](https://github.com/scoop-lang/scoop-v8/blob/main/examples/hello/src/main.scoop)。

```sh
scoop run examples/hello --release
```

Windows 使用 `sco run examples/hello --release`。示例在一个栈大小为 8 MiB 的工作线程上创建运行环境，加载 ES 模块并调用 Scoop 函数，输出 `42`。

## 在应用中使用

以下示例使用本地源码。将应用目录与已构建的 `scoop-v8` 目录放在同一级，在应用的 `Cone.toml` 中声明依赖。

```toml
[dependencies]
"scoop:scoop.core" = "0.1.0"
"scoop:scoop.platform" = "0.2.0"
"scoop:scoop.v8" = { path = "../scoop-v8" }
```

将下列代码保存到应用的 `src/main.scoop`。第一次调用从 JavaScript 进入 Scoop，第二次由 Scoop 调用 JavaScript。程序输出两行 `42`。

```scoop
package example

import scoop.v8.*

fun main() {
    JsRuntime().use { js ->
        js.registerBinaryFunction("add") { a, b ->
            JsValue.number(a.asInt() + b.asInt())
        }
        println(js.eval("add(20, 22)", "main.js").asInt())

        js.eval("function mul(x, y) { return x * y }")
        println(js.call("mul", 6, 7).asInt())
    }
}
```

在应用目录执行 `scoop run . --release`，Windows 上使用 `sco run . --release`。

`JsRuntime` 保存脚本定义的全局变量、函数和模块。所有操作都在创建它的线程上执行。`use` 在正常返回和抛出异常时都会关闭运行环境。

## 在 JavaScript 内转换 UTF-8

调用 `js.installUtf8Codec()` 后，当前上下文可以使用以下两个函数。转换直接读写 V8 的字符串和字节缓冲区，每次调用无需创建持久的 Scoop 句柄。

- `__scoopEncodeUtf8(text)` 接受字符串，返回新的 `Uint8Array`。未配对的代理码元会替换为 U+FFFD。
- `__scoopDecodeUtf8(bytes)` 仅读取 `Uint8Array` 视图覆盖的字节。它保留 BOM，把无效序列替换为 U+FFFD。共享缓冲区会先复制，输入长度上限为 V8 的最大字符串长度（按字节检查）。

这两个函数按完整输入转换。流式分段、严格校验和 BOM 策略由宿主的 Web API 层处理。

## 选择回调接口

| 接口 | 适用场景 | JavaScript 调用约定 |
| --- | --- | --- |
| `registerFunction` | 参数个数可变，需要访问参数数组 | 任意个参数 |
| `registerBinaryFunction` | 正好两个参数，可以捕获状态或抛出异常 | 两个任意类型的值 |
| `registerStaticNumberFunction` | 无捕获、无分配的顶层 `@NoGC` 数值函数 | 两个 Number，返回 Number |
| `registerAsyncFunction` | 在事件循环中执行挂起操作 | 任意个参数，返回 Promise |

静态数值接口需要 `@Unsafe`。使用前请阅读[函数指针的生命周期与调用限制](docs/design.md#静态数值函数)。`registerAsyncFunction` 由 `scoop.v8.asyncio` 提供。

## 等待 Promise

在同一个 `[dependencies]` 表中添加以下依赖。

```toml
"scoop:scoop.asyncio" = "0.2.0"
"scoop:scoop.v8.asyncio" = { path = "../scoop-v8/asyncio" }
```

下面的模块通过顶层 `await` 等待 Scoop 挂起函数。`evalAsync` 等待动态导入完成并返回导出的值，程序输出 `42`。

```scoop
package example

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

默认情况下，`import` 和 `import()` 只查找已登记的模块。宿主可以用 [`setModuleLoader`](docs/design.md#es-模块) 按需提供源码，或用 `setModuleLoaderWithAttributes` 同时校验导入属性。没有顶层 `await` 的模块图也可以用 `importModuleSync` 同步求值。核心库不会自行访问文件或网络。

## 文档

- [构建与发布](docs/build.md)介绍本机编译、原生归档、测试和 Registry 发布流程。
- [运行环境与 API](docs/design.md)说明值转换、资源释放、异常、线程、异步操作和调试。
- [性能基准](docs/benchmarks.md)比较启动、脚本执行、函数调用和二进制传输的开销。
- [回调性能](docs/callback-performance.md)比较不同宿主回调接口的耗时和分配量。
