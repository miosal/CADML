// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include "unrollers.hpp"

#include "expression_fields.hpp"
#include "subtree_ops.hpp"

#include <cadml/compile/bundler.hpp>
#include <cadml/expression.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace cadml::compile::detail {

namespace {

void push_error(std::vector<CompileError>& errors_out,
                 CompileError::Category cat,
                 std::string msg, SourceRange src) {
    errors_out.push_back({ cat, std::move(msg), src });
}

// Format a double for substitution into expression text.
// Normalises -0 → 0 so transforms like translate(-0, 0, 0) (which
// arise from `axis * iteration` with iteration == 0) round-trip
// cleanly. Locale-pinned via format_double_canonical so a
// de_DE host doesn't emit translate(0,5, ...) which would then
// fail to re-tokenize (the `,` is the argument separator).
std::string format_number(double v) {
    if (v == 0.0) v = 0.0;   // strips signed zero
    return cadml::format_double_canonical(v, 15);
}

// An evaluator that knows the params, for the bounds and counts. A param
// that cannot be worked out is left out: a bound that needs it says so.
ExpressionEvaluator make_evaluator(const std::vector<ParamDecl>& params) {
    ExpressionEvaluator e;
    for (const auto& p : params) {
        std::vector<ExpressionError> errs;
        if (const auto v = e.evaluate_number(p.value_expr, p.source, errs)) {
            e.set_param(p.name, *v);
        }
    }
    return e;
}

// A loop that has been unrolled, or refused, is gone with all it held:
// later passes must not read the loop variable's placeholders.
void retire(Document& doc, std::uint32_t loop_idx) {
    for (const auto idx : collect_subtree(doc, loop_idx)) doc.nodes[idx].dead = true;
}

// Charge the budget for `times` copies of `body`, before any is made. A
// loop inside it is charged again for its own copies when its turn comes.
// Returns why it does not fit, if so.
std::optional<std::string> charge_copies(const Document& doc,
                                          const std::vector<std::uint32_t>& body,
                                          std::uint64_t times,
                                          UnrollBudget& budget) {
    std::uint64_t nodes = 1;   // the <group> around each copy
    std::uint64_t text  = 0;
    for (const auto root : body) {
        for (const auto idx : collect_subtree(doc, root)) {
            ++nodes;
            for_each_expression(doc.nodes[idx],
                                [&](const std::string& s) { text += s.size(); });
        }
    }
    if (!budget.charge(times * nodes)) {
        return std::to_string(times) + " copies of " + std::to_string(nodes) +
               " elements go over the limit of " + std::to_string(budget.limit) +
               " elements for all loops of a file together; repeat fewer or"
               " simpler shapes";
    }
    if (!budget.charge_text(times * text)) {
        return std::to_string(times) + " copies of " + std::to_string(text) +
               " bytes of attributes go over the limit of " +
               std::to_string(kMaxUnrolledText) + " bytes for all loops of a"
               " file together; repeat fewer or simpler shapes";
    }
    return std::nullopt;
}

// The values of a <for>, separated by spaces. Those inside `{...}` do not
// separate, except as version 0.3 read them.
std::vector<std::string> split_values(std::string_view src, bool braces) {
    std::vector<std::string> out;
    std::string cur;
    bool inside = false;
    for (char ch : src) {
        if (braces && (ch == '{' || ch == '}')) inside = ch == '{';
        if (!inside && std::isspace(static_cast<unsigned char>(ch))) {
            if (!cur.empty()) { out.push_back(std::move(cur)); cur.clear(); }
        } else {
            cur.push_back(ch);
        }
    }
    if (!cur.empty()) out.push_back(std::move(cur));
    return out;
}

// Why `value` is not one value of a <for>: a number, a name or other word
// (`nw`, `+x`, `#f00`), or an expression in braces.
std::optional<std::string> value_problem(const std::string& value) {
    const auto first = value.find_first_not_of("+-.");
    const bool number = first != std::string::npos &&
                        std::isdigit(static_cast<unsigned char>(value[first]));
    if (number || value.find('{') != std::string::npos) {
        if (const auto problem = check_expression(value)) return problem->message;
    }
    if (value.front() == '{' && value.back() == '}') return std::nullopt;
    const bool word = std::all_of(value.begin(), value.end(), [&](const char& c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '-' ||
               c == '_' || c == '.' || c == '#' || (c == '+' && &c == &value[0]);
    });
    if (number ? parse_double_strict(value).has_value()
               : word) return std::nullopt;
    return "an expression needs braces, as in `{" + value + "}`";
}

// Why a bound or a count could not be worked out, to follow the message
// that says which.
std::string why_unresolved(const std::vector<ExpressionError>& errors) {
    std::string detail;
    bool call = false;
    for (const auto& e : errors) {
        detail += "; " + e.message;
        call = call || e.kind == ExpressionError::UnknownFunction;
    }
    if (call) {
        detail += ". A script cannot be called here: give its result to a"
                  " param, as in `param n = {f()}`, and use that";
    }
    return detail;
}

// The whole number a count or `steps` is, or nullopt with the reason
// reported. Before 0.4 a fraction was cut off without a word; a file of
// such a version keeps that count and is told.
std::optional<int> whole_count(double value, int most, const std::string& what,
                               SourceRange src, const Modules& modules,
                               Diagnostics out) {
    const auto said = "`" + cadml::format_double_canonical(value, 15) + "`";
    if (!std::isfinite(value) || value < 1.0 || value > static_cast<double>(most)) {
        out.errors.push_back({ CompileError::Composition,
            what + " is " + said + "; it must be a whole number from 1 to " +
            std::to_string(most), src });
        return std::nullopt;
    }
    const double nearest = std::round(value);
    if (std::abs(value - nearest) <= 1e-9) return static_cast<int>(nearest);
    const int cut = static_cast<int>(value);
    const bool kept = before_namespaces(modules, src.file);
    report_by_version(out, modules, src.file, CompileError::Composition,
        what + " is " + said + ", which is not a whole number" +
        (kept ? "; " + std::to_string(cut) + " is used" : ""), src);
    return kept ? std::optional<int>(cut) : std::nullopt;
}

// ─── Top-level head finder ──────────────────────────────────────────
//
// Top-level siblings (parent == NO_NODE) form a chain accessed via
// next_sibling, but there's no explicit head pointer in Document. To
// splice top-level changes, we synthesise a head pointer from the first
// node with parent == NO_NODE.

std::uint32_t find_top_level_head(const Document& doc) {
    for (std::uint32_t i = 0; i < doc.nodes.size(); ++i) {
        if (doc.nodes[i].parent == NO_NODE) return i;
    }
    return NO_NODE;
}

// Append to the chain of copies a <group> that holds a clone of `body`.
struct Chain { std::uint32_t first = NO_NODE, last = NO_NODE; };
std::uint32_t append_copy(Document& doc, Chain& chain,
                          const std::vector<std::uint32_t>& body,
                          std::uint32_t parent, GroupAttrs attrs,
                          SourceRange source, std::uint32_t iteration) {
    Node group;
    group.type      = NodeType::Group;
    group.parent    = parent;
    group.attrs     = std::move(attrs);
    group.source    = source;
    group.iteration = iteration;
    const auto idx = static_cast<std::uint32_t>(doc.nodes.size());
    doc.nodes.push_back(std::move(group));

    std::uint32_t last_child = NO_NODE;
    for (const auto child : body) {
        const auto clone = clone_subtree(doc, child, idx);
        (last_child == NO_NODE ? doc.nodes[idx].first_child
                               : doc.nodes[last_child].next_sibling) = clone;
        last_child = clone;
    }

    if (chain.first == NO_NODE) chain.first = idx;
    else                        doc.nodes[chain.last].next_sibling = idx;
    chain.last = idx;
    return idx;
}

// ─── <for> unroller ──────────────────────────────────────────────────

void unroll_one_for(Document& doc, std::uint32_t for_idx,
                     const std::vector<ParamDecl>& params,
                     const Modules& modules,
                     UnrollBudget& budget,
                     Diagnostics out) {
    auto& errors_out = out.errors;
    const auto for_attrs = std::get<ForAttrs>(doc.nodes[for_idx].attrs);
    const auto for_source = doc.nodes[for_idx].source;

    // Helper: emit error + mark the <for> dead so the outer find-loop
    // doesn't re-process it. Always called on error-return paths.
    auto fail = [&](std::string msg) {
        push_error(errors_out, CompileError::Composition, std::move(msg),
                    for_source);
        retire(doc, for_idx);
    };

    if (for_attrs.var.empty()) {
        fail("<for> requires a `var` attribute");
        return;
    }

    // Reject loop variables that shadow a frontmatter param. The
    // textual substitution would otherwise rewrite the param's name
    // inside any `{…}` expression in the loop body — silently
    // capturing it.
    for (const auto& p : params) {
        if (p.name == for_attrs.var) {
            fail("<for var=\"" + for_attrs.var +
                  "\"> shadows the param `" + p.name +
                  "` declared at line " + std::to_string(p.source.line) +
                  ". Rename either the loop variable or the param so the"
                  " substitution into the loop body is unambiguous.");
            return;
        }
    }

    // Determine iteration values.
    std::vector<std::string> values_str;   // textual form for substitution

    if (!for_attrs.values.empty()) {
        const bool old = before_namespaces(modules, for_source.file);
        const auto report = [&](const std::string& what) {
            report_by_version(out, modules, for_source.file,
                CompileError::Composition,
                "<for values>: " + what, for_source);
        };
        values_str = split_values(for_attrs.values, !old);
        if (values_str.empty()) {
            fail("<for var=\"" + for_attrs.var +
                  "\"> values list is empty");
            return;
        }
        if (values_str.size() > static_cast<std::size_t>(kMaxForSteps)) {
            fail("<for values> has " + std::to_string(values_str.size()) +
                 " values; the limit is " + std::to_string(kMaxForSteps));
            return;
        }
        if (old && values_str != split_values(for_attrs.values, true)) {
            report("the spaces inside `{...}` separate values here; from"
                   " version 0.4 they do not");
        }
        for (auto& value : values_str) {
            const auto problem = value_problem(value);
            if (!problem) continue;
            // Version 0.3 read as much of a number as it could: `1` of
            // `1,2,3`.
            const auto digit = value.find_first_not_of("+-.");
            const bool cut = old && digit != std::string::npos &&
                std::isdigit(static_cast<unsigned char>(value[digit]));
            const auto read = cut ? leading_expression(value, /*whole=*/true)
                                  : value;
            report("`" + value + "`: " + *problem +
                   ". Values are separated by spaces" +
                   (read != value ? "; `" + read + "` is used" : ""));
            if (!old) {
                retire(doc, for_idx);
                return;
            }
            value = read;
        }
    } else {
        // Uniform range form.
        if (for_attrs.from_expr.empty() || for_attrs.to_expr.empty() ||
            for_attrs.steps_expr.empty()) {
            fail("<for var=\"" + for_attrs.var +
                  "\"> requires either `values` or `from`+`to`+`steps`");
            return;
        }
        auto evaluator = make_evaluator(params);
        std::vector<ExpressionError> exprs;
        const auto from_opt  = evaluator.evaluate_number(for_attrs.from_expr,
                                                          for_source, exprs);
        const auto to_opt    = evaluator.evaluate_number(for_attrs.to_expr,
                                                          for_source, exprs);
        const auto steps_opt = evaluator.evaluate_number(for_attrs.steps_expr,
                                                          for_source, exprs);
        if (!from_opt || !to_opt || !steps_opt) {
            fail("<for> bounds must resolve at compile time" +
                 why_unresolved(exprs));
            return;
        }
        // Checked before the cast, which is undefined for a huge value.
        const auto count = whole_count(*steps_opt, kMaxForSteps, "<for steps>",
                                       for_source, modules, out);
        if (!count) {
            retire(doc, for_idx);
            return;
        }
        const int steps = *count;
        values_str.reserve(steps);
        if (steps == 1) {
            values_str.push_back(format_number(*from_opt));
        } else {
            for (int i = 0; i < steps; ++i) {
                const double t = static_cast<double>(i) /
                                  static_cast<double>(steps - 1);
                const double v = *from_opt + t * (*to_opt - *from_opt);
                values_str.push_back(format_number(v));
            }
        }
    }

    // Collect children of the <for> element.
    std::vector<std::uint32_t> body_children;
    for (std::uint32_t c = doc.nodes[for_idx].first_child;
         c != NO_NODE; c = doc.nodes[c].next_sibling) {
        body_children.push_back(c);
    }

    if (body_children.empty()) {
        // Empty body — just unlink the <for>; nothing to splice in.
        std::uint32_t synthetic_head = find_top_level_head(doc);
        std::uint32_t* head_ptr =
            (doc.nodes[for_idx].parent == NO_NODE) ? &synthetic_head : nullptr;
        unlink_from_parent(doc, for_idx, head_ptr);
        retire(doc, for_idx);
        return;
    }

    if (auto over = charge_copies(doc, body_children, values_str.size(), budget)) {
        fail("<for>: " + *over);
        return;
    }

    // Copies of the body take the place of the <for>.
    const auto parent_idx       = doc.nodes[for_idx].parent;
    const auto following_idx    = doc.nodes[for_idx].next_sibling;
    std::uint32_t synthetic_head = find_top_level_head(doc);
    std::uint32_t* head_ptr =
        (parent_idx == NO_NODE) ? &synthetic_head : nullptr;
    const auto anchor_idx = unlink_from_parent(doc, for_idx, head_ptr);

    Chain chain;
    for (std::size_t iter = 0; iter < values_str.size(); ++iter) {
        const auto wrapper_idx = append_copy(doc, chain, body_children,
            parent_idx, {}, for_source, static_cast<std::uint32_t>(iter));

        // Substitute the loop variable: an expression goes into a larger
        // one as a whole, but for the way version 0.3 read it.
        const auto& value = values_str[iter];
        std::string operand;
        if (value.front() == '{' && value.back() == '}' &&
            !before_namespaces(modules, for_source.file)) {
            operand = "(" + value.substr(1, value.size() - 2) + ")";
        }
        substitute_var_in_subtree(doc, wrapper_idx, for_attrs.var, value, operand);
    }

    splice_after(doc, parent_idx, head_ptr,
                  anchor_idx, chain.first, chain.last, following_idx);

    // Mark the original <for> as dead so the outer loop's next pass
    // doesn't find it again, and the serializer skips it.
    retire(doc, for_idx);
}

}  // namespace

