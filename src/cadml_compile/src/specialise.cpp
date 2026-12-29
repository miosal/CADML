// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include "specialise.hpp"

#include "expression_fields.hpp"
#include "lua_string_eval.hpp"
#include "subtree_ops.hpp"
#include "unrollers.hpp"

#include <cadml/expression.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace cadml::compile::detail {

namespace {

// Copies of defs one document may need. Each loads the file's scripts.
constexpr std::size_t kMaxCopies = 4096;

// The params of a body whose value the compiler needs: `all` when a script
// may read any of them.
struct Keys {
    bool all = false;
    std::set<std::string> names;
    bool any() const { return all || !names.empty(); }
    bool has(const std::string& name) const { return all || names.count(name); }
};

bool is_body(const Node& n) {
    return !n.dead && n.parent == NO_NODE &&
           (n.type == NodeType::Def || n.type == NodeType::Part ||
            n.type == NodeType::Assembly);
}

// Everything a body can name: its file's params, then its own.
std::vector<ParamDecl> params_of(const Document& doc, std::uint32_t body,
                                  const ParamsByFile& scopes) {
    auto out = file_params_in(
        doc, body, params_for(scopes, doc.nodes[body].source.file));
    for (const auto& c : doc.children(body)) {
        if (c.type != NodeType::Param) continue;
        const auto& pa = std::get<ParamAttrs>(c.attrs);
        if (pa.from_file) continue;
        out.push_back({ pa.name, pa.value_expr, pa.min, pa.max, c.source });
    }
    return out;
}

// One evaluation of a body with given values. Its nodes are filed under an
// id of their own for as long as evaluate_bodies runs, so that every pass
// which looks params or scripts up by file finds this body's.
class Scopes {
public:
    Scopes(Document& doc, ParamsByFile& scopes, Modules& modules)
        : doc_(doc), scopes_(scopes), modules_(modules) {
        next_ = static_cast<SourceFileId>(doc.source_files.size());
        for (const auto& n : doc.nodes) {
            if (n.source.file != NO_FILE) next_ = std::max(next_, n.source.file + 1);
        }
        for (const auto& kv : modules) next_ = std::max(next_, kv.first + 1);
    }

    SourceFileId file_of(SourceFileId scope) const {
        const auto it = origin_.find(scope);
        return it == origin_.end() ? scope : it->second;
    }

    void open(std::uint32_t body, std::vector<ParamDecl> params, bool scripts) {
        const auto file  = file_of(doc_.nodes[body].source.file);
        const auto scope = next_++;
        origin_[scope] = file;
        scopes_[scope] = std::move(params);
        auto& m = modules_[scope];
        if (const auto own = modules_.find(file); own != modules_.end()) {
            m.version = own->second.version;
            if (scripts) m.scripts = own->second.scripts;
        }
        for (const auto idx : collect_subtree(doc_, body)) {
            doc_.nodes[idx].source.file = scope;
        }
    }

    void close(Diagnostics out) {
        auto restore = [&](SourceRange& s) { s.file = file_of(s.file); };
        for (auto& n : doc_.nodes) restore(n.source);
        for (auto& e : out.errors) restore(e.source);
        for (auto& w : out.warnings) restore(w.source);
        for (const auto& kv : origin_) {
            scopes_.erase(kv.first);
            modules_.erase(kv.first);
        }
    }

private:
    Document&     doc_;
    ParamsByFile& scopes_;
    Modules&      modules_;
    SourceFileId  next_ = 0;
    std::unordered_map<SourceFileId, SourceFileId> origin_;
};

// What an instance sets on its def: the attributes written on it that name
// a <param> of the def, and for a def of the same imported file the file's
// params (see hoist_params).
std::unordered_map<std::string, std::string> passed_params(
    const Document& doc, const Node& inst, std::uint32_t def,
    const ParamsByFile& scopes, const Scopes& ids)
{
    std::unordered_map<std::string, std::string> out;
    const auto& written = std::get<InstanceAttrs>(inst.attrs).param_overrides;
    for (const auto& c : doc.children(def)) {
        if (c.type != NodeType::Param) continue;
        const auto it = written.find(std::get<ParamAttrs>(c.attrs).name);
        if (it != written.end()) out.insert(*it);
    }
    const auto file = ids.file_of(inst.source.file);
    if (file != 0 && file == ids.file_of(doc.nodes[def].source.file)) {
        for (const auto& name :
             inherited_params(doc, def, params_for(scopes, file))) {
            out.emplace(name, "{" + name + "}");
        }
    }
    return out;
}

// Which params each body needs as numbers.
class KeyParams {
public:
    KeyParams(const Document& doc, const ParamsByFile& scopes, const Scopes& ids)
        : doc_(doc), scopes_(scopes), ids_(ids) {
        for (std::uint32_t i = 0; i < doc.nodes.size(); ++i) {
            if (is_body(doc.nodes[i])) scan(i);
        }
        // An instance that passes `{n}` to such a param makes `n` one too.
        for (bool grew = true; grew;) {
            grew = false;
            for (const auto& [inst, body] : instances_) {
                const auto def = target(doc.nodes[inst]);
                if (def == NO_NODE || !keys_[def].any()) continue;
                const auto before = keys_[body].names.size();
                for (const auto& [name, expr] :
                     passed_params(doc, doc.nodes[inst], def, scopes, ids)) {
                    if (keys_[def].has(name)) add(body, expr);
                }
                grew = grew || keys_[body].names.size() != before;
            }
        }
    }

