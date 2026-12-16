#include "engine.hpp"

#include <array>
#include <cstring>
#include <v8-fast-api-calls.h>

namespace s8 {
// Cache one short, internalized property key. No pointers to borrowed Scoop
// strings survive the call, and arbitrary key streams cannot grow the cache.
Local<Value> Runtime::key(Wire value) {
  if (value.tag != Text || value.length > 128)
    return decode(value);
  std::string_view key(static_cast<char *>(value.pointer), value.length);
  if (interned.IsEmpty() || key != lastKey) {
    auto str = String::NewFromUtf8(isolate, key.data(),
                                   NewStringType::kInternalized, value.length)
                   .ToLocalChecked();
    lastKey = key;
    interned.Reset(isolate, str);
    return str;
  }
  return interned.Get(isolate);
}

extern "C" Wire s8_object(Runtime *r, int32_t length) {
  Scope s(*r);
  if (length < 0)
    return r->own(ObjectValue, Object::New(r->isolate));
  return r->own(ArrayValue, Array::New(r->isolate, length));
}

extern "C" Wire s8_get(Runtime *r, Handle *object, Wire key) {
  Scope s(*r);
  auto obj = object ? object->get<Object>(s.isolate) : s.context->Global();
  return s.result(obj->Get(s.context, r->key(key)));
}

extern "C" Wire s8_set(Runtime *r, Handle *object, Wire key, Wire value) {
  Scope s(*r);
  auto obj = object ? object->get<Object>(s.isolate) : s.context->Global();
  auto ok = obj->Set(s.context, r->key(key), r->decode(value));
  if (ok.IsNothing())
    return s.error();
  s.checkpoint();
  if (!ok.FromJust())
    return r->fail("property assignment failed");
  return {UndefinedValue};
}

extern "C" Wire s8_stringify(Runtime *r, Wire value, bool json) {
  Scope s(*r);
  Local<String> result;
  if (json) {
    if (!JSON::Stringify(s.context, r->decode(value)).ToLocal(&result))
      return s.error();
  } else if (!r->decode(value)->ToString(s.context).ToLocal(&result))
    return s.error();
  return s.result(result);
}

extern "C" Wire s8_parse(Runtime *r, Wire source) {
  Scope s(*r);
  return s.result(JSON::Parse(s.context, r->decode(source).As<String>()));
}

extern "C" Wire s8_bytes(Runtime *r, const void *input, int64_t size) {
  Scope s(*r);
  auto store = ArrayBuffer::NewBackingStore(
      s.isolate, size, BackingStoreInitializationMode::kUninitialized);
  if (size)
    std::memcpy(store->Data(), input, size);
  auto buffer = ArrayBuffer::New(s.isolate, std::move(store));
  return r->own(ObjectValue, Uint8Array::New(buffer, 0, size));
}

// Hold the off-heap backing store while Scoop copies into a freshly
// allocated immutable array. No transient zero-filled element loop.
extern "C" Wire s8_read_bytes(Runtime *r, Handle *h) {
  Scope s(*r);
  auto value = h->get(s.isolate);
  size_t start = 0, size;
  Local<ArrayBuffer> buffer;
  if (value->IsArrayBufferView()) {
    auto view = value.As<ArrayBufferView>();
    size = view->ByteLength();
    start = view->ByteOffset();
    buffer = view->Buffer();
  } else if (value->IsArrayBuffer()) {
    buffer = value.As<ArrayBuffer>();
    size = buffer->ByteLength();
  } else
    return {Error};
  if (!size)
    return {Bytes};
  r->reading = buffer->GetBackingStore();
  return {Bytes, 0, static_cast<int64_t>(size),
          static_cast<char *>(r->reading->Data()) + start};
}
extern "C" void s8_end_read(Runtime *r) { r->reading.reset(); }

// Both endpoints are live for this call only. Validate the complete range
// before copying, so a failed write never leaves a partially modified view.
extern "C" bool s8_transfer(Runtime *r, Handle *h, void *bytes, int64_t size,
                            bool write) {
  Wire view = s8_read_bytes(r, h);
  auto store = std::move(r->reading);
  if (view.tag == Error || view.bits != size)
    return false;
  if (!size)
    return true;
  if (write) {
    if (store->IsImmutable())
      return false;
    std::memcpy(view.pointer, bytes, size);
  } else
    std::memcpy(bytes, view.pointer, size);
  return true;
}

// Strings in a variable length argument list need storage independent of
// individual Scoop borrows. Single values use the borrow directly.
extern "C" Wire s8_clone_text(Wire v) {
  auto *p = new char[v.length];
  if (v.length)
    std::memcpy(p, v.pointer, v.length);
  v.pointer = p;
  return v;
}
extern "C" void s8_free_text(Wire v) {
  delete[] static_cast<char *>(v.pointer);
}

extern "C" Wire s8_call(Runtime *r, Wire target, Wire receiver, Wire *args,
                        int32_t count) {
  Scope s(*r);
  auto self = r->decode(receiver);
  Local<Function> fn;
  if (target.tag == Text) {
    auto obj = self->IsUndefined() ? s.context->Global() : self.As<Object>();
    Local<Value> value;
    if (!obj->Get(s.context, r->key(target)).ToLocal(&value))
      return s.error();
    if (!value->IsFunction()) {
      raise(s.isolate, "property is not a function");
      return s.error();
    }
    fn = value.As<Function>();
  } else {
    fn = r->decode(target).As<Function>();
  }
  std::array<Local<Value>, 8> stack;
  std::vector<Local<Value>> heap;
  if (count > static_cast<int32_t>(stack.size()))
    heap.resize(count);
  auto *argv = heap.empty() ? stack.data() : heap.data();
  for (int n = 0; n < count; ++n)
    argv[n] = r->decode(args[n]);
  return s.result(fn->Call(s.context, self, count, argv));
}

static void dispatch(Binding *binding, Frame &frame, Wire *slots) {
  auto &info = frame.args;
  int status =
      binding->callback(binding->context, &frame, info.Length(), slots);
  if (status == 1) {
    if (slots[0].tag == NumberValue)
      info.GetReturnValue().Set(std::bit_cast<double>(slots[0].bits));
    else
      info.GetReturnValue().Set(frame.runtime->decode(slots[0]));
  } else if (status == 0) {
    raise(info.GetIsolate(), "Scoop callback failed");
  }
}

[[gnu::noinline]] static void invokeGeneral(Binding *binding, Frame &frame) {
  auto &info = frame.args;
  // Slot zero holds the result. Keep string bytes distinct across arguments
  // and reentry. A reference is only rooted when Scoop actually reads it.
  Wire slots[9];
  std::optional<std::array<std::string, 8>> strings;
  for (int n = 0; n < info.Length() && n < 8; ++n) {
    auto arg = info[n];
    auto &slot = slots[n + 1];
    slot = primitive(arg);
    if (slot.tag == Error && arg->IsString()) {
      if (!strings)
        strings.emplace();
      slot = encodeString(info.GetIsolate(), arg.As<String>(), (*strings)[n]);
    }
  }
  dispatch(binding, frame, slots);
}

static Binding *getBinding(Local<Value> data) {
  return static_cast<Binding *>(
      data.As<External>()->Value(kExternalPointerTypeTagDefault));
}

static bool numberPair(const FunctionCallbackInfo<Value> &info) {
  return info.Length() == 2 && info[0]->IsNumber() && info[1]->IsNumber();
}

static void invoke(const FunctionCallbackInfo<Value> &info) {
  auto *binding = getBinding(info.Data());
  Frame frame{current(info.GetIsolate()), info};
  // Keep the common binary numeric case free of loops and text buffers.
  if (numberPair(info)) {
    Wire slots[3];
    slots[1] = number(info[0].As<Number>()->Value());
    slots[2] = number(info[1].As<Number>()->Value());
    dispatch(binding, frame, slots);
  } else {
    invokeGeneral(binding, frame);
  }
}

// Only a static NoGC target is eligible. V8 checks the arity and the two
// Number inputs before a fast call. The normal entry handles all other calls.
static double fastNumber(Local<Object>, double a, double b,
                         FastApiCallbackOptions &options) {
  return getBinding(options.data)->numeric(a, b);
}

static void invokeNumber(const FunctionCallbackInfo<Value> &info) {
  if (!numberPair(info)) {
    raise(info.GetIsolate(), "expected two numbers");
    return;
  }
  auto fn = getBinding(info.Data())->numeric;
  info.GetReturnValue().Set(
      fn(info[0].As<Number>()->Value(), info[1].As<Number>()->Value()));
}

static MaybeLocal<Function> createHostFunction(Scope &s, Binding &binding) {
  auto data =
      External::New(s.isolate, &binding, kExternalPointerTypeTagDefault);
  if (!binding.numeric)
    return Function::New(s.context, invoke, data, 0,
                         ConstructorBehavior::kThrow);
  static const auto fast = CFunction::Make(fastNumber);
  return FunctionTemplate::New(s.isolate, invokeNumber, data, {}, 2,
                               ConstructorBehavior::kThrow,
                               SideEffectType::kHasSideEffect, &fast)
      ->GetFunction(s.context);
}

static Wire registerHost(Runtime *r, Wire name, Binding target) {
  Scope s(*r);
  auto &binding = r->bindings.emplace_back(target);
  Local<Function> function;
  if (!createHostFunction(s, binding).ToLocal(&function)) {
    r->bindings.pop_back();
    return s.error();
  }
  auto key = r->decode(name).As<String>();
  function->SetName(key);
  auto ok = s.context->Global()->CreateDataProperty(s.context, key, function);
  if (!ok.FromMaybe(false)) {
    r->bindings.pop_back();
    if (ok.IsNothing())
      return s.error();
    return r->fail("cannot define host function");
  }
  return {UndefinedValue};
}

extern "C" Wire s8_register(Runtime *r, Wire name, Callback callback,
                            void *context) {
  return registerHost(r, name, {callback, context, nullptr});
}

extern "C" Wire s8_register_number(Runtime *r, Wire name, NumberCallback fn) {
  return registerHost(r, name, {nullptr, nullptr, fn});
}

extern "C" Wire s8_arg(Frame *f, int32_t index) {
  return f->runtime->encode(f->args[index]);
}
extern "C" void s8_return(Frame *f, Wire result, bool failed) {
  auto value = f->runtime->decode(result);
  if (failed)
    f->args.GetIsolate()->ThrowException(Exception::Error(value.As<String>()));
  else
    f->args.GetReturnValue().Set(value);
}

} // namespace s8