void unroll_for_elements(Document& doc,
                          const ParamsByFile& scopes,
                          const Modules& modules,
                          UnrollBudget& budget,
                          Diagnostics out) {
    // Outermost first, so that an inner loop is bounded by the outer
    // variable. A node comes after its parent, and copies are appended,
    // so one pass in index order meets every loop after those around it.
    for (std::uint32_t i = 0; i < doc.nodes.size() && !budget.tripped; ++i) {
        if (doc.nodes[i].dead || doc.nodes[i].type != NodeType::For) continue;
        unroll_one_for(doc, i, params_for(scopes, doc.nodes[i].source.file),
                       modules, budget, out);
    }
}

// ─── <pattern> unroller ──────────────────────────────────────────────

namespace {

// The transform of one copy of a pattern, or nothing with the reason
// reported. `axis` has unit length.
std::string compute_pattern_transform(
    const PatternAttrs& pa,
    int iteration_index,
    int total_count,
    Vec3 axis,
    ExpressionEvaluator& evaluator,
    SourceRange src,
    std::vector<CompileError>& errors_out)
{
    std::vector<ExpressionError> exprs;
    if (pa.type == "linear") {
        const auto spacing_opt =
            evaluator.evaluate_number(pa.spacing_expr, src, exprs);
        if (!spacing_opt) {
            push_error(errors_out, CompileError::Composition,
                "<pattern type=\"linear\"> spacing must resolve at"
                " compile time" + why_unresolved(exprs), src);
            return {};
        }
        const double offset = (*spacing_opt) * iteration_index;
        return "translate(" + format_number(axis.x * offset) + ", " +
               format_number(axis.y * offset) + ", " +
               format_number(axis.z * offset) + ")";
    }
    if (pa.type == "circular") {
        const auto angle_opt =
            evaluator.evaluate_number(pa.angle_expr, src, exprs);
        if (!angle_opt) {
            push_error(errors_out, CompileError::Composition,
                "<pattern type=\"circular\"> angle must resolve at"
                " compile time" + why_unresolved(exprs), src);
            return {};
        }
        const double step = (*angle_opt) / static_cast<double>(total_count);
        return "rotate(" + format_number(step * iteration_index) + ", " +
               format_number(axis.x) + ", " + format_number(axis.y) + ", " +
               format_number(axis.z) + ")";
    }
    push_error(errors_out, CompileError::Composition,
        "<pattern type=\"" + pa.type + "\"> — type must be"
        " \"linear\" or \"circular\"", src);
    return {};
}

void unroll_one_pattern(Document& doc, std::uint32_t pat_idx,
                          const std::vector<ParamDecl>& params,
                          const Modules& modules,
                          UnrollBudget& budget,
                          Diagnostics out) {
    auto& errors_out = out.errors;
    const auto pat_attrs = std::get<PatternAttrs>(doc.nodes[pat_idx].attrs);
    const auto pat_source = doc.nodes[pat_idx].source;

    auto fail = [&](std::string msg) {
        push_error(errors_out, CompileError::Composition, std::move(msg),
                    pat_source);
        retire(doc, pat_idx);
    };

    auto evaluator = make_evaluator(params);
    std::vector<ExpressionError> exprs;
    const auto count_opt =
        evaluator.evaluate_number(pat_attrs.count_expr, pat_source, exprs);
    if (!count_opt) {
        fail("<pattern> count must resolve at compile time" +
             why_unresolved(exprs));
        return;
    }
    const auto whole = whole_count(*count_opt, kMaxPatternCount,
                                   "<pattern count>", pat_source, modules, out);
    if (!whole) {
        retire(doc, pat_idx);
        return;
    }
    const int count = *whole;

    // Collect children.
    std::vector<std::uint32_t> body_children;
    for (std::uint32_t c = doc.nodes[pat_idx].first_child;
         c != NO_NODE; c = doc.nodes[c].next_sibling) {
        body_children.push_back(c);
    }

    // The axis is a direction. Before 0.4 its length scaled the spacing; a
    // file of such a version keeps that and is told.
    auto axis = parse_axis_alias(pat_attrs.axis);
    if (!axis) axis = evaluator.evaluate_vector(pat_attrs.axis, pat_source, exprs);
    const double length = axis ? std::sqrt(axis->dot(*axis)) : 0;
    if (!(length > 0) || !std::isfinite(length)) {
        fail("<pattern axis=\"" + pat_attrs.axis + "\"> is not a direction;"
             " write an axis such as `+x` or three numbers such as `1 1 0`");
        return;
    }
    if (std::abs(length - 1) > 1e-9 && pat_attrs.type == "linear" &&
        before_namespaces(modules, pat_source.file)) {
        out.warnings.push_back({ CompileError::Composition,
            "<pattern axis=\"" + pat_attrs.axis + "\"> is " +
            format_number(length) + " long, so the copies are that many times"
            " `spacing` apart. Version 0.4 reads the axis as a direction only;"
            " to keep this, multiply `spacing` by " + format_number(length),
            pat_source });
    } else {
        axis = *axis * (1 / length);
    }

    if (auto over = charge_copies(doc, body_children,
                                  static_cast<std::uint64_t>(count), budget)) {
        fail("<pattern>: " + *over);
        return;
    }

    const auto parent_idx    = doc.nodes[pat_idx].parent;
    const auto following_idx = doc.nodes[pat_idx].next_sibling;
    std::uint32_t synthetic_head = find_top_level_head(doc);
    std::uint32_t* head_ptr =
        (parent_idx == NO_NODE) ? &synthetic_head : nullptr;
    const auto anchor_idx = unlink_from_parent(doc, pat_idx, head_ptr);

    if (body_children.empty()) {
        // Nothing to repeat — but still need to mark the <pattern> as
        // dead so the outer find-loop doesn't re-process it.
        retire(doc, pat_idx);
        return;
    }

    Chain chain;
    for (int iter = 0; iter < count; ++iter) {
        const auto transform_str = compute_pattern_transform(
            pat_attrs, iter, count, *axis, evaluator, pat_source, errors_out);
        if (transform_str.empty()) continue;

        GroupAttrs group;
        group.transform = transform_str;
        append_copy(doc, chain, body_children, parent_idx, std::move(group),
                    pat_source, static_cast<std::uint32_t>(iter));
    }

    splice_after(doc, parent_idx, head_ptr,
                  anchor_idx, chain.first, chain.last, following_idx);

    // Mark the original <pattern> as dead (same rationale as
    // unroll_one_for above).
    retire(doc, pat_idx);
}

}  // namespace

