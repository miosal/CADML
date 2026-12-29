// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include "lua_string_eval.hpp"

#include "expression_fields.hpp"

#include <cadml/compile/bundler.hpp>
#include <cadml/expression.hpp>

#include <algorithm>
#include <cctype>
#include <map>
#include <memory>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <variant>

namespace cadml::compile::detail {

namespace {

// What the external-function bridge did during one evaluation.
struct LuaUse {
    SourceRange source;
    bool        called = false;   // a Lua function supplied a value
    std::string text = {};        // the last function that returned text
    std::string error = {};       // why the last one that failed did
};

// Build an ExpressionEvaluator whose unknown functions are looked up in
// the file's scripts.
ExpressionEvaluator make_evaluator(
    const std::unordered_map<std::string, double>& params,
    LuaRuntime& rt,
    LuaUse& use)
{
    ExpressionEvaluator e;
    for (const auto& [name, val] : params) e.set_param(name, val);
    e.set_external_func([&rt, &use](std::string_view name,
                                const std::vector<ExpressionValue>& args)
                                -> std::optional<ExpressionValue> {
        std::vector<double> numbers;
        for (const auto& a : args) {
            if (a.kind != ExpressionValue::Number) {
                use.error = "Lua call `" + std::string(name) + "`: a script"
                            " function is given numbers only, not text";
                return std::nullopt;
            }
            numbers.push_back(a.number);
        }
        std::vector<LuaError> errs;
        const auto value = rt.call(name, numbers, use.source, errs);
        if (!value) {
            if (!errs.empty()) use.error = errs.front().message;
            return std::nullopt;
        }
        use.called = true;
        if (const auto* text = std::get_if<std::string>(&*value)) {
            use.text = name;
            return ExpressionValue::from_string(*text);
        }
        return ExpressionValue::from_number(std::get<double>(*value));
    });
    return e;
}

// True if some `(` directly follows a name, as in `f(x)` or `m.f (x)`.
bool has_call(std::string_view block) {
    for (std::size_t i = 0; i < block.size(); ++i) {
        if (block[i] != '(') continue;
        std::size_t j = i;
        while (j > 0 && std::isspace(static_cast<unsigned char>(block[j - 1]))) --j;
        if (j > 0 && (std::isalnum(static_cast<unsigned char>(block[j - 1])) ||
                      block[j - 1] == '_')) return true;
    }
    return false;
}

// Why a call in an expression that failed to evaluate is wrong whatever the
// instance: a function that failed, that the file doesn't have, or that was
// given the wrong number of arguments. Other failures may be a def's own
// param or a loop variable, which only later passes know.
bool report_call(const std::vector<ExpressionError>& ee, const LuaUse& use,
                 SourceRange src, const std::string& prefix,
                 const LuaBudget& budget,
                 std::vector<CompileError>& errors,
                 std::vector<CallFailure>& failures) {
    if (ee.empty()) return false;
    const auto& first = ee.front();
    if (first.kind == ExpressionError::UnknownFunction) {
        if (!use.error.empty()) {
            CompileError e{ CompileError::Lua, prefix + use.error, src };
            // Going over a limit is an error in every version.
            if (budget.exhausted) errors.push_back(std::move(e));
            else                  failures.push_back({ std::move(e), false });
            return true;
        }
        constexpr std::string_view kUnknown = "unknown function: ";
        failures.push_back({ { CompileError::Lua, prefix + "`" +
            first.message.substr(first.message.find(kUnknown) + kUnknown.size()) +
            "` is not a function this file defines or imports."
            " A file sees only its own scripts", src }, true });
        return true;
    }
    if (first.kind == ExpressionError::WrongArguments) {
        failures.push_back({ { CompileError::Schema, prefix + first.message, src },
                             false });
        return true;
    }
    return false;
}

}  // namespace

// One file's scripts and the scope its calls are worked out in.
struct Scripts::FileRuntime {
    std::unordered_map<std::string, double> params;
    LuaRuntime          rt;
    LuaUse              use;
    ExpressionEvaluator eval;

