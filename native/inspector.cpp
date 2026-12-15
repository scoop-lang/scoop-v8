#include "engine.hpp"
#include <v8-inspector.h>

namespace s8 {
using namespace v8_inspector;

struct Inspector final : V8InspectorClient, V8Inspector::Channel {
  Runtime &rt;
  std::deque<std::string> messages;
  std::unique_ptr<V8Inspector> inspector;
  std::unique_ptr<V8InspectorSession> session;
  explicit Inspector(Runtime &r)
      : rt(r), inspector(V8Inspector::create(r.isolate, this)) {
    const uint8_t name[] = "Scoop";
    inspector->contextCreated(V8ContextInfo(r.ctx(), 1, StringView(name, 5)));
    session = inspector->connect(1, this, {}, V8Inspector::kFullyTrusted);
  }
  ~Inspector() override {
    session.reset();
    inspector->contextDestroyed(rt.ctx());
  }
  Local<Context> ensureDefaultContextInGroup(int) override { return rt.ctx(); }
  void runMessageLoopOnPause(int) override { session->resume(); }
  void send(std::unique_ptr<StringBuffer> message) {
    HandleScope handles(rt.isolate);
    auto view = message->string();
    auto string =
        view.is8Bit()
            ? String::NewFromOneByte(rt.isolate, view.characters8(),
                                     NewStringType::kNormal, view.length())
            : String::NewFromTwoByte(rt.isolate, view.characters16(),
                                     NewStringType::kNormal, view.length());
    messages.emplace_back(utf8(rt.isolate, string.ToLocalChecked()));
  }
  void sendResponse(int, std::unique_ptr<StringBuffer> message) override {
    send(std::move(message));
  }
  void sendNotification(std::unique_ptr<StringBuffer> message) override {
    send(std::move(message));
  }
  void flushProtocolNotifications() override {}
};

void closeInspector(Runtime &r) {
  delete r.inspector;
  r.inspector = nullptr;
}

extern "C" Wire s8_inspect(Runtime *r, Wire json) {
  if (r->depth)
    return r->fail("cannot dispatch Inspector recursively");
  Scope s(*r);
  if (json.tag == NullValue) {
    closeInspector(*r);
    return {UndefinedValue};
  }
  if (!r->inspector)
    r->inspector = new Inspector(*r);
  if (json.tag == Text) {
    auto input = r->decode(json).As<String>();
    std::vector<uint16_t> message(input->Length());
    input->WriteV2(s.isolate, 0, message.size(), message.data());
    r->inspector->session->dispatchProtocolMessage(
        StringView(message.data(), message.size()));
    s.checkpoint();
    return {UndefinedValue};
  }
  auto &queue = r->inspector->messages;
  if (queue.empty())
    return {UndefinedValue};
  r->buffer = std::move(queue.front());
  queue.pop_front();
  return text(r->buffer);
}
} // namespace s8