void unroll_pattern_elements(Document& doc,
                              const ParamsByFile& scopes,
                              const Modules& modules,
                              UnrollBudget& budget,
                              Diagnostics out) {
    for (std::uint32_t i = 0; i < doc.nodes.size() && !budget.tripped; ++i) {
        if (doc.nodes[i].dead || doc.nodes[i].type != NodeType::Pattern) continue;
        unroll_one_pattern(doc, i, params_for(scopes, doc.nodes[i].source.file),
                           modules, budget, out);
    }
}

void work_out_names(Document& doc, BodyScopes& bodies, const Modules& modules,
                    Diagnostics out) {
    for (std::uint32_t i = 0; i < doc.nodes.size(); ++i) {
        if (doc.nodes[i].dead) continue;
        for_each_name(doc.nodes[i], [&](std::string& name) {
            for (auto open = name.find('{'); open != std::string::npos;
                 open = name.find('{', open + 1)) {
                const auto close = name.find('}', open);
                if (close == std::string::npos) return;
                const auto block = name.substr(open, close - open + 1);
                std::vector<ExpressionError> errs;
                const auto source = doc.nodes[i].source;
                const auto v = bodies.around(i).evaluate_number(block, source, errs);
                if (v && std::abs(*v - std::round(*v)) <= 1e-9 &&
                    std::abs(*v) < 1e15) {
                    name.replace(open, block.size(), format_number(std::round(*v)));
                    continue;
                }
                report_by_version(out, modules, source.file,
                    CompileError::Composition,
                    "`" + name + "`: `" + block + "` in a name must be a whole"
                    " number" + (v ? ", and it is " + format_number(*v)
                                   : why_unresolved(errs)), source);
            }
        });
    }
}

}  // namespace cadml::compile::detail
