// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include "namespaces.hpp"

#include "expression_fields.hpp"
#include "subtree_ops.hpp"

#include <cadml/compile/bundler.hpp>
#include <cadml/expression.hpp>
#include <cadml/text.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <deque>
#include <map>
#include <set>
#include <string_view>
#include <unordered_set>

namespace cadml::compile::detail {

namespace {

void push(std::vector<CompileError>& out, CompileError::Category cat,
          std::string msg, SourceRange src) {
    CompileError ce;
    ce.category = cat;
    ce.message  = std::move(msg);
    ce.source   = src;
    out.push_back(std::move(ce));
}

// The last import wins, as it did when two could share a name.
const ImportEdge* find_import(const Module& m, std::string_view alias) {
    for (auto e = m.imports.rbegin(); e != m.imports.rend(); ++e) {
        if (!e->is_lua && e->alias == alias) return &*e;
    }
    return nullptr;
}

std::string file_name(const Document& doc, SourceFileId file) {
    // The bundler puts in the name of the entry file at the end.
    if (file == 0) return "the entry file";
    return file < doc.source_files.size() ? doc.source_files[file].path
                                          : std::string("this file");
}

std::string number(double v) { return format_double_canonical(v, 15); }

}  // namespace

bool report_by_version(Diagnostics out, const Modules& modules,
                       SourceFileId file, CompileError::Category category,
                       std::string message, SourceRange source) {
    const bool old = before_namespaces(modules, file);
    if (old) message += "; this is an error from version 0.4";
    push(old ? out.warnings : out.errors, category, std::move(message), source);
    return !old;
}

NameLookup look_up(const Modules& modules, SourceFileId file,
                    const std::string& ref) {
    NameLookup out;
    const auto it = modules.find(file);
    if (it == modules.end()) return out;
    const Module& m = it->second;
    const bool old = m.version < kSpecV04;

    const auto dot   = ref.find('.');
    const auto alias = ref.substr(0, dot);
    const auto* edge = find_import(m, alias);

    // A whole-name match comes first: a flat .fcadml has dotted def names.
    // Before 0.4 an import hid a def of the same name.
    const bool hidden = old && edge && dot == std::string::npos;
    if (const auto d = m.defs.find(ref); d != m.defs.end() && !hidden) {
        out.node = d->second;
        return out;
    }
    if (!edge) {
        auto names = builtin_names(m.version);
        for (const auto& e : m.imports) if (!e.is_lua) names.push_back(e.alias);
        for (const auto& d : m.defs) names.push_back(d.first);
        std::sort(names.begin(), names.end());
        const auto closest = nearest_name(ref, names);
        out.problem = "`<" + ref + "/>` is not defined in this file: it is not"
                      " a built-in element, an import or a local <def>" +
            (closest.empty() ? "" : ". Did you mean `<" + std::string(closest) +
                                    ">`?");
        // 0.3 kept one table of names, with the entry file's unqualified.
        if (old && file != 0) {
            if (const auto entry = look_up(modules, 0, ref);
                entry.node != NO_NODE) {
                out.node = entry.node;
                out.problem = "`<" + ref + "/>` is defined by the entry file,"
                              " not by this one; import it here";
            }
        }
        return out;
    }
    if (edge->file == NO_FILE || !modules.count(edge->file)) {
        out.reported = true;
        return out;
    }
    const Module& target = modules.at(edge->file);

    if (dot == std::string::npos) {
        if (target.exports.size() == 1) {
            out.node = target.exports.front().second;
            return out;
        }
        out.problem = "`<" + ref + "/>` is ambiguous: the imported file holds"
                      " several parts. Pick one:";
        for (const auto& [name, node] : target.exports) {
            (void)node;
            out.problem += " `<" + alias + "." + name + "/>`";
        }
        if (old && !target.exports.empty()) {
            out.node = target.exports.back().second;
            out.problem += " (the last is used)";
        }
        return out;
    }

    const auto member = ref.substr(dot + 1);
    for (const auto& [name, node] : target.exports) {
        if (name == member) { out.node = node; return out; }
    }
    // A <def> of the imported file, or before 0.4 anything it can name.
    const auto inner = look_up(modules, edge->file, member);
    if (inner.node == NO_NODE || (!old && !target.defs.count(member))) {
        out.problem = "`<" + ref + "/>`: the file imported as `" + alias +
                      "` has no part named `" + member + "`";
        return out;
    }
    out.problem = "`<" + ref + "/>` reaches a <def> that is private to the"
                  " imported file; make it a <part> there to share it";
    if (old) out.node = inner.node;
    return out;
}

void check_duplicate_names(const Document& doc, const Modules& modules,
                            Diagnostics out) {
    std::vector<SourceFileId> files;
    for (const auto& kv : modules) files.push_back(kv.first);
    std::sort(files.begin(), files.end());
    for (const auto file : files) {
        const Module& m = modules.at(file);
        std::unordered_map<std::string, SourceRange> seen;
        for (const auto& e : m.imports) {
            const auto [prev, fresh] = seen.emplace(e.alias, e.source);
            if (!fresh) {
                report_by_version(out, modules, file, CompileError::Vocabulary,
                     "import name `" + e.alias + "` is already used by the"
                     " import on line " + std::to_string(prev->second.line) +
                     "; give one of them another name with `as`", e.source);
            } else if (const auto d = m.defs.find(e.alias); d != m.defs.end()) {
                const auto src = doc.nodes[d->second].source;
                report_by_version(out, modules, file, CompileError::Vocabulary,
                     "<def name=\"" + e.alias + "\"> has the same name as the"
                     " import on line " + std::to_string(e.source.line) +
                     "; rename one of them", src);
            }
        }
    }
}

namespace {

// An instance outside an <assembly> has no place for children.
void check_holds_nothing(const Document& doc, std::uint32_t inst,
                         const Modules& modules, Diagnostics out) {
    if (doc.nodes[inst].first_child == NO_NODE) return;
    for (auto up = doc.nodes[inst].parent; up != NO_NODE; up = doc.nodes[up].parent) {
        if (doc.nodes[up].type == NodeType::Assembly) return;
    }
    for (const auto& c : doc.children(inst)) {
        if (c.dead) continue;
        const auto tag = c.type == NodeType::Instance
            ? std::string_view(std::get<InstanceAttrs>(c.attrs).ref_name)
            : builtin_name_from_node_type(c.type);
        report_by_version(out, modules, module_of(modules, c), CompileError::Schema,
            "<" + std::string(tag) + "> is written inside the instance <" +
            std::get<InstanceAttrs>(doc.nodes[inst].attrs).ref_name + "> and is"
            " not drawn: outside an <assembly> an instance holds nothing."
            " Write it beside the instance", c.source);
    }
}

}  // namespace

void resolve_names(Document& doc, const Modules& modules, Diagnostics out) {
    // Resolve instances first, while names are still each file's own.
    std::vector<std::pair<std::uint32_t, std::uint32_t>> targets;  // inst → def
    for (std::uint32_t i = 0; i < doc.nodes.size(); ++i) {
        auto& n = doc.nodes[i];
        if (n.dead || n.type != NodeType::Instance) continue;
        const auto& ref = std::get<InstanceAttrs>(n.attrs).ref_name;
        const auto file = module_of(modules, n);
        const auto hit = look_up(modules, file, ref);
        if (hit.reported) continue;
        if (!hit.problem.empty()) {
            report_by_version(out, modules, file, CompileError::Vocabulary,
                              hit.problem, n.source);
        }
        if (hit.node != NO_NODE) {
            targets.emplace_back(i, hit.node);
            check_holds_nothing(doc, i, modules, out);
        } else if (before_namespaces(modules, file) && n.parent != NO_NODE &&
                   doc.nodes[n.parent].type != NodeType::Assembly) {
            // 0.3 drew nothing for a name it could not find.
            unlink_from_parent(doc, i);
            doc.nodes[i].dead = true;
        }
    }

    // Name defs breadth-first from the entry, so a def is known by its
    // shortest route: `bolt`, or `arm.bolt` for one only the arm imports.
    // A file reached by several routes is still one def.
    std::unordered_map<std::string, std::uint32_t> names;
    auto assign = [&](std::uint32_t node, const std::string& wanted) {
        auto name = wanted;
        for (int k = 2; names.count(name); ++k) {
            name = wanted + "-" + std::to_string(k);
        }
        names.emplace(name, node);
        def_name(doc.nodes[node]) = name;
    };
    auto assign_defs = [&](const Module& m, const std::string& prefix) {
        std::vector<std::pair<std::uint32_t, std::string>> sorted;
        for (const auto& [name, node] : m.defs) sorted.emplace_back(node, name);
        std::sort(sorted.begin(), sorted.end());
        for (const auto& [node, name] : sorted) assign(node, prefix + name);
    };

    std::deque<std::pair<SourceFileId, std::string>> queue;
    std::unordered_set<SourceFileId> done{ 0 };
    if (modules.count(0)) {
        assign_defs(modules.at(0), "");
        queue.emplace_back(0, "");
    }
    while (!queue.empty()) {
        const auto [file, prefix] = queue.front();
        queue.pop_front();
        for (const auto& e : modules.at(file).imports) {
            if (e.is_lua || !modules.count(e.file)) continue;
            if (!done.insert(e.file).second) continue;
            const Module& m = modules.at(e.file);
            const auto own = prefix + e.alias;
            for (const auto& [name, node] : m.exports) {
                assign(node, m.exports.size() == 1 ? own : own + "." + name);
            }
            assign_defs(m, own + ".");
            queue.emplace_back(e.file, own + ".");
        }
    }

    for (const auto& [inst, def] : targets) {
        auto& ia = std::get<InstanceAttrs>(doc.nodes[inst].attrs);
        const auto& name = def_name(doc.nodes[def]);
        if (name == ia.ref_name) continue;
        ia.authored_name = ia.ref_name;
        ia.ref_name = name;
    }
    doc.defs = std::move(names);
}

namespace {

// Before files were namespaces, an imported file read the importer's param
// of the same name in some places only: any `{...}` with a bracket, bodies
// of its local defs, and repeat counts. True if `param` was used in one.
bool importer_could_replace(const Document& doc, const Module& m,
                            const std::vector<ParamDecl>& params,
                            SourceFileId file, const std::string& param) {
    std::vector<std::string> names{ param };   // and what is derived from it
    auto uses = [&](std::string_view expr) {
        return std::any_of(names.begin(), names.end(), [&](const auto& name) {
            return mentions(expr, name);
        });
    };
    for (const auto& p : params) {
        if (p.name == param || !uses(p.value_expr)) continue;
        if (p.value_expr.find('(') != std::string::npos) return true;
        names.push_back(p.name);
    }
    // Scripts read the entry file's params too, by either spelling.
    for (const auto& script : m.scripts) {
        const auto& lua = std::get<ScriptAttrs>(script.attrs).source;
        auto snake = param;
        std::replace(snake.begin(), snake.end(), '-', '_');
        auto word = [](char c) {
            return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
        };
        for (auto at = lua.find(snake); at != std::string::npos;
             at = lua.find(snake, at + 1)) {
            const auto end = at + snake.size();
            if ((at == 0 || !word(lua[at - 1])) &&
                (end == lua.size() || !word(lua[end]))) return true;
        }
        if (lua.find("\"" + param + "\"") != std::string::npos) return true;
    }
    std::unordered_set<std::uint32_t> exported;
    for (const auto& ex : m.exports) exported.insert(ex.second);

    for (std::uint32_t i = 0; i < doc.nodes.size(); ++i) {
        const auto& n = doc.nodes[i];
        if (n.dead || n.source.file != file || n.type == NodeType::Param) continue;
        if (n.type == NodeType::For) {
            const auto& a = std::get<ForAttrs>(n.attrs);
            if (uses(a.from_expr) || uses(a.to_expr) || uses(a.steps_expr)) return true;
        }
        if (n.type == NodeType::Pattern &&
            uses(std::get<PatternAttrs>(n.attrs).count_expr)) return true;

        auto root = i;
        while (doc.nodes[root].parent != NO_NODE) root = doc.nodes[root].parent;
        const bool in_local_def = !exported.count(root);
        bool found = false;
        auto check = [&](const std::string& s) {
            for (auto open = s.find('{'); open != std::string::npos;
                 open = s.find('{', open + 1)) {
                const auto block = std::string_view(s).substr(
                    open, s.find('}', open) - open);
                if ((in_local_def || block.find('(') != std::string_view::npos) &&
                    uses(block)) found = true;
            }
        };
        for_each_expression(n, check);
        if (found) return true;
    }
    return false;
}

}  // namespace

void borrow_entry_params(const Document& doc, const Modules& modules,
                          ParamsByFile& scopes,
                          std::vector<CompileError>& warnings) {
    const auto entry = params_for(scopes, 0);   // a copy: scopes grows below
    if (entry.empty()) return;

    // Per file from before 0.4, the entry params it does not declare.
    std::unordered_map<SourceFileId, std::vector<const ParamDecl*>> missing;
    std::map<SourceFileId, std::set<std::string>> wanted;
    for (const auto& [file, m] : modules) {
        if (file == 0 || m.version >= kSpecV04) continue;
        const auto& own = params_for(scopes, file);
        for (const auto& p : entry) {
            const bool declared = std::any_of(own.begin(), own.end(),
                [&](const auto& o) { return o.name == p.name; });
            if (!declared) missing[file].push_back(&p);
        }
    }
    if (missing.empty()) return;

    // A <for> variable or the body's own <param> of that name comes first.
    auto shadowed = [&](std::uint32_t node, const std::string& name) {
        for (auto up = node; up != NO_NODE; up = doc.nodes[up].parent) {
            const auto& n = doc.nodes[up];
            if (n.type == NodeType::For &&
                std::get<ForAttrs>(n.attrs).var == name) return true;
            if (n.parent != NO_NODE) continue;
            for (const auto& c : doc.children(up)) {
                if (c.type == NodeType::Param &&
                    std::get<ParamAttrs>(c.attrs).name == name) return true;
            }
        }
        return false;
    };
    for (std::uint32_t i = 0; i < doc.nodes.size(); ++i) {
        const auto& n = doc.nodes[i];
        const auto m = missing.find(n.source.file);
        if (n.dead || m == missing.end()) continue;
        for_each_expression(n, [&](const std::string& s) {
            for (const auto* p : m->second) {
                if (!reads(s, p->name) || shadowed(i, p->name)) continue;
                if (!wanted[n.source.file].insert(p->name).second) continue;
                push(warnings, CompileError::Vocabulary,
                     "`" + p->name + "` is a param of the entry file, not of"
                     " this one, and its value there is used. Declare it"
                     " here or pass it on the instance; this is an error"
                     " from version 0.4", n.source);
            }
        });
    }
    for (auto& [file, names] : wanted) {
        std::vector<ParamDecl> all;
        // What a borrowed param is derived from comes along, in order.
        for (auto p = entry.rbegin(); p != entry.rend(); ++p) {
            if (!names.count(p->name)) continue;
            for (const auto* q : missing.at(file)) {
                if (reads(p->value_expr, q->name)) names.insert(q->name);
            }
        }
        for (const auto& p : entry) {
            if (names.count(p.name)) all.push_back(p);
        }
        const auto& own = params_for(scopes, file);
        all.insert(all.end(), own.begin(), own.end());
        scopes[file] = std::move(all);
    }
}

void for_each_use(const Document& doc, const ParamsByFile& scopes,
                  const VisitUse& visit, const VisitUse& visit_body) {
    using Values = std::unordered_map<std::string, double>;
    // Bodies times the value sets they are given: bounded, so that a
    // document cannot make this walk longer than drawing it.
    constexpr std::size_t kMostUses = 100'000;
    std::vector<std::pair<std::uint32_t, Values>> todo;
    std::set<std::string> seen;
    auto add = [&](std::uint32_t body, Values values) {
        std::string key = std::to_string(body);
        for (const auto& [name, v] : std::map<std::string, double>(
                 values.begin(), values.end())) {
            key += "|" + name + "=" + format_double_canonical(v, 17);
        }
        if (seen.size() < kMostUses && seen.insert(std::move(key)).second) {
            todo.emplace_back(body, std::move(values));
        }
    };
    for (std::uint32_t i = 0; i < doc.nodes.size(); ++i) {
        const auto& n = doc.nodes[i];
        if (!n.dead && n.parent == NO_NODE && n.source.file == 0 &&
            (n.type == NodeType::Part || n.type == NodeType::Assembly)) {
            add(i, {});
        }
    }
    while (!todo.empty()) {
        const auto [body, values] = std::move(todo.back());
        todo.pop_back();
        auto scope = scope_of(doc, body, scopes, values);
        if (visit_body) visit_body(body, scope);
        for (const auto i : collect_subtree(doc, body)) {
            const auto& n = doc.nodes[i];
            if (n.dead || n.type != NodeType::Instance) continue;
            if (visit) visit(i, scope);
            const auto& ia = std::get<InstanceAttrs>(n.attrs);
            const auto def = doc.defs.find(ia.ref_name);
            if (def == doc.defs.end()) continue;
            Values passed;
            for (const auto& [name, expr] : ia.param_overrides) {
                std::vector<ExpressionError> errs;
                if (const auto v = scope.evaluate_number(expr, n.source, errs)) {
                    passed[name] = *v;
                }
            }
            add(def->second, std::move(passed));
        }
    }
}

void warn_changed_values(const Document& doc, const Modules& modules,
                          const ParamsByFile& scopes,
                          std::vector<CompileError>& warnings) {
    // What an instance in a file from before 0.4 draws is compared.
    if (std::none_of(modules.begin(), modules.end(), [&](const auto& kv) {
            return kv.second.version < kSpecV04; })) return;

    using Values = std::unordered_map<std::string, double>;
    std::unordered_map<SourceFileId, Values> cache;
    auto values = [&](SourceFileId file) -> const Values& {
        const auto [it, fresh] = cache.try_emplace(file);
        if (!fresh) return it->second;
        ExpressionEvaluator e;
        for (const auto& p : params_for(scopes, file)) {
            std::vector<ExpressionError> errs;
            if (const auto v = e.evaluate_number(p.value_expr, p.source, errs)) {
                e.set_param(p.name, *v);
                it->second[p.name] = *v;
            }
        }
        return it->second;
    };
    auto value_of = [](ExpressionEvaluator& e, const std::string& name) {
        std::vector<ExpressionError> errs;
        return e.evaluate_number("{" + name + "}", {}, errs);
    };
    auto differ = [](std::optional<double> a, std::optional<double> b) {
        return !a || !b || std::abs(*a - *b) > 1e-9 * std::max(1.0, std::abs(*a));
    };
    auto text = [](std::optional<double> v) {
        return v ? number(*v) : std::string("unknown");
    };

    std::set<std::pair<std::uint32_t, std::string>> told;
    std::map<std::pair<SourceFileId, std::string>, bool> replaced;

    // With the values each instance is really given: a def may pass on what
    // it was passed.
    for_each_use(doc, scopes, [&](std::uint32_t i, ExpressionEvaluator& caller) {
        const auto& n = doc.nodes[i];
        const auto& ia = std::get<InstanceAttrs>(n.attrs);
        const auto found = doc.defs.find(ia.ref_name);
        if (found == doc.defs.end()) return;
        const auto def   = found->second;
        const auto here  = module_of(modules, n);
        const auto there = module_of(modules, doc.nodes[def]);
        if (!before_namespaces(modules, here)) return;

        Values passed;
        for (const auto& [name, expr] : ia.param_overrides) {
            std::vector<ExpressionError> errs;
            if (const auto v = caller.evaluate_number(expr, n.source, errs)) {
                passed[name] = *v;
            }
        }

        // The imported file's own value, where 0.3 used the entry file's.
        if (there != 0 && here != there && before_namespaces(modules, 0)) {
            const auto& params = params_for(scopes, there);
            for (const auto& p : params) {
                const auto was = values(0).find(p.name);
                if (was == values(0).end()) continue;
                std::optional<double> now;
                if (ia.param_overrides.count(p.name)) {
                    if (passed.count(p.name)) now = passed.at(p.name);
                } else if (values(there).count(p.name)) {
                    now = values(there).at(p.name);
                }
                if (!differ(now, was->second)) continue;
                const auto [use, fresh] = replaced.try_emplace({ there, p.name });
                if (fresh) {
                    use->second = importer_could_replace(
                        doc, modules.at(there), params, there, p.name);
                }
                if (!use->second || !told.emplace(there, p.name).second) continue;
                push(warnings, CompileError::Vocabulary,
                     "`" + p.name + "` is " + text(now) + " in this part and " +
                     number(was->second) + " in the entry file. Version 0.3"
                     " used the entry file's value for some of the part; " +
                     file_name(doc, there) + " now reads its own. To keep the"
                     " old size, write " + p.name + "=\"" +
                     number(was->second) + "\" on the instance", n.source);
            }
        }

        // Params derived from one the instance sets: 0.3 left them alone.
        if (passed.empty()) return;
        auto before = scope_of(doc, def, scopes);
        auto after  = scope_of(doc, def, scopes, passed);
        std::vector<std::string> names;
        for (const auto& p : params_for(scopes, doc.nodes[def].source.file)) {
            names.push_back(p.name);
        }
        for (const auto& c : doc.children(def)) {
            if (c.type != NodeType::Param) continue;
            names.push_back(std::get<ParamAttrs>(c.attrs).name);
        }
        for (const auto& name : names) {
            if (ia.param_overrides.count(name)) continue;
            const auto was = value_of(before, name);
            const auto now = value_of(after, name);
            if (!was || !now || !differ(was, now)) continue;
            if (!told.emplace(def, name).second) continue;
            // Something in the def's file has to read it.
            const bool read = std::any_of(doc.nodes.begin(), doc.nodes.end(),
                [&](const Node& o) {
                    bool hit = false;
                    if (o.dead || o.source.file != doc.nodes[def].source.file ||
                        (o.type == NodeType::Param &&
                         std::get<ParamAttrs>(o.attrs).name == name)) return hit;
                    for_each_expression(o, [&](const std::string& s) {
                        hit = hit || reads(s, name);
                    });
                    return hit;
                });
            if (!read) continue;
            push(warnings, CompileError::Vocabulary,
                 "`" + name + "` is derived from a param this instance sets and"
                 " now follows it: " + number(*now) + ", where version 0.3"
                 " kept " + number(*was) + ". To keep the old size, write " +
                 name + "=\"" + number(*was) + "\" on the instance", n.source);
        }
    });
}

void scale_imports(Document& doc, const Modules& modules,
                    std::vector<CompileError>& warnings) {
    std::set<std::pair<SourceFileId, SourceFileId>> told;
    const auto count = static_cast<std::uint32_t>(doc.nodes.size());
    for (std::uint32_t i = 0; i < count; ++i) {
        if (doc.nodes[i].dead || doc.nodes[i].type != NodeType::Instance) continue;
        const auto found = doc.defs.find(
            std::get<InstanceAttrs>(doc.nodes[i].attrs).ref_name);
        if (found == doc.defs.end()) continue;
        const auto into = module_of(modules, doc.nodes[i]);
        const auto from = module_of(modules, doc.nodes[found->second]);
        if (from == into || !modules.count(from)) continue;

        const double scale = import_scale(modules, from, into);
        const double would = modules.at(from).mm_per_unit /
                             modules.at(into).mm_per_unit;
        if (std::abs(would - 1) <= 1e-12) continue;
        // One warning for each pair of files where 0.3 and 0.4 differ.
        const bool told_already = !told.emplace(from, into).second;
        if (before_namespaces(modules, 0)) {
            if (!told_already) {
                push(warnings, CompileError::Import,
                     file_name(doc, from) + " uses other units than the file"
                     " that draws it here, and is drawn unscaled: " +
                     number(1 / would) + " times its real size. Version 0.4"
                     " scales it", doc.nodes[i].source);
            }
            continue;
        }
        if ((before_namespaces(modules, into) || before_namespaces(modules, from)) &&
            !told_already) {
            push(warnings, CompileError::Import,
                 file_name(doc, from) + " uses other units than " +
                 file_name(doc, into) + ", which draws it here, and one of them"
                 " is from before version 0.4. The entry file is 0.4, so the"
                 " part is drawn at its real size: " + number(would) + " times what"
                 " version 0.3 drew", doc.nodes[i].source);
        }

        // The instance becomes a scaling <group> around itself.
        Node inner = doc.nodes[i];
        inner.parent = i;
        inner.next_sibling = NO_NODE;
        GroupAttrs group;
        group.transform = "scale(" + number(scale) + ", " + number(scale) +
                          ", " + number(scale) + ")";
        doc.nodes[i].type  = NodeType::Group;
        doc.nodes[i].attrs = group;
        doc.nodes[i].first_child = static_cast<std::uint32_t>(doc.nodes.size());
        doc.nodes.push_back(std::move(inner));
    }
}

void check_undefined_params(const Document& doc, const Modules& modules,
                             Diagnostics out) {
    constexpr std::string_view kUndefined = "undefined identifier: ";
    std::set<std::pair<SourceFileId, std::string>> told;
    for (std::uint32_t root = 0; root < doc.nodes.size(); ++root) {
        const auto& r = doc.nodes[root];
        if (r.dead || r.parent != NO_NODE) continue;
        if (r.type != NodeType::Part && r.type != NodeType::Def) continue;
        const auto file = module_of(modules, r);

        // Where each of the body's params is declared, to spot one used
        // before its line.
        std::unordered_map<std::string, SourceRange> declared;
        for (const auto& c : doc.children(root)) {
            if (c.dead || c.type != NodeType::Param) continue;
            declared.emplace(std::get<ParamAttrs>(c.attrs).name, c.source);
        }

        // `w-2` where there is a `w`: the parser has said what to write.
        auto reads_as_minus = [&](const std::string& name) {
            for (auto at = name.find('-'); at != std::string::npos;
                 at = name.find('-', at + 1)) {
                if (declared.count(name.substr(0, at))) return true;
            }
            return false;
        };

        ExpressionEvaluator e;
        auto check = [&](const std::string& s, SourceRange src) {
            for (auto open = s.find('{'); open != std::string::npos;
                 open = s.find('{', open + 1)) {
                const auto close = s.find('}', open);
                if (close == std::string::npos) return;
                std::vector<ExpressionError> errs;
                (void)e.evaluate_string(
                    std::string_view(s).substr(open, close - open + 1), src, errs);
                for (const auto& err : errs) {
                    const auto at = err.message.find(kUndefined);
                    if (at == std::string::npos) continue;
                    const auto name = err.message.substr(at + kUndefined.size());
                    if (reads_as_minus(name)) continue;
                    if (!told.emplace(file, name).second) continue;
                    if (const auto later = declared.find(name);
                        later != declared.end()) {
                        report_by_version(out, modules, file,
                            CompileError::Vocabulary,
                            "param `" + name + "` is used here but declared"
                            " later, on line " +
                            std::to_string(later->second.line) +
                            "; declare it first", src);
                        continue;
                    }
                    const auto where = src.file == 0 ? std::string("this file")
                                                     : file_name(doc, src.file);
                    // `{bolt.len}`: reading another file's param.
                    const auto fix = name.find('.') == std::string::npos
                        ? "; add `param " + name + "` there"
                        : std::string{};
                    report_by_version(out, modules, file,
                         CompileError::Vocabulary,
                         "`" + name + "` is not defined in " + where +
                         ". A file sees only its own params" + fix, src);
                }
            }
        };

        for (const auto& c : doc.children(root)) {
            if (c.dead || c.type != NodeType::Param) continue;
            const auto& pa = std::get<ParamAttrs>(c.attrs);
            // A default may be written without the braces.
            const bool bare = pa.value_expr.find('{') == std::string::npos;
            check(bare ? "{" + pa.value_expr + "}" : pa.value_expr, c.source);
            std::vector<ExpressionError> errs;
            // Any value will do: only the name matters here.
            e.set_param(pa.name,
                        e.evaluate_number(pa.value_expr, c.source, errs).value_or(1));
        }
        std::vector<std::uint32_t> todo{ root };
        while (!todo.empty()) {
            const auto at = todo.back();
            todo.pop_back();
            for (const auto& c : doc.children(at)) {
                if (c.dead || c.type == NodeType::Param) continue;
                for_each_expression(c, [&](const std::string& s) {
                    check(s, c.source);
                });
                todo.push_back(static_cast<std::uint32_t>(&c - doc.nodes.data()));
            }
        }
    }
}

}  // namespace cadml::compile::detail