    const Keys& of(std::uint32_t body) const {
        static const Keys kNone;
        const auto it = keys_.find(body);
        return it == keys_.end() ? kNone : it->second;
    }

    // Defs that some instance gives a value the compiler needs.
    std::vector<std::uint32_t> specialised() const {
        std::set<std::uint32_t> out;
        for (const auto& use : instances_) {
            const auto& inst = doc_.nodes[use.first];
            const auto def = target(inst);
            if (def == NO_NODE || !of(def).any()) continue;
            for (const auto& kv :
                 passed_params(doc_, inst, def, scopes_, ids_)) {
                if (of(def).has(kv.first)) out.insert(def);
            }
        }
        return { out.begin(), out.end() };
    }

private:
    std::uint32_t target(const Node& inst) const {
        const auto it =
            doc_.defs.find(std::get<InstanceAttrs>(inst.attrs).ref_name);
        return it == doc_.defs.end() ? NO_NODE : it->second;
    }

    // `expr` decides something: so do the params it names, and the params
    // those are derived from.
    void add(std::uint32_t body, std::string_view expr) {
        for (const auto& p : params_[body]) {
            if (reads(expr, p.name) && keys_[body].names.insert(p.name).second) {
                add(body, "{" + p.value_expr + "}");
            }
        }
    }

    void scan(std::uint32_t body) {
        params_[body] = params_of(doc_, body, scopes_);
        auto& keys = keys_[body];
        const auto nodes = collect_subtree(doc_, body);

        // Tell script calls from built-in functions by trying the expression:
        // only an unknown function reaches the hook.
        bool script = false;
        auto e = scope_of(doc_, body, scopes_);
        e.set_external_func([&](std::string_view,
                                const std::vector<ExpressionValue>&)
                                -> std::optional<ExpressionValue> {
            script = true;
            return ExpressionValue::from_number(1);
        });
        for (const auto idx : nodes) {
            const auto& n = doc_.nodes[idx];
            if (n.type == NodeType::For) e.set_param(std::get<ForAttrs>(n.attrs).var, 1);
        }

        auto look_for_call = [&](const std::string& s, SourceRange at) {
            for (auto open = s.find('{'); open != std::string::npos && !script;
                 open = s.find('{', open + 1)) {
                const auto block = std::string_view(s).substr(
                    open, s.find('}', open) - open + 1);
                if (block.find('(') == std::string_view::npos) continue;
                std::vector<ExpressionError> errs;
                (void)e.evaluate_string(block, at, errs);
                script = script || !errs.empty();
            }
        };
        for (const auto& p : params_[body]) {
            // A default may be written without the braces.
            const bool bare = p.value_expr.find('{') == std::string::npos;
            look_for_call(bare ? "{" + p.value_expr + "}" : p.value_expr, p.source);
        }

        for (const auto idx : nodes) {
            const auto& n = doc_.nodes[idx];
            if (n.dead) continue;
            if (n.type == NodeType::Instance) {
                instances_.emplace_back(idx, body);
                const auto& ia = std::get<InstanceAttrs>(n.attrs);
                if (!ia.at.empty() || !ia.port.empty()) keys.all = true;
            }
            for_each_name(n, [&](const std::string& s) { add(body, s); });
            // Mates are solved from the values the assembly has now.
            if (n.type == NodeType::Connect) keys.all = true;
            if (n.type == NodeType::For || n.type == NodeType::Pattern) {
                for_each_expression(n, [&](const std::string& s) { add(body, s); });
                if (n.type == NodeType::Pattern) {
                    add(body, std::get<PatternAttrs>(n.attrs).axis);
                }
                continue;
            }
            for_each_expression(n, [&](const std::string& s) {
                look_for_call(s, n.source);
            });
        }
        keys.all = keys.all || script;
    }

