// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org
//
// Internal header: frontmatter params kept per source file.
//
// Imported files are merged into one node tree before lowering, but each
// file's frontmatter params stay private to it (spec §10.2.1). Every pass
// that needs a param value looks it up by the file the node came from.

#pragma once

#include <cadml/expression.hpp>
#include <cadml/types.hpp>

#include <algorithm>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace cadml::compile::detail {

using ParamsByFile = std::unordered_map<SourceFileId, std::vector<ParamDecl>>;

inline const std::vector<ParamDecl>& params_for(const ParamsByFile& scopes,
                                                 SourceFileId file) {
    static const std::vector<ParamDecl> kNone;
    const auto it = scopes.find(file);
    return it == scopes.end() ? kNone : it->second;
}

// True if the expression `expr` names the param `name`.
inline bool mentions(std::string_view expr, std::string_view name) {
    return expression_names(expr, name);
}

// The names of the <param>s `body` declares itself.
inline std::unordered_set<std::string> own_params(const Document& doc,
                                                   std::uint32_t body) {
    std::unordered_set<std::string> own;
    for (const auto& c : doc.children(body)) {
        if (c.dead || c.type != NodeType::Param) continue;
        const auto& pa = std::get<ParamAttrs>(c.attrs);
        if (!pa.from_file) own.insert(pa.name);
    }
    return own;
}

// What `body` sees of its file's params: those it does not declare itself.
// One that is derived from a param the body hides keeps its value in the
// file, since the body's param of that name is another one.
inline std::vector<ParamDecl> file_params_in(
    const Document& doc, std::uint32_t body,
    const std::vector<ParamDecl>& file_params) {
    const auto own = own_params(doc, body);
    const auto hides = [&](const ParamDecl& p) { return own.count(p.name) != 0; };
    if (std::none_of(file_params.begin(), file_params.end(), hides)) {
        return file_params;
    }
    std::vector<ParamDecl> out;
    ExpressionEvaluator in_file;
    for (const auto& p : file_params) {
        std::vector<ExpressionError> errs;
        const auto v = in_file.evaluate_number(p.value_expr, p.source, errs);
        if (v) in_file.set_param(p.name, *v);
        if (hides(p)) continue;
        out.push_back(p);
        const bool derived = std::any_of(own.begin(), own.end(),
            [&](const auto& name) { return mentions(p.value_expr, name); });
        if (v && derived) out.back().value_expr = format_double_canonical(*v, 17);
    }
    return out;
}

// The scope a <def>/<part>/<assembly> body evaluates in: its file's params,
// then its own <param> children. `overrides` take the place of defaults,
// so params derived from them follow.
inline ExpressionEvaluator scope_of(const Document& doc,
                                     std::uint32_t node_idx,
                                     const ParamsByFile& scopes,
                                     const std::unordered_map<std::string, double>&
                                         overrides = {}) {
    ExpressionEvaluator e;
    auto bind = [&](const std::string& name, const std::string& expr,
                    SourceRange src) {
        if (const auto o = overrides.find(name); o != overrides.end()) {
            e.set_param(name, o->second);
            return;
        }
        std::vector<ExpressionError> errs;
        if (auto v = e.evaluate_number(expr, src, errs)) e.set_param(name, *v);
    };
    for (const auto& p : file_params_in(
             doc, node_idx,
             params_for(scopes, doc.nodes[node_idx].source.file))) {
        bind(p.name, p.value_expr, p.source);
    }
    for (auto& child : doc.children(node_idx)) {
        if (child.dead || child.type != NodeType::Param) continue;
        const auto& pa = std::get<ParamAttrs>(child.attrs);
        bind(pa.name, pa.value_expr, child.source);
    }
    return e;
}

// scope_of() for the many nodes of a few bodies: each scope is built once.
class BodyScopes {
public:
    BodyScopes(const Document& doc, const ParamsByFile& scopes)
        : doc_(doc), scopes_(scopes) {}

    // The scope of the top-level body that holds `node`.
    ExpressionEvaluator& around(std::uint32_t node) {
        while (doc_.nodes[node].parent != NO_NODE) node = doc_.nodes[node].parent;
        auto it = cache_.find(node);
        if (it == cache_.end()) {
            it = cache_.emplace(node, scope_of(doc_, node, scopes_)).first;
        }
        return it->second;
    }

private:
    const Document&     doc_;
    const ParamsByFile& scopes_;
    std::unordered_map<std::uint32_t, ExpressionEvaluator> cache_;
};

// The file params that `def` does not declare itself. An instance in the
// same imported file passes them on, so that a value set on the part
// reaches the defs it draws.
inline std::vector<std::string> inherited_params(
    const Document& doc, std::uint32_t def,
    const std::vector<ParamDecl>& file_params) {
    const auto own = own_params(doc, def);
    std::vector<std::string> out;
    for (const auto& p : file_params) {
        if (!own.count(p.name)) out.push_back(p.name);
    }
    return out;
}

// True if a `{...}` block of `text` mentions `name`. Text outside braces
// is not an expression: the `h` of a path's `h 10` is no param.
inline bool reads(std::string_view text, std::string_view name) {
    for (auto open = text.find('{'); open != std::string_view::npos;
         open = text.find('{', open + 1)) {
        const auto close = text.find('}', open);
        if (mentions(text.substr(open, close - open), name)) return true;
        if (close == std::string_view::npos) break;
    }
    return false;
}

}  // namespace cadml::compile::detail
