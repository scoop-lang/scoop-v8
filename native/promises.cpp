#include "engine.hpp"

namespace s8 {
// Store only the id on the JS heap. Cancellation unregisters the callback
// immediately, even if the Promise never settles or is retained by JS.
static void wake(const FunctionCallbackInfo<Value> &args) {
  auto &waiters = current(args.GetIsolate())->waiters;
  auto it = waiters.find(args.Data().As<BigInt>()->Int64Value());
  if (it != waiters.end()) {
    auto waiter = it->second;
    waiter.resume(waiter.context);
  }
}

extern "C" int64_t s8_watch(Runtime *r, Handle *h, Resume resume,
                            void *context) {
  Scope s(*r);
  int64_t id = ++r->nextWaiter;
  Local<Function> reaction;
  if (!Function::New(s.context, wake, BigInt::New(s.isolate, id))
           .ToLocal(&reaction) ||
      h->get<Promise>(s.isolate)
          ->Then(s.context, reaction, reaction)
          .IsEmpty()) {
    s.error();
    return 0;
  }
  r->waiters.emplace(id, Waiter{resume, context});
  return id;
}
extern "C" void s8_unwatch(Runtime *r, int64_t id) { r->waiters.erase(id); }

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
