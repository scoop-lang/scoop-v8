#include "engine.hpp"

#include <array>
#include <cstring>

namespace s8 {
extern "C" Wire s8_global(Runtime *r) {
  Scope s(*r);
  return r->own(ObjectValue, s.context->Global());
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
  return s.result(obj->Get(s.context, r->decode(key)));
}

extern "C" Wire s8_set(Runtime *r, Handle *object, Wire key, Wire value) {
  Scope s(*r);
  auto obj = object ? object->get<Object>(s.isolate) : s.context->Global();
  auto ok = obj->Set(s.context, r->decode(key), r->decode(value));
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

extern "C" int64_t s8_copy_bytes(Runtime *r, Handle *h, void *output,
                                 int64_t size) {
  Scope s(*r);
  auto value = h->get(s.isolate);
  if (value->IsArrayBufferView()) {
    auto view = value.As<ArrayBufferView>();
    if (!output)
      return view->ByteLength();
    return view->CopyContents(output, size);
  }
  if (value->IsArrayBuffer()) {
    auto buffer = value.As<ArrayBuffer>();
    auto length = buffer->ByteLength();
    if (output && length && length <= static_cast<size_t>(size))
      std::memcpy(output, buffer->Data(), length);
    return length;
  }
  return -1;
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

extern "C" Wire s8_call(Runtime *r, Handle *fn, Wire receiver, Wire *args,
                        int32_t count) {
  Scope s(*r);
  std::array<Local<Value>, 8> stack;
  std::vector<Local<Value>> heap;
  if (count > static_cast<int32_t>(stack.size()))
    heap.resize(count);
  auto *argv = heap.empty() ? stack.data() : heap.data();
  for (int n = 0; n < count; ++n)
    argv[n] = r->decode(args[n]);
  return s.result(fn->get<Function>(s.isolate)->Call(
      s.context, r->decode(receiver), count, argv));
}

static void invoke(const FunctionCallbackInfo<Value> &info) {
  auto *binding = static_cast<Binding *>(
      info.Data().As<External>()->Value(kExternalPointerTypeTagDefault));
  Frame frame{current(info.GetIsolate()), info};
  int status = binding->callback(binding->context, &frame, info.Length());
  if (status == 0)
    raise(info.GetIsolate(), "Scoop callback failed");
}

extern "C" Wire s8_register(Runtime *r, Wire name, Callback callback,
                            void *context) {
  Scope s(*r);
  Binding &binding = r->bindings.emplace_back(Binding{callback, context});
  auto data =
      External::New(s.isolate, &binding, kExternalPointerTypeTagDefault);
  Local<Function> function;
  if (!Function::New(s.context, invoke, data, 0, ConstructorBehavior::kThrow)
           .ToLocal(&function))
    return s.error();
  auto key = r->decode(name).As<String>();
  function->SetName(key);
  auto ok = s.context->Global()->CreateDataProperty(s.context, key, function);
  if (ok.IsNothing())
    return s.error();
  if (!ok.FromJust())
    return r->fail("cannot define host function");
  return {UndefinedValue};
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

extern "C" Wire s8_resolver(Runtime *r) {
  Scope s(*r);
  Local<Promise::Resolver> resolver;
  if (!Promise::Resolver::New(s.context).ToLocal(&resolver))
    return s.error();
  return r->own(ResolverValue, resolver);
}
extern "C" Wire s8_promise(Runtime *r, Handle *h) {
  Scope s(*r);
  return r->own(PromiseValue,
                h->get<Promise::Resolver>(s.isolate)->GetPromise());
}
extern "C" Wire s8_settle(Runtime *r, Handle *h, Wire result, bool reject) {
  Scope s(*r);
  auto resolver = h->get<Promise::Resolver>(s.isolate);
  auto value = r->decode(result);
  auto status = reject ? resolver->Reject(s.context, value)
                       : resolver->Resolve(s.context, value);
  if (status.IsNothing())
    return s.error();
  s.checkpoint();
  return {UndefinedValue};
}
extern "C" int32_t s8_state(Runtime *r, Handle *h) {
  Scope s(*r);
  return h->get<Promise>(s.isolate)->State();
}
extern "C" Wire s8_result(Runtime *r, Handle *h) {
  Scope s(*r);
  auto p = h->get<Promise>(s.isolate);
  if (p->State() == Promise::kPending)
    return r->fail("Promise is pending");
  if (p->State() == Promise::kRejected) {
    p->MarkAsHandled();
    observe(*r, p);
    s.isolate->ThrowException(p->Result());
    return s.error();
  }
  return r->encode(p->Result());
}
extern "C" Wire s8_unhandled(Runtime *r) {
  Scope s(*r);
  if (r->rejections.empty())
    return {Error};
  auto value = r->rejections.front().reason.Get(s.isolate);
  r->rejections.pop_front();
  return r->encode(value);
}
} // namespace s8