    const Document&     doc_;
    const ParamsByFile& scopes_;
    const Scopes&       ids_;
    std::unordered_map<std::uint32_t, Keys> keys_;
    std::unordered_map<std::uint32_t, std::vector<ParamDecl>> params_;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> instances_;  // and body
};

// Give `body` a <param> child for each of `params`, in that order ahead of
// those it has, taking over the values of same-named ones. The new ones
// are the file's: a body has those it declares itself.
void write_params(Document& doc, std::uint32_t body,
                   const std::vector<ParamDecl>& params) {
    std::unordered_map<std::string, std::uint32_t> have;
    for (const auto& c : doc.children(body)) {
        if (c.type != NodeType::Param) continue;
        have.emplace(std::get<ParamAttrs>(c.attrs).name,
                     static_cast<std::uint32_t>(&c - doc.nodes.data()));
    }
    std::uint32_t last = NO_NODE;
    const auto old_first = doc.nodes[body].first_child;
    for (const auto& p : params) {
        if (const auto it = have.find(p.name); it != have.end()) {
            std::get<ParamAttrs>(doc.nodes[it->second].attrs).value_expr =
                p.value_expr;
            continue;
        }
        Node n;
        n.type   = NodeType::Param;
        n.parent = body;
        n.attrs  = ParamAttrs{ p.name, p.value_expr, p.min, p.max, true,
                               p.from_script };
        n.source = p.source;
        n.next_sibling = old_first;
        const auto idx = static_cast<std::uint32_t>(doc.nodes.size());
        doc.nodes.push_back(std::move(n));
        have.emplace(p.name, idx);
        (last == NO_NODE ? doc.nodes[body].first_child
                         : doc.nodes[last].next_sibling) = idx;
        last = idx;
    }
}

// Runs the scripts of a document. A file sees its own; one from before 0.4
// that calls another file's function gets them all, as 0.3 loaded them.
class ScriptCalls {
public:
    ScriptCalls(Document& doc, ParamsByFile& scopes, Modules& modules,
                const Scopes& ids, Diagnostics out)
        : scripts_(doc, scopes, modules), modules_(modules), ids_(ids), out_(out) {}

    // Param defaults that call a script: loops may need them.
    void params() {
        std::vector<CallFailure> failures;
        scripts_.load(out_.errors, failures);
        settle(std::move(failures));
    }

    void expressions() {
        std::vector<CallFailure> failures;
        scripts_.call(out_.errors, failures);
        settle(std::move(failures));
    }

    void finish() { scripts_.warn(out_.warnings); }

private:
    void settle(std::vector<CallFailure> failures) {
        std::set<SourceFileId> retry;
        for (const auto& f : failures) {
            const auto file = f.error.source.file;
            if (f.unknown && before_namespaces(modules_, file) &&
                !shared_.count(file)) retry.insert(file);
        }
        if (!retry.empty()) failures = share(retry, std::move(failures));
        for (auto& f : failures) {
            const auto file = f.error.source.file;
            report_by_version(out_, modules_, file, f.error.category,
                              std::move(f.error.message), f.error.source);
        }
    }

