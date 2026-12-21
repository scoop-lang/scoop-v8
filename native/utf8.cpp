#include "engine.hpp"

namespace s8 {

// Keep both ends in V8. No persistent handles or borrowed Scoop memory are
// needed, even when the caller retains the resulting string or typed array.
static void encodeUtf8(const FunctionCallbackInfo<Value> &args) {
  auto *iso = args.GetIsolate();
  if (!args[0]->IsString()) {
    raise(iso, "Expected a string");
    return;
  }
  auto input = args[0].As<String>();
  size_t size = input->Utf8LengthV2(iso);
  auto store = ArrayBuffer::NewBackingStore(
      iso, size, BackingStoreInitializationMode::kUninitialized);
  if (size) {
    size_t written = input->WriteUtf8V2(iso, static_cast<char *>(store->Data()),
                                        size, String::WriteFlags::kReplaceInvalidUtf8);
    if (written != size) {
      raise(iso, "Incomplete UTF-8 write");
      return;
    }
  }
  auto buffer = ArrayBuffer::New(iso, std::move(store));
  args.GetReturnValue().Set(Uint8Array::New(buffer, 0, size));
}

static void decodeUtf8(const FunctionCallbackInfo<Value> &args) {
  auto *iso = args.GetIsolate();
  if (!args[0]->IsUint8Array()) {
    raise(iso, "Expected Uint8Array");
    return;
  }
  auto view = args[0].As<Uint8Array>();
  const size_t size = view->ByteLength();
  if (!size) {
    args.GetReturnValue().Set(String::Empty(iso));
    return;
  }
  if (size > static_cast<size_t>(String::kMaxLength)) {
    raise(iso, "UTF-8 input too long");
    return;
  }
  // V8 can scan the input more than once. Keep it alive for the entire
  // conversion and snapshot shared bytes before handing them to the decoder.
  auto store = view->Buffer()->GetBackingStore();
  const size_t offset = view->ByteOffset();
  if (offset > store->ByteLength() || size > store->ByteLength() - offset) {
    raise(iso, "Invalid UTF-8 view");
    return;
  }
  const char *data = static_cast<const char *>(store->Data()) + offset;
  std::vector<char> snapshot;
  if (store->IsShared()) {
    snapshot.resize(size);
    if (view->CopyContents(snapshot.data(), size) != size) {
      raise(iso, "Incomplete UTF-8 read");
      return;
    }
    data = snapshot.data();
  }
  Local<String> result;
  if (String::NewFromUtf8(iso, data, NewStringType::kNormal,
                          static_cast<int>(size)).ToLocal(&result))
    args.GetReturnValue().Set(result);
}

extern "C" bool s8_utf8_codec(Runtime *r) {
  Scope scope(*r);
  return scope.install("__scoopEncodeUtf8", encodeUtf8) &&
         scope.install("__scoopDecodeUtf8", decodeUtf8);
}
} // namespace s8
