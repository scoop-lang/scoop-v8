// Linked only into the diagnostic executable. Install from an active host
// callback so production code never needs to export an isolate accessor.
#include "../../native/engine.hpp"

namespace s8 {
extern "C" Wire s8_register(Runtime *, Wire, Callback, void *);

// Called only in the slow control process, before creating its first isolate.
extern "C" void probe_disable_fast_api() {
  V8::SetFlagsFromString("--no-turbo-fast-api-calls");
}

static void raw(const FunctionCallbackInfo<Value> &info) {
  if (info.Length() != 2 || !info[0]->IsNumber() || !info[1]->IsNumber()) {
    raise(info.GetIsolate(), "expected two numbers");
    return;
  }
  info.GetReturnValue().Set(info[0].As<Number>()->Value() +
                            info[1].As<Number>()->Value());
}

static int32_t add(void *, Frame *, int32_t count, Wire *slots) {
  if (count != 2 || slots[1].tag != NumberValue || slots[2].tag != NumberValue)
    return 0;
  slots[0] = number(std::bit_cast<double>(slots[1].bits) +
                    std::bit_cast<double>(slots[2].bits));
  return 1;
}

extern "C" bool probe_install(int32_t mode, Callback callback, void *context) {
  auto *isolate = Isolate::GetCurrent();
  auto *r = current(isolate);
  if (mode == 0) {
    auto ctx = r->ctx();
    auto fn = Function::New(ctx, raw, {}, 0, ConstructorBehavior::kThrow)
                  .ToLocalChecked();
    return ctx->Global()
        ->CreateDataProperty(ctx, str(isolate, "host"), fn)
        .FromMaybe(false);
  }
  std::string name("host");
  return s8_register(r, text(name), mode == 1 ? add : callback, context).tag ==
         UndefinedValue;
}

// Force every iteration through the same indirect call, even for C++.
[[gnu::noinline]] static int32_t loop(int32_t n, bool fraction,
                                      Callback callback, void *context) {
  Wire slots[3];
  double sum = 0;
  for (int32_t i = 0; i < n; ++i) {
    slots[1] = number((i & 255) + (fraction ? 0.25 : 0.0));
    slots[2] = number(fraction ? 0.5 : 1.0);
    if (callback(context, nullptr, 2, slots) != 1 ||
        slots[0].tag != NumberValue)
      return -1;
    sum += std::bit_cast<double>(slots[0].bits);
  }
  return static_cast<int32_t>(sum);
}

extern "C" int32_t probe_loop(int32_t n, bool use_native, bool fraction,
                              Callback callback, void *context) {
  return loop(n, fraction, use_native ? add : callback, context);
}
} // namespace s8