    // Give each of `files` the scripts of all files, its own last so that
    // its definitions win, and call again. What works then only warns.
    std::vector<CallFailure> share(const std::set<SourceFileId>& files,
                                   std::vector<CallFailure> failures) {
        std::vector<Node> everyones;
        for (const auto& [file, m] : std::map<SourceFileId, Module>(
                 modules_.begin(), modules_.end())) {
            if (ids_.file_of(file) != file) continue;
            for (const auto& s : m.scripts) {
                const auto& script = std::get<ScriptAttrs>(s.attrs);
                const bool listed = std::any_of(
                    everyones.begin(), everyones.end(), [&](const Node& o) {
                        const auto& other = std::get<ScriptAttrs>(o.attrs);
                        return other.source == script.source &&
                               other.module == script.module;
                    });
                if (!listed) everyones.push_back(s);
            }
        }
        std::map<SourceFileId, std::vector<Node>> own;
        for (const auto file : files) {
            auto& scripts = modules_.at(file).scripts;
            own[file] = scripts;
            auto all = everyones;
            all.insert(all.end(), scripts.begin(), scripts.end());
            scripts = std::move(all);
            scripts_.forget(file);
            shared_.insert(file);
        }
        std::vector<CallFailure> again;
        scripts_.load(out_.errors, again);
        scripts_.call(out_.errors, again);
        for (auto& [file, scripts] : own) modules_.at(file).scripts = std::move(scripts);

        for (auto& f : failures) {
            if (!f.unknown || !files.count(f.error.source.file)) {
                again.push_back(std::move(f));
                continue;
            }
            const auto& a = f.error;
            const bool still = std::any_of(again.begin(), again.end(),
                [&](const CallFailure& g) {
                    const auto& b = g.error;
                    return a.message == b.message &&
                           a.source.file == b.source.file &&
                           a.source.line == b.source.line &&
                           a.source.column == b.source.column;
                });
            if (still) continue;
            f.error.message += "; another file's script was called instead";
            again.push_back(std::move(f));
        }
        return again;
    }

    Scripts                scripts_;
    Modules&               modules_;
    const Scopes&          ids_;
    Diagnostics            out_;
    std::set<SourceFileId> shared_;   // files that have been given them all
};

}  // namespace

