#include "engine.hpp"

namespace s8 {
// The default loader keeps the original, entirely virtual namespace.
static std::string virtualName(std::string name, const std::string &base) {
  if (name.starts_with("./") || name.starts_with("../"))
    name = base.substr(0, base.rfind('/') + 1) + name;
  std::string result;
  for (size_t pos = 0; pos < name.size();) {
    auto end = name.find('/', pos);
    auto part = name.substr(pos, end - pos);
    if (part == "..") {
      if (result.empty())
        return {};
      result.erase(result.rfind('/'));
    } else if (!part.empty() && part != ".") {
      result += '/';
      result += part;
    }
    if (end == std::string::npos)
      break;
    pos = end + 1;
  }
  return result;
}

extern "C" bool s8_set_loader(Runtime *r, ModuleCallback call, void *context) {
  if (r->depth || r->loader.call || !r->modules.empty())
    return false;
  r->loader = {call, context};
  return true;
}

// Query only linked graphs with an outstanding evaluation, after the embedder
// has stopped pumping. V8 can locate the await in a transitive dependency.
extern "C" bool s8_stalled_await(Runtime *r) {
  if (r->depth)
    return false;
  Scope s(*r);
  for (auto &[_, entry] : r->modules) {
    if (entry.evaluation.IsEmpty() ||
        entry.evaluation.Get(s.isolate)->State() != Promise::kPending)
      continue;
    auto module = entry.module.Get(s.isolate);
    auto stalled = module->GetStalledTopLevelAwaitMessages(s.isolate);
    if (!stalled.second.empty()) {
      r->failure = s.describe(stalled.second[0]);
      return true;
    }
  }
  return false;
}

// Copy before returning from the Scoop UTF-8 borrow. The destination is
// private to this invocation, not the runtime's shared string buffer.
extern "C" void s8_module_reply(std::string *out, Wire value) {
  out->assign(static_cast<char *>(value.pointer), value.length);
}

static std::optional<std::string> request(Runtime &r, int32_t kind,
                                          std::string &name,
                                          std::string *base = nullptr,
                                          std::string *value = nullptr) {
  auto &loader = r.loader;
  if (loader.active) {
    raise(r.isolate, "Recursive module loader call");
    return {};
  }
  Wire inputs[] = {text(name), base ? text(*base) : Wire{UndefinedValue},
                   value ? text(*value) : Wire{UndefinedValue}};
  std::string reply;
  loader.active = true;
  auto status = loader.call(loader.context, &reply, kind, inputs);
  loader.active = false;
  if (status != 1) {
    if (reply.empty())
      reply = "Module loader failed";
    r.isolate->ThrowException(
        Exception::Error(str(r.isolate, reply.data(), reply.size())));
    return {};
  }
  return reply;
}

static std::optional<std::string> resolve(Runtime &r, std::string name,
                                          std::string *base = nullptr) {
  if (!r.loader.call)
    return virtualName(std::move(name), base ? *base : std::string{});
  auto key = request(r, base ? 2 : 1, name, base);
  if (key && key->empty()) {
    raise(r.isolate, "Empty module name returned by resolver");
    return {};
  }
  return key;
}

static MaybeLocal<Module> load(Runtime &r, const std::string &name) {
  auto found = r.modules.find(name);
  if (found == r.modules.end() && r.loader.call) {
    auto key = name;
    auto source = request(r, 0, key);
    if (!source)
      return {};
    found = r.modules.try_emplace(name).first;
    found->second.source = std::move(*source);
  }
  if (found == r.modules.end()) {
    auto message = "Unknown module " + name;
    raise(r.isolate, message.c_str());
    return {};
  }
  Entry &entry = found->second;
  if (!entry.module.IsEmpty())
    return entry.module.Get(r.isolate);
  ScriptOrigin origin(str(r.isolate, name.data(), name.size()), 0, 0, false, -1,
                      {}, false, false, true);
  ScriptCompiler::Source source(
      str(r.isolate, entry.source.data(), entry.source.size()), origin);
  Local<Module> module;
  if (!ScriptCompiler::CompileModule(r.isolate, &source).ToLocal(&module))
    return {};
  entry.module.Reset(r.isolate, module);
  std::string().swap(entry.source);
  return module;
}

static bool validate(Runtime &r, std::string &name, Local<Value> key,
                     Local<Value> value) {
  if (!r.loader.call) {
    raise(r.isolate, "Unsupported import attributes");
    return false;
  }
  auto k = utf8(r.isolate, key);
  auto v = utf8(r.isolate, value);
  return request(r, 3, name, &k, &v).has_value();
}

static MaybeLocal<Module> dependency(Local<Context>, Local<String> specifier,
                                     Local<FixedArray> attrs,
                                     Local<Module> referrer) {
  auto *i = Isolate::GetCurrent();
  auto &r = *current(i);
  auto base = utf8(i, referrer->GetResourceName());
  auto key = resolve(r, utf8(i, specifier), &base);
  if (!key)
    return {};
  // Static attributes are triples (key, value, source offset).
  for (int j = 0; j < attrs->Length(); j += 3)
    if (!validate(r, *key, attrs->Get(j).As<Value>(),
                  attrs->Get(j + 1).As<Value>()))
      return {};
  return load(r, *key);
}

static MaybeLocal<Module> linkModule(Runtime &r, const std::string &name) {
  Local<Module> module;
  if (!load(r, name).ToLocal(&module))
    return {};
  if (module->GetStatus() == Module::kUninstantiated &&
      !module->InstantiateModule(r.ctx(), dependency).FromMaybe(false))
    return {};
  if (module->GetStatus() == Module::kEvaluating ||
      module->GetStatus() == Module::kInstantiating) {
    raise(r.isolate, "Recursive module evaluation");
    return {};
  }
  return module;
}

static MaybeLocal<Promise> runModule(Runtime &r, const std::string &name,
                                     Local<Module> module) {
  auto &entry = r.modules.at(name);
  if (entry.evaluation.IsEmpty()) {
    Local<Value> result;
    if (!module->Evaluate(r.ctx()).ToLocal(&result))
      return {};
    entry.evaluation.Reset(r.isolate, result.As<Promise>());
  }
  return entry.evaluation.Get(r.isolate);
}

static MaybeLocal<Value> evaluate(Runtime &r, const std::string &name) {
  Local<Module> module;
  Local<Promise> evaluated;
  if (!linkModule(r, name).ToLocal(&module) ||
      !runModule(r, name, module).ToLocal(&evaluated))
    return {};
  auto context = r.ctx();
  Local<Function> expose;
  if (!Function::New(
           context,
           [](const FunctionCallbackInfo<Value> &args) {
             args.GetReturnValue().Set(args.Data());
           },
           module->GetModuleNamespace())
           .ToLocal(&expose))
    return {};
  Local<Promise> promise;
  if (!evaluated->Then(context, expose).ToLocal(&promise))
    return {};
  return promise;
}

static MaybeLocal<Promise> dynamicImport(Local<Context> context, Local<Data>,
                                         Local<Value> base,
                                         Local<String> specifier,
                                         Local<FixedArray> attrs) {
  auto *i = Isolate::GetCurrent();
  Local<Promise::Resolver> start;
  if (!Promise::Resolver::New(context).ToLocal(&start))
    return {};
  // Resolve and evaluate in a microtask. The referrer may still be evaluating,
  // and errors from either host hook must reject import(), not escape it.
  if (base.IsEmpty())
    base = Undefined(i);
  // Dynamic attributes are pairs without source offsets. Keep them alive
  // alongside the referrer until the deferred import runs.
  std::vector<Local<Value>> inputs{specifier, base};
  for (int j = 0; j < attrs->Length(); ++j)
    inputs.push_back(attrs->Get(j).As<Value>());
  Local<Function> run;
  if (!Function::New(
           context,
           [](const FunctionCallbackInfo<Value> &args) {
             auto *iso = args.GetIsolate();
             auto &r = *current(iso);
             auto input = args.Data().As<Array>();
             Local<Value> name, referrer, result;
             if (!input->Get(r.ctx(), 0).ToLocal(&name) ||
                 !input->Get(r.ctx(), 1).ToLocal(&referrer))
               return;
             auto base = utf8(iso, referrer);
             auto key = resolve(r, utf8(iso, name), &base);
             if (!key)
               return;
             for (uint32_t j = 2; j < input->Length(); j += 2) {
               Local<Value> k, v;
               if (!input->Get(r.ctx(), j).ToLocal(&k) ||
                   !input->Get(r.ctx(), j + 1).ToLocal(&v) ||
                   !validate(r, *key, k, v))
                 return;
             }
             if (evaluate(r, *key).ToLocal(&result))
               args.GetReturnValue().Set(result);
           },
           Array::New(i, inputs.data(), inputs.size()))
           .ToLocal(&run))
    return {};
  if (start->Resolve(context, Undefined(i)).IsNothing())
    return {};
  return start->GetPromise()->Then(context, run);
}

void installModules(Isolate *i) {
  i->SetHostImportModuleDynamicallyCallback(dynamicImport);
  i->SetHostInitializeImportMetaObjectCallback(
      [](Local<Context> context, Local<Module> module, Local<Object> meta) {
        auto ok =
            meta->CreateDataProperty(context, str(Isolate::GetCurrent(), "url"),
                                     module->GetResourceName());
        if (ok.IsNothing())
          return;
      });
}

extern "C" Wire s8_module_sync(Runtime *r, Wire specifier) {
  Scope s(*r);
  auto key = resolve(*r, std::string(static_cast<char *>(specifier.pointer),
                                     specifier.length));
  Local<Module> module;
  if (!key || !linkModule(*r, *key).ToLocal(&module))
    return s.error();
  if (module->IsGraphAsync())
    return r->fail("Cannot synchronously import a graph with top-level await");
  Local<Promise> result;
  if (!runModule(*r, *key, module).ToLocal(&result))
    return s.error();
  if (result->State() == Promise::kRejected) {
    result->MarkAsHandled();
    observe(*r, result);
    s.isolate->ThrowException(result->Result());
    return s.error();
  }
  s.checkpoint();
  return r->encode(module->GetModuleNamespace());
}

extern "C" Wire s8_module(Runtime *r, Wire specifier, Wire source) {
  Scope s(*r);
  auto key = resolve(*r, std::string(static_cast<char *>(specifier.pointer),
                                     specifier.length));
  if (!key)
    return s.error();
  if (key->empty())
    return r->fail("invalid module name");
  if (source.tag == Text) {
    auto [entry, added] = r->modules.try_emplace(*key);
    if (!added)
      return r->fail("duplicate module name");
    entry->second.source.assign(static_cast<char *>(source.pointer),
                                source.length);
    return {UndefinedValue};
  }
  return s.result(evaluate(*r, *key));
}
} // namespace s8
