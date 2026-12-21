#pragma once

#include <libplatform/libplatform.h>
#include <v8.h>

#include <atomic>
#include <bit>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace s8 {
using namespace v8;

// Shared with src/native.scoop. Strings are borrowed until the next call.
enum Tag : int32_t {
  Error = -1,
  UndefinedValue,
  NullValue,
  BooleanValue,
  NumberValue,
  Signed,
  Unsigned,
  Text,
  ObjectValue,
  FunctionValue,
  ArrayValue,
  PromiseValue,
  Big,
  SymbolValue,
  ScriptValue,
  ResolverValue,
  Bytes
};
struct Wire {
  int32_t tag;
  int32_t length;
  int64_t bits;
  void *pointer;
};
static_assert(sizeof(Wire) == 24 && offsetof(Wire, pointer) == 16);

struct Failure {
  std::string message, file, stack;
  int line = 0, column = 0;
};
struct Entry {
  std::string source;
  Global<Module> module;
  Global<Promise> evaluation;
};
// 0 loads a canonical name, 1 resolves an entry, 2 resolves an import,
// 3 checks an attribute (canonical name, key, value).
using ModuleCallback = int32_t (*)(void *, std::string *, int32_t, Wire *);
struct ModuleLoader {
  ModuleCallback call = nullptr;
  void *context = nullptr;
  bool active = false;
};
struct Rejection {
  Global<Promise> promise;
  Global<Value> reason;
};

using Resume = int32_t (*)(void *);
struct Waiter {
  Resume resume;
  void *context;
};

struct Frame;
using Callback = int32_t (*)(void *, Frame *, int32_t, Wire *);
using NumberCallback = double (*)(double, double);
struct Binding {
  Callback callback;
  void *context;
  NumberCallback numeric;
};

struct Handle;
struct Mailbox {
  std::atomic<Handle *> pending{nullptr};
  static Handle *closed() { return reinterpret_cast<Handle *>(1); }
};
struct Inspector;
struct Runtime {
  std::unique_ptr<ArrayBuffer::Allocator> allocator;
  Isolate *isolate;
  Global<Context> context;
  std::shared_ptr<Mailbox> mailbox = std::make_shared<Mailbox>();
  Handle *head = nullptr;
  int64_t interruptKey = 0;
  int64_t live = 0;
  int depth = 0;
  bool resident = false;
  std::shared_ptr<BackingStore> reading;
  std::deque<Binding> bindings;
  int64_t nextWaiter = 0;
  std::unordered_map<int64_t, Waiter> waiters;
  ModuleLoader loader;
  std::unordered_map<std::string, Entry> modules;
  std::deque<Rejection> rejections;
  Inspector *inspector = nullptr;
  std::string buffer, lastKey;
  Global<String> interned;
  Local<Value> key(Wire value);
  Failure failure;

  Local<Context> ctx() { return context.Get(isolate); }
  void sweep(bool closing = false);
  Wire own(Tag kind, Local<Data> data);
  Wire encode(Local<Value> value);
  Local<Value> decode(Wire value);
  Wire fail(std::string message) {
    failure = {std::move(message), {}, {}};
    return {Error};
  }
};

struct Handle {
  std::shared_ptr<Mailbox> mailbox;
  Global<Data> root;
  Handle *previous, *next, *pending;
  template <typename T = Value> Local<T> get(Isolate *isolate) {
    return root.Get(isolate).As<T>();
  }
};

struct Frame {
  Runtime *runtime;
  const FunctionCallbackInfo<Value> &args;
};

inline Runtime *current(Isolate *isolate) {
  return static_cast<Runtime *>(isolate->GetData(0));
}
inline Local<String> str(Isolate *isolate, const char *text, int length = -1) {
  return String::NewFromUtf8(isolate, text, NewStringType::kNormal, length)
      .ToLocalChecked();
}
inline std::string utf8(Isolate *isolate, Local<Value> value) {
  if (value.IsEmpty() || !value->IsString())
    return {};
  String::Utf8Value bytes(isolate, value);
  return *bytes ? std::string(*bytes, bytes.length()) : std::string();
}
inline Wire text(std::string &s) {
  return {Text, static_cast<int32_t>(s.size()), 0, s.data()};
}
inline Wire number(double x) {
  return {NumberValue, 0, std::bit_cast<int64_t>(x)};
}
// Only encode values that do not need an owned handle or backing storage.
inline Wire primitive(Local<Value> v) {
  if (v->IsNumber())
    return number(v.As<Number>()->Value());
  if (v->IsUndefined())
    return {UndefinedValue};
  if (v->IsNull())
    return {NullValue};
  if (v->IsBoolean())
    return {BooleanValue, 0, v->IsTrue()};
  if (v->IsBigInt()) {
    bool exact;
    int64_t n = v.As<BigInt>()->Int64Value(&exact);
    if (exact)
      return {Signed, 0, n};
    uint64_t u = v.As<BigInt>()->Uint64Value(&exact);
    if (exact)
      return {Unsigned, 0, std::bit_cast<int64_t>(u)};
  }
  return {Error};
}
inline Wire encodeString(Isolate *isolate, Local<String> string,
                         std::string &buffer) {
  buffer.resize(string->Utf8LengthV2(isolate));
  string->WriteUtf8V2(isolate, buffer.data(), buffer.size(),
                      String::WriteFlags::kReplaceInvalidUtf8);
  return text(buffer);
}
inline Local<Value> raise(Isolate *isolate, const char *message) {
  isolate->ThrowException(Exception::Error(str(isolate, message)));
  return {};
}

// A runtime opened on an unoccupied owner thread keeps its isolate and
// context entered until close. Nested and additional isolates are scoped;
// local handle storage and exception state are always per operation.
struct Activation {
  Isolate *switched;
  explicit Activation(Isolate *i)
      : switched(Isolate::TryGetCurrent() == i ? nullptr : i) {
    if (switched)
      switched->Enter();
  }
  ~Activation() {
    if (switched)
      switched->Exit();
  }
};

struct Scope {
  Runtime &rt;
  Isolate *isolate;
  Activation entered;
  HandleScope handles;
  Local<Context> context;
  std::optional<Context::Scope> active;
  TryCatch caught;

  explicit Scope(Runtime &r)
      : rt(r), isolate(r.isolate), entered(isolate), handles(isolate),
        context(r.ctx()), caught(isolate) {
    if (!r.resident)
      active.emplace(context);
    ++rt.depth;
  }
  ~Scope() {
    if (!--rt.depth)
      rt.sweep();
  }
  void checkpoint() {
    if (rt.depth == 1)
      isolate->PerformMicrotaskCheckpoint();
  }
  bool install(const char *name, FunctionCallback handler) {
    Local<Function> fn;
    return Function::New(context, handler).ToLocal(&fn) &&
           context->Global()->CreateDataProperty(context, str(isolate, name), fn)
               .FromMaybe(false);
  }
  Failure describe(Local<Message> message);
  Wire error();
  Wire result(MaybeLocal<Value> maybe) {
    Local<Value> value;
    if (!maybe.ToLocal(&value))
      return error();
    checkpoint();
    return rt.encode(value);
  }
};

Platform *platform();
void installModules(Isolate *);
void closeInspector(Runtime &);
void observe(Runtime &, Local<Promise>);
} // namespace s8