void evaluate_bodies(Document& doc, ParamsByFile& scopes, Modules& modules,
                      Diagnostics out) {
    Scopes ids(doc, scopes, modules);
    const KeyParams keys(doc, scopes, ids);

    // An untouched copy of every def that will be specialised: the def
    // itself is unrolled below with its own values.
    std::unordered_map<std::uint32_t, std::uint32_t> pristine;
    // Its params as written: `scopes` is about to get the results of those
    // whose default calls a script, which another value may change.
    std::unordered_map<std::uint32_t, std::vector<ParamDecl>> declared;
    for (const auto def : keys.specialised()) {
        const auto copy = clone_subtree(doc, def, NO_NODE);
        for (const auto idx : collect_subtree(doc, copy)) doc.nodes[idx].dead = true;
        pristine.emplace(def, copy);
        declared.emplace(def, params_of(doc, def, scopes));
    }
    // A body with params of its own is evaluated with them.
    const auto bodies = static_cast<std::uint32_t>(doc.nodes.size());
    for (std::uint32_t i = 0; i < bodies; ++i) {
        if (!is_body(doc.nodes[i]) || !keys.of(i).any()) continue;
        if (!own_params(doc, i).empty()) {
            ids.open(i, params_of(doc, i, scopes), keys.of(i).all);
        }
    }

    // Such a def is set aside until an instance takes it as it is written:
    // when every use passes other values, a loop that fails for the
    // defaults is no mistake of the author's.
    std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> aside;
    for (const auto& [def, copy] : pristine) {
        auto& nodes = aside[def];
        for (const auto idx : collect_subtree(doc, def)) {
            if (doc.nodes[idx].dead) continue;
            doc.nodes[idx].dead = true;
            nodes.push_back(idx);
        }
    }
    std::set<std::uint32_t> wanted_as_written;
    std::vector<std::uint32_t> woken;       // their nodes, to look at
    std::set<std::uint32_t> copied;         // defs some instance has a copy of
    // After a round, not during it: the loops of a def taken up have to
    // be unrolled before its instances are looked at.
    auto wake = [&] {
        for (const auto def : std::exchange(wanted_as_written, {})) {
            const auto it = aside.find(def);
            if (it == aside.end()) continue;
            for (const auto idx : it->second) doc.nodes[idx].dead = false;
            woken.insert(woken.end(), it->second.begin(), it->second.end());
            aside.erase(it);
        }
    };

    UnrollBudget budget;
    std::map<std::string, std::uint32_t> copies;   // def and values → copy
    bool full = false;
    auto copy_of = [&](std::uint32_t def, const std::string& key,
                       const std::unordered_map<std::string, double>& values)
        -> std::uint32_t {
        if (const auto it = copies.find(key); it != copies.end()) return it->second;
        const auto size = collect_subtree(doc, pristine.at(def)).size();
        if (copies.size() >= kMaxCopies || !budget.charge(size)) return NO_NODE;

        const auto copy = clone_subtree(doc, pristine.at(def), NO_NODE);
        for (const auto idx : collect_subtree(doc, copy)) doc.nodes[idx].dead = false;
        doc.nodes[copy].next_sibling = doc.nodes[def].next_sibling;
        doc.nodes[def].next_sibling = copy;

        auto params = declared.at(def);
        for (auto& p : params) {
            if (const auto v = values.find(p.name); v != values.end()) {
                p.value_expr = format_double_canonical(v->second, 17);
            }
        }
        write_params(doc, copy, params);
        ids.open(copy, std::move(params), keys.of(def).all);

        const auto base = def_name(doc.nodes[def]);
        auto name = base;
        for (int k = 2; doc.defs.count(name); ++k) name = base + "-" + std::to_string(k);
        def_name(doc.nodes[copy]) = name;
        doc.defs.emplace(name, copy);
        copies.emplace(key, copy);
        return copy;
    };

    ScriptCalls scripts(doc, scopes, modules, ids, out);
    BodyScopes callers(doc, scopes);
    for (std::uint32_t seen = 0;;) {
        scripts.params();
        unroll_for_elements(doc, scopes, modules, budget, out);
        unroll_pattern_elements(doc, scopes, modules, budget, out);
        scripts.expressions();
        work_out_names(doc, callers, modules, out);

        // Instances not looked at yet: those made since the last round,
        // and those of defs taken up in it.
        const auto end = static_cast<std::uint32_t>(doc.nodes.size());
        auto todo = std::exchange(woken, {});
        for (std::uint32_t i = seen; i < end; ++i) todo.push_back(i);
        for (const auto i : todo) {
            if (doc.nodes[i].dead || doc.nodes[i].type != NodeType::Instance) continue;
            const auto found = doc.defs.find(
                std::get<InstanceAttrs>(doc.nodes[i].attrs).ref_name);
            if (found == doc.defs.end() || !pristine.count(found->second)) continue;
            const auto def = found->second;

            std::map<std::string, std::string> wanted;
            for (auto& [name, expr] :
                 passed_params(doc, doc.nodes[i], def, scopes, ids)) {
                if (keys.of(def).has(name)) wanted.emplace(name, expr);
            }
            auto& caller = callers.around(i);
            auto own    = scope_of(doc, def, scopes);
            std::unordered_map<std::string, double> values;
            std::string key = found->first;
            bool differs = false, known = true;
            for (const auto& [name, expr] : wanted) {
                std::vector<ExpressionError> errs;
                const auto usual = own.evaluate_number("{" + name + "}", {}, errs);
                const auto v = caller.evaluate_number(expr, doc.nodes[i].source, errs);
                if (!v) {
                    out.errors.push_back({ CompileError::Composition,
                        "instance `" +
                        std::get<InstanceAttrs>(doc.nodes[i].attrs).tag() +
                        "`: a repeat, a script or a mate in the part depends"
                        " on `" + name + "`, so its value must be a number"
                        " known when compiling; `" + expr + "` is not",
                        doc.nodes[i].source });
                    known = false;
                    continue;
                }
                values[name] = *v;
                key += "|" + name + "=" + format_double_canonical(*v, 17);
                differs = differs || !usual || std::abs(*v - *usual) >
                                         1e-12 * std::max(1.0, std::abs(*usual));
            }
            if (!known || !differs) {
                wanted_as_written.insert(def);
                continue;
            }

            copied.insert(def);
            const auto copy = copy_of(def, key, values);
            if (copy == NO_NODE) {
                if (!full) {
                    out.errors.push_back({ CompileError::Composition,
                        "too many variants of parts whose repeats or scripts"
                        " depend on the params passed to them (limit " +
                        std::to_string(kMaxCopies) + ", or the node budget);"
                        " pass fewer different values", doc.nodes[i].source });
                }
                full = true;
                continue;
            }
            auto& ia = std::get<InstanceAttrs>(doc.nodes[i].attrs);
            if (ia.authored_name.empty()) ia.authored_name = ia.ref_name;
            ia.ref_name = def_name(doc.nodes[copy]);
        }
        seen = end;
        wake();
        if (doc.nodes.size() != end || !woken.empty()) continue;
        // A def nothing uses is still checked, with its own values.
        for (const auto& [def, copy] : pristine) {
            if (!copied.count(def)) wanted_as_written.insert(def);
        }
        wake();
        if (woken.empty()) break;
    }
    // What is left has a copy for every use.
    for (const auto& [def, nodes] : aside) doc.defs.erase(def_name(doc.nodes[def]));
    scripts.finish();
    ids.close(out);
}

}  // namespace cadml::compile::detail
