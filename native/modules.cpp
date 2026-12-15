#include "engine.hpp"

namespace s8 {
// Virtual root shared by registration, static import, and import(). No file
// I/O.
static std::string resolve(std::string name, const std::string &base = {}) {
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

static MaybeLocal<Module> load(Runtime &r, const std::string &name) {
  auto found = r.modules.find(name);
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

static MaybeLocal<Module> dependency(Local<Context>, Local<String> specifier,
                                     Local<FixedArray> attrs,
                                     Local<Module> referrer) {
  auto *i = Isolate::GetCurrent();
  if (attrs->Length()) {
    raise(i, "Import attributes require a typed module loader");
    return {};
  }
  return load(*current(i), resolve(utf8(i, specifier),
                                   utf8(i, referrer->GetResourceName())));
}

static MaybeLocal<Value> evaluate(Runtime &r, const std::string &name) {
  Local<Module> module;
  if (!load(r, name).ToLocal(&module))
    return {};
  auto context = r.ctx();
  auto &entry = r.modules.at(name);
  if (module->GetStatus() == Module::kUninstantiated &&
      !module->InstantiateModule(context, dependency).FromMaybe(false))
    return {};
  if (module->GetStatus() == Module::kEvaluating ||
      module->GetStatus() == Module::kInstantiating)
    return raise(r.isolate, "Recursive module evaluation");
  Local<Promise> evaluated;
  if (entry.evaluation.IsEmpty()) {
    Local<Value> result;
    if (!module->Evaluate(context).ToLocal(&result))
      return {};
    evaluated = result.As<Promise>();
    entry.evaluation.Reset(r.isolate, evaluated);
  } else
    evaluated = entry.evaluation.Get(r.isolate);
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
  if (attrs->Length()) {
    if (start
            ->Reject(context, Exception::TypeError(
                                  str(i, "Unsupported import attributes")))
            .IsNothing())
      return {};
    return start->GetPromise();
  }
  auto name = resolve(utf8(i, specifier), utf8(i, base));
  // Start evaluation in a microtask: the referring module may still be
  // evaluating. A compilation error must reject import(), not escape it.
  Local<Function> run;
  if (!Function::New(
           context,
           [](const FunctionCallbackInfo<Value> &args) {
             auto *iso = args.GetIsolate();
             Local<Value> result;
             if (evaluate(*current(iso), utf8(iso, args.Data()))
                     .ToLocal(&result))
               args.GetReturnValue().Set(result);
           },
           str(i, name.data(), name.size()))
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

extern "C" Wire s8_module(Runtime *r, Wire specifier, Wire source) {
  Scope s(*r);
  auto key = resolve(
      std::string(static_cast<char *>(specifier.pointer), specifier.length));
  if (key.empty())
    return r->fail("invalid module name");
  if (source.tag == Text) {
    auto [entry, added] = r->modules.try_emplace(key);
    if (!added)
      return r->fail("duplicate module name");
    entry->second.source.assign(static_cast<char *>(source.pointer),
                                source.length);
    return {UndefinedValue};
  }
  return s.result(evaluate(*r, key));
}
} // namespace s8
