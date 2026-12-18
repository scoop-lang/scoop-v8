#include "engine.hpp"
#include <mutex>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <pthread.h>
#endif

namespace s8 {

Platform *platform() {
  static const auto shared = [] {
    auto p = platform::NewDefaultPlatform();
    V8::InitializePlatform(p.get());
    V8::Initialize();
    return p;
  }();
  return shared.get();
}

static void promiseEvent(PromiseRejectMessage event) {
  auto promise = event.GetPromise();
  auto *iso = Isolate::GetCurrent();
  auto &r = *current(iso);
  if (event.GetEvent() == kPromiseRejectWithNoHandler)
    r.rejections.push_back(
        {Global<Promise>(iso, promise), Global<Value>(iso, event.GetValue())});
  else if (event.GetEvent() == kPromiseHandlerAddedAfterReject)
    observe(r, promise);
}

void observe(Runtime &r, Local<Promise> promise) {
  for (auto it = r.rejections.begin(); it != r.rejections.end(); ++it) {
    if (it->promise == promise) {
      r.rejections.erase(it);
      break;
    }
  }
}

static uintptr_t stackBottom() {
#if defined(_WIN32)
  ULONG_PTR low, high;
  GetCurrentThreadStackLimits(&low, &high);
  return low < high ? low : 0;
#elif defined(__APPLE__)
  auto thread = pthread_self();
  uintptr_t top = reinterpret_cast<uintptr_t>(pthread_get_stackaddr_np(thread));
  size_t size = pthread_get_stacksize_np(thread);
  return size < top ? top - size : 0;
#else
  pthread_attr_t attributes;
  if (pthread_getattr_np(pthread_self(), &attributes) != 0)
    return 0;
  void *base;
  size_t size;
  int result = pthread_attr_getstack(&attributes, &base, &size);
  pthread_attr_destroy(&attributes);
  return result == 0 ? reinterpret_cast<uintptr_t>(base) : 0;
#endif
}

extern "C" Runtime *s8_open() {
  // Leave room for native callbacks and for unwinding a JS stack overflow.
  uintptr_t bottom = stackBottom();
  uintptr_t limit = bottom + 128 * 1024;
  if (!bottom || reinterpret_cast<uintptr_t>(&bottom) < limit + 64 * 1024)
    return nullptr;
  platform();
  auto *r = new Runtime();
  r->allocator.reset(ArrayBuffer::Allocator::NewDefaultAllocator());
  Isolate::CreateParams params;
  params.array_buffer_allocator = r->allocator.get();
  params.constraints.set_stack_limit(reinterpret_cast<uint32_t *>(limit));
  auto *i = r->isolate = Isolate::New(params);
  i->SetData(0, r);
  i->SetMicrotasksPolicy(MicrotasksPolicy::kExplicit);
  i->SetPromiseRejectCallback(promiseEvent);
  installModules(i);
  r->resident = Isolate::TryGetCurrent() == nullptr;
  if (r->resident)
    i->Enter();
  Activation entered(i);
  // Snapshot deserialization initializes the thread stack guard again using
  // V8's default. Apply the actual thread limit after the first entry.
  i->SetStackLimit(limit);
  HandleScope handles(i);
  r->context.Reset(i, Context::New(i));
  if (r->resident)
    r->ctx()->Enter();
  return r;
}

// A ticket never contains a native address. Revocation and termination share
// the same lock so a late cancellation cannot touch an already disposed isolate.
static std::mutex interruptLock;
static int64_t nextKey = 0;
static std::unordered_map<int64_t, Isolate *> interrupts;

extern "C" int64_t s8_interrupt_key(Runtime *r) {
  std::lock_guard guard(interruptLock);
  if (!r->interruptKey) {
    r->interruptKey = ++nextKey;
    interrupts.emplace(r->interruptKey, r->isolate);
  }
  return r->interruptKey;
}

extern "C" bool s8_interrupt(int64_t key) {
  std::lock_guard guard(interruptLock);
  auto found = interrupts.find(key);
  if (found == interrupts.end())
    return false;
  found->second->TerminateExecution();
  return true;
}

extern "C" bool s8_close(Runtime *r) {
  if (r->depth || !r->waiters.empty() ||
      (r->resident && Isolate::TryGetCurrent() != r->isolate))
    return false;
  if (r->interruptKey) {
    std::lock_guard guard(interruptLock);
    interrupts.erase(r->interruptKey);
  }
  auto *i = r->isolate;
  {
    Activation entered(i);
    HandleScope handles(i);
    closeInspector(*r);
    r->sweep(true);
    r->rejections.clear();
    r->modules.clear();
    r->interned.Reset();
    if (r->resident)
      r->ctx()->Exit();
    r->context.Reset();
  }
  if (r->resident)
    i->Exit();
  platform::NotifyIsolateShutdown(platform(), i);
  i->Dispose();
  delete r;
  return true;
}

extern "C" int64_t s8_live(Runtime *r) {
  Activation entered(r->isolate);
  if (!r->depth)
    r->sweep();
  return r->live;
}

// The Scoop GC may invoke this on a different thread, even after close.
// Never enter V8, acquire an owner lock or dereference the runtime here.
extern "C" void s8_release(Handle *h) {
  auto &queue = h->mailbox->pending;
  auto head = queue.load(std::memory_order_acquire);
  do {
    if (head == Mailbox::closed()) {
      delete h;
      return;
    }
    h->pending = head;
  } while (!queue.compare_exchange_weak(head, h, std::memory_order_acq_rel));
}

void Runtime::sweep(bool closing) {
  if (!closing && mailbox->pending.load(std::memory_order_acquire) == nullptr)
    return;
  if (closing) {
    for (auto *h = head; h; h = h->next)
      h->root.Reset();
  }
  auto *h = mailbox->pending.exchange(closing ? Mailbox::closed() : nullptr,
                                      std::memory_order_acq_rel);
  while (h) {
    auto *next = h->pending;
    if (!closing) {
      if (h->previous)
        h->previous->next = h->next;
      else
        head = h->next;
      if (h->next)
        h->next->previous = h->previous;
    }
    delete h;
    --live;
    h = next;
  }
}

Wire Runtime::own(Tag kind, Local<Data> data) {
  auto *h =
      new Handle{mailbox, Global<Data>(isolate, data), nullptr, head, nullptr};
  if (head)
    head->previous = h;
  head = h;
  ++live;
  return {kind, 0, 0, h};
}

Wire Runtime::encode(Local<Value> v) {
  auto scalar = primitive(v);
  if (scalar.tag != Error)
    return scalar;
  if (v->IsString())
    return encodeString(isolate, v.As<String>(), buffer);
  if (v->IsBigInt())
    return own(Big, v);
  return own(v->IsFunction()  ? FunctionValue
             : v->IsArray()   ? ArrayValue
             : v->IsPromise() ? PromiseValue
             : v->IsSymbol()  ? SymbolValue
                              : ObjectValue,
             v);
}

Local<Value> Runtime::decode(Wire v) {
  switch (v.tag) {
  case UndefinedValue:
    return Undefined(isolate);
  case NullValue:
    return Null(isolate);
  case BooleanValue:
    return Boolean::New(isolate, v.bits);
  case NumberValue:
    return Number::New(isolate, std::bit_cast<double>(v.bits));
  case Signed:
    return BigInt::New(isolate, v.bits);
  case Unsigned:
    return BigInt::NewFromUnsigned(isolate, v.bits);
  case Text:
    return str(isolate, static_cast<char *>(v.pointer), v.length);
  default:
    return static_cast<Handle *>(v.pointer)->get(isolate);
  }
}

Failure Scope::describe(Local<Message> message) {
  Failure failure{"JavaScript operation failed", {}, {}};
  if (!message.IsEmpty()) {
    failure.message = utf8(isolate, message->Get());
    failure.file = utf8(isolate, message->GetScriptResourceName());
    failure.line = message->GetLineNumber(context).FromMaybe(0);
    failure.column = message->GetStartColumn(context).FromMaybe(-1) + 1;
  }
  return failure;
}

Wire Scope::error() {
  if (caught.HasTerminated()) {
    isolate->CancelTerminateExecution();
    caught.Reset();
    return rt.fail("JavaScript execution terminated");
  }
  auto failure = describe(caught.Message());
  Local<Value> stack;
  if (caught.StackTrace(context).ToLocal(&stack))
    failure.stack = utf8(isolate, stack);
  caught.Reset();
  checkpoint();
  rt.failure = std::move(failure);
  return {Error};
}

extern "C" Wire s8_error(Runtime *r, int32_t field) {
  switch (field) {
  case 0:
    return text(r->failure.message);
  case 1:
    return text(r->failure.file);
  case 2:
    return text(r->failure.stack);
  default:
    return {Signed, r->failure.line, r->failure.column};
  }
}

extern "C" Wire s8_script(Runtime *r, Wire source, Wire file, bool compile) {
  Scope scope(*r);
  ScriptOrigin origin(r->decode(file));
  Local<Script> script;
  if (!Script::Compile(scope.context, r->decode(source).As<String>(), &origin)
           .ToLocal(&script))
    return scope.error();
  if (compile)
    return r->own(ScriptValue, script);
  return scope.result(script->Run(scope.context));
}

extern "C" Wire s8_run(Runtime *r, Handle *script) {
  Scope scope(*r);
  return scope.result(script->get<Script>(r->isolate)->Run(scope.context));
}

extern "C" Wire s8_pump(Runtime *r, int32_t limit) {
  if (r->depth)
    return r->fail("cannot pump V8 recursively");
  Scope scope(*r);
  int n = 0;
  scope.checkpoint();
  while (n < limit && platform::PumpMessageLoop(platform(), r->isolate)) {
    ++n;
    scope.checkpoint();
  }
  return number(n);
}

extern "C" bool s8_background(Runtime *r) {
  Activation entered(r->isolate);
  return r->isolate->HasPendingBackgroundTasks();
}

extern "C" void s8_collect(Runtime *r) {
  Scope scope(*r);
  r->isolate->LowMemoryNotification();
}
} // namespace s8