    std::shared_ptr<LuaBudget> budget;
    bool                       sealed;
    std::vector<LuaError>      warnings;

    FileRuntime(std::shared_ptr<LuaBudget> b, bool is_sealed)
        : rt(b, is_sealed), budget(std::move(b)), sealed(is_sealed) {}

    // Replace each `{...}` of `s` that calls a script function by its value.
    // Param refs and plain arithmetic stay for the engine, which knows the
    // instance's overrides. `takes_text`: text can stand there too.
    void resolve_blocks(std::string& s, bool takes_text, SourceRange src,
                        std::vector<CompileError>& errors,
                        std::vector<CallFailure>& failures);
};

void Scripts::FileRuntime::resolve_blocks(std::string& s, bool takes_text,
                                          SourceRange src,
                                          std::vector<CompileError>& errors,
                                          std::vector<CallFailure>& failures)
{
    std::string out;
    out.reserve(s.size());
    std::size_t i = 0;
    while (i < s.size()) {
        if (s[i] != '{') {
            out.push_back(s[i++]);
            continue;
        }
        const std::size_t end = s.find('}', i);
        if (end == std::string::npos) {
            out.append(s, i, std::string::npos);
            break;
        }
        const std::string_view block(s.data() + i, end - i + 1);
        i = end + 1;
        if (!has_call(block)) {
            out.append(block);
            continue;
        }
        std::vector<ExpressionError> ee;
        use = { src };
        const auto resolved = eval.evaluate(block, src, ee);
        const bool is_text = resolved && resolved->kind == ExpressionValue::String;
        if (!use.text.empty() && !(takes_text && is_text)) {
            const auto problem = "Lua function `" + use.text +
                                 "` returned text where a number is needed";
            if (sealed) {
                errors.push_back({ CompileError::Lua, problem, src });
                out.append(block);
                continue;
            }
            warnings.push_back({ problem, src });
        }
        // Native built-ins (`max`, `cos`, ...) alone stay symbolic too: the
        // engine has them, and an override must still reach their arguments.
        if (resolved && ee.empty() && use.called) {
            // 17 digits: the engine must read back the number Lua gave.
            out.append(is_text
                ? resolved->str
                : format_double_canonical(resolved->number, 17));
        } else {
            out.append(block);
            report_call(ee, use, src, "", *budget, errors, failures);
        }
    }
    s = std::move(out);
}

Scripts::Scripts(Document& doc, ParamsByFile& scopes, const Modules& modules)
    : doc_(doc), scopes_(scopes), modules_(modules),
      budget_(std::make_shared<LuaBudget>()) {}

Scripts::~Scripts() = default;

void Scripts::forget(SourceFileId file) { runtimes_.erase(file); }

Scripts::FileRuntime& Scripts::runtime_for(SourceFileId file,
                                           std::vector<CompileError>& errors,
                                           std::vector<CallFailure>& failures)
{
    auto& slot = runtimes_[file];
    if (slot) return *slot;
    slot = std::make_unique<FileRuntime>(budget_,
                                         !before_namespaces(modules_, file));
    auto& own = *slot;
    const auto declared = scopes_.find(file);

    // Scripts may read params while they load, so first bind those whose
    // value needs no script.
    ExpressionEvaluator plain;
    if (declared != scopes_.end()) {
        for (const auto& p : declared->second) {
            std::vector<ExpressionError> ee;
            if (auto v = plain.evaluate_number(p.value_expr, p.source, ee)) {
                plain.set_param(p.name, *v);
                own.params[p.name] = *v;
            }
        }
    }
    own.rt.set_params(own.params);
    Document scripts;
    if (const auto m = modules_.find(file); m != modules_.end()) {
        scripts.nodes = m->second.scripts;
    }
    for (auto& le : own.rt.load_inline_scripts(scripts)) {
        errors.push_back({ CompileError::Lua, le.message, le.source });
    }
    own.eval = make_evaluator(own.params, own.rt, own.use);
    if (declared == scopes_.end()) return own;

    // Then the params whose default calls a script, in declaration order, so
    // that each can be given the ones before it.
    for (auto& p : declared->second) {
        if (budget_->exhausted) break;
        std::vector<ExpressionError> ee;
        own.use = { p.source };
        const auto v = own.eval.evaluate_number(p.value_expr, p.source, ee);
        if (!v) {
            if (!has_call(p.value_expr)) continue;
            const auto prefix = "param `" + p.name + "`: ";
            if (!report_call(ee, own.use, p.source, prefix, *budget_, errors,
                             failures) &&
                own.use.called && !ee.empty()) {
                // A function returned text where a number is needed.
                errors.push_back({ CompileError::Lua,
                                   prefix + ee.front().message, p.source });
            }
            continue;
        }
        if (own.use.called) {
            p.value_expr  = format_double_canonical(*v, 17);
            p.from_script = true;
        }
        own.params[p.name] = *v;
        own.eval.set_param(p.name, *v);
        own.rt.set_params(own.params);
    }
    return own;
}

void Scripts::load(std::vector<CompileError>& errors,
                   std::vector<CallFailure>& failures)
{
    if (doc_.meta.compiled) return;
    // In file order, and also where nothing calls them, so that a broken
    // script is always reported.
    std::vector<SourceFileId> files;
    for (const auto& [file, m] : modules_) {
        if (!m.scripts.empty() && !runtimes_.count(file)) files.push_back(file);
    }
    // A param may call Lua's own library in a file that has no script.
    for (const auto& [file, params] : scopes_) {
        const bool calls = std::any_of(params.begin(), params.end(),
            [](const auto& p) { return has_call(p.value_expr); });
        if (calls && !runtimes_.count(file)) files.push_back(file);
    }
    std::sort(files.begin(), files.end());
    files.erase(std::unique(files.begin(), files.end()), files.end());
    for (const auto file : files) {
        // Once scripts are stopped, the first error has said so.
        if (!budget_->exhausted) (void)runtime_for(file, errors, failures);
    }
}

void Scripts::call(std::vector<CompileError>& errors,
                   std::vector<CallFailure>& failures)
{
    if (doc_.meta.compiled) return;
    for (auto& n : doc_.nodes) {
        if (n.dead) continue;
        const auto file = module_of(modules_, n);
        const auto* path = std::get_if<PathAttrs>(&n.attrs);
        for_each_expression(n, [&](std::string& s) {
            if (budget_->exhausted || !has_call(s)) return;
            // Only a param's default may be written without the braces.
            const bool bare = s.find('{') == std::string::npos;
            if (bare && n.type != NodeType::Param) return;
            std::string text = bare ? "{" + s + "}" : s;
            const auto before = text;
            runtime_for(file, errors, failures)
                .resolve_blocks(text, path && &s == &path->d, n.source,
                                errors, failures);
            if (text != before) s = std::move(text);
        });
    }
}

void Scripts::warn(std::vector<CompileError>& warnings) const
{
    const std::map<SourceFileId, const FileRuntime*> in_order = [&] {
        std::map<SourceFileId, const FileRuntime*> out;
        for (const auto& [file, own] : runtimes_) out.emplace(file, own.get());
        return out;
    }();
    for (const auto& [file, own] : in_order) {
        for (const auto* list : { &own->rt.warnings(), &own->warnings }) {
            for (const auto& w : *list) {
                warnings.push_back({ CompileError::Lua, w.message +
                    "; this is an error from version 0.4", w.source });
            }
        }
        for (const auto& [name, alias] : own->rt.names_borrowed()) {
            CompileError w;
            w.category = CompileError::Lua;
            w.message  = alias.empty()
                ? "`" + name + "` is a global of an inline script, used from"
                  " an imported Lua module. From version 0.4 a module sees"
                  " only its own names; pass the value as an argument"
                : "`" + name + "` belongs to the Lua module `" + alias +
                  "` and is used without that name. From version 0.4 write"
                  " `" + alias + "." + name + "`";
            w.source.file = file;
            warnings.push_back(std::move(w));
        }
    }
}

}  // namespace cadml::compile::detail
