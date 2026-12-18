#include "engine.hpp"
#include <cstdlib>
#include <cstring>

namespace s8 {

// Copy the completed serialization out of V8's temporary allocation. No handle
// or allocator-owned pointer is ever passed to another isolate.
static void serialize(const FunctionCallbackInfo<Value> &args) {
  auto *iso = args.GetIsolate();
  auto ctx = iso->GetCurrentContext();
  ValueSerializer writer(iso);
  writer.WriteHeader();
  if (!writer.WriteValue(ctx, args[0]).FromMaybe(false))
    return;
  auto [raw, size] = writer.Release();
  auto bytes = ArrayBuffer::New(iso, size);
  std::memcpy(bytes->Data(), raw, size);
  std::free(raw);
  args.GetReturnValue().Set(Uint8Array::New(bytes, 0, size));
}

static void deserialize(const FunctionCallbackInfo<Value> &args) {
  auto *iso = args.GetIsolate();
  if (!args[0]->IsUint8Array()) {
    raise(iso, "Expected Uint8Array");
    return;
  }
  auto bytes = args[0].As<Uint8Array>();
  const size_t size = bytes->ByteLength();
  std::vector<uint8_t> data(size);
  if (!size || bytes->CopyContents(data.data(), size) != size) {
    raise(iso, "Invalid serialized value");
    return;
  }
  ValueDeserializer reader(iso, data.data(), size);
  auto ctx = iso->GetCurrentContext();
  Local<Value> result;
  if (reader.ReadHeader(ctx).FromMaybe(false) && reader.ReadValue(ctx).ToLocal(&result))
    args.GetReturnValue().Set(result);
}

// V8 propagates this slot across Promise continuations, including await.
static void continuation(const FunctionCallbackInfo<Value> &args) {
  auto *iso = args.GetIsolate();
  auto old = iso->GetContinuationPreservedEmbedderDataV2();
  if (!old.IsEmpty() && old->IsValue())
    args.GetReturnValue().Set(old.As<Value>());
  if (args.Length())
    iso->SetContinuationPreservedEmbedderDataV2(args[0]);
}

extern "C" bool s8_codec(Runtime *r) {
  Scope scope(*r);
  auto ctx = scope.context;
  auto set = [&](const char *name, FunctionCallback handler) {
    Local<Function> fn;
    return Function::New(ctx, handler).ToLocal(&fn) &&
           ctx->Global()->CreateDataProperty(ctx, str(scope.isolate, name), fn)
               .FromMaybe(false);
  };
  return set("__scoopContinuation", continuation) &&
         set("__scoopSerialize", serialize) && set("__scoopDeserialize", deserialize);
}
} // namespace s8
