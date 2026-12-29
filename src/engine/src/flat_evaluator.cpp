// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/engine/flat_evaluator.hpp>

#include "flat_geometry.hpp"
#include "flat_modifier_tolerances.hpp"
#include "flat_mesh_cache_internal.hpp"
#include "flat_stl_import.hpp"

#include <cadml/base64.hpp>
#include <cadml/constants.hpp>
#include <cadml/expression.hpp>
#include <cadml/selector.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <functional>
#include <map>
#include <new>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <variant>
#include <vector>

// Keeps a function's locals off the stack of the recursion that calls it.
#if defined(_MSC_VER)
#define CADML_NOINLINE __declspec(noinline)
#else
#define CADML_NOINLINE __attribute__((noinline))
#endif

namespace cadml::engine {

namespace {

// Text from the document as it appears in a diagnostic: long text is cut,
// so that a message stays a line and a repeated one stays small.
std::string shown(std::string_view text) {
    if (text.size() <= kMaxQuotedChars) return std::string(text);
    std::size_t cut = kMaxQuotedChars;
    // Not in the middle of a UTF-8 character.
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) {
        --cut;
    }
    return std::string(text.substr(0, cut)) + "...";
}

std::string number(double v) {
    return std::isfinite(v) ? format_double_canonical(v, 6)
                            : std::string("not a finite number");
}

// `height="{h}"` (-5): an attribute as written, and its value when that
// is not what is written.
std::string attribute(std::string_view name, std::string_view expr,
                      double value) {
    std::string text = "`" + std::string(name) + "=\"" + shown(expr) + "\"`";
    if (parse_double_strict(expr) != std::optional<double>(value)) {
        text += " (" + number(value) + ")";
    }
    return text;
}

// Division and modulo by zero are errors in every spec version. The text
// is that of src/cadml/src/expression.cpp.
bool always_an_error(const std::string& message) {
    return message.find("division by zero in expression") != std::string::npos ||
           message.find("modulo by zero in expression") != std::string::npos;
}

// The version of the file `source` is in: what that file declares decides
// whether a diagnostic there is an error.
SpecVersion version_at(const Document& doc, SourceRange source) {
    for (const auto& file : doc.source_files) {
        if (file.id == source.file && !file.version.empty()) {
            return spec_version_from_string(file.version);
        }
    }
    return spec_version_from_string(doc.meta.version);
}

// The diagnostics of one evaluation, each different one once. The first
// kMaxDiagnostics are kept and the rest counted, so that a loop over one
// mistake cannot fill the memory or the screen.
//
// The evaluator reports everything as it finds it. What is an error is
// decided here: division and modulo by zero everywhere, and anything not
// advisory in a file that declares 0.4 or later.
class Diagnostics {
public:
    explicit Diagnostics(const Document& doc) : doc_(doc) {}

    void push_back(FlatEvalError d) {
        // The evaluator visits some expressions more than once.
        std::string key = std::to_string(d.source.file) + ':' +
            std::to_string(d.source.line) + ':' +
            std::to_string(d.source.column) + ':' + d.message;
        bool error = always_an_error(d.message) ||
            (!d.advisory && !(version_at(doc_, d.source) < kSpecV04));
        ++reports_;
        errors_ += error;
        if (!seen_.insert(std::move(key)).second) return;
        if (kept_.size() < kMaxDiagnostics) {
            kept_.push_back(std::move(d));
            is_error_.push_back(error);
            return;
        }
        // An error must not go uncounted among warnings.
        if (error && !is_error_.back()) {
            std::swap(d, kept_.back());
            is_error_.back() = true;
            error = false;
        }
        ++dropped_;
        dropped_error_ = dropped_error_ || error;
        dropped_advisory_ = dropped_advisory_ && d.advisory;
    }

    // How often something was reported, and how often it was an error. A
    // repeated report counts: the second copy of a broken def is as broken
    // as the first.
    std::size_t reports() const { return reports_; }
    std::size_t errors() const { return errors_; }

    // Hand the diagnostics over, once, ending with a count of those not
    // kept.
    void take(std::vector<FlatEvalError>& errors,
              std::vector<FlatEvalError>& warnings) {
        for (std::size_t i = 0; i < kept_.size(); ++i) {
            (is_error_[i] ? errors : warnings).push_back(std::move(kept_[i]));
        }
        if (dropped_ > 0) {
            (dropped_error_ ? errors : warnings).push_back({
                "and " + std::to_string(dropped_) +
                " more like these, not listed", {}, dropped_advisory_ });
        }
    }

private:
    const Document&                 doc_;
    std::vector<FlatEvalError>      kept_;
    std::vector<bool>               is_error_;
    std::unordered_set<std::string> seen_;
    std::size_t                     reports_ = 0;
    std::size_t                     errors_ = 0;
    std::size_t                     dropped_ = 0;
    bool                            dropped_error_ = false;
    bool                            dropped_advisory_ = true;
};

// Thrown where a document asks for more than a limit in constants.hpp
// allows. evaluate_flat reports it as the error of the evaluation.
struct LimitExceeded {
    FlatEvalError error;
};

[[noreturn]] void over_limit(std::string message, const Node& n) {
    throw LimitExceeded{ { std::move(message), n.source } };
}

// The evaluation running on this thread: its options and what it has used
// of its limits so far. Like the <svg> depth below this is per thread: an
// evaluation runs on one.
struct Run {
    EvalLimits  limits;
    const std::atomic<bool>* cancel = nullptr;
    std::size_t triangles = 0;
    std::size_t operands  = 0;
    int         depth     = 0;   // elements open above the one being built
    // The transforms above what is being built, and the most they stretch
    // any length of it.
    Mat4        frame     = Mat4::identity();
    double      scale     = 1;
};
thread_local Run g_run;

// Refuse a solid of `triangles` before it is built.
void check_triangles(std::size_t triangles, const Node& n) {
    const std::size_t limit = g_run.limits.max_triangles;
    if (triangles > limit - std::min(g_run.triangles, limit)) {
        over_limit("this document needs more than " + std::to_string(limit) +
                   " triangles; lower `segments` or `turns`, or make fewer"
                   " copies and cuts", n);
    }
}

void count_triangles(std::size_t triangles, const Node& n) {
    check_triangles(triangles, n);
    g_run.triangles += triangles;
}

void count_operands(std::size_t operands, const Node& n) {
    g_run.operands += operands;
    if (g_run.operands > g_run.limits.max_boolean_operands) {
        over_limit("this document combines more than " +
                   std::to_string(g_run.limits.max_boolean_operands) +
                   " overlapping solids; build fewer copies", n);
    }
}

// Coordinates this large overflow in the boolean kernel.
void check_coordinates(const FlatMesh& mesh, const Node& n) {
    for (const Vec3& v : mesh.vertices) {
        if (!(std::abs(v.x) <= kMaxCoordinate &&
              std::abs(v.y) <= kMaxCoordinate &&
              std::abs(v.z) <= kMaxCoordinate)) {
            over_limit("a coordinate of this element is not finite or is"
                       " beyond " + number(kMaxCoordinate) + "; check its"
                       " sizes and transforms", n);
        }
    }
}

// True iff `t` is an authoring construct that the bundler should have
// lowered. Bare instances (no at/port) ARE allowed in flat docs as
// inline composition (spec §6.7) — only mating instances are caught
// separately below.
const char* authoring_construct_name(NodeType t) {
    switch (t) {
        case NodeType::Assembly: return "<assembly>";
        case NodeType::Connect:  return "<connect>";
        case NodeType::For:      return "<for>";
        case NodeType::Pattern:  return "<pattern>";
        // <cut> is NOT listed here: per spec §12.5 it survives compile
        // and is resolved at engine time (the cutting wedge depends on
        // the target's bbox, which the bundler can't know without
        // running the geometry).
        default: return nullptr;
    }
}

void validate_boundary(const Document& doc,
                        std::vector<FlatEvalError>& errors)
{
    // Frontmatter fields must be empty in flat docs: the bundler clears
    // doc.imports after import resolution, and hoist_params moves
    // doc.params into <param> children of the export. A non-empty value
    // here means we're seeing an unprocessed (or hand-crafted) input.
    for (const auto& imp : doc.imports) {
        errors.push_back({
            "flat-doc boundary: leftover import directive `" + imp.path +
            "`; imports must be resolved by the bundler",
            imp.source });
    }
    for (const auto& p : doc.params) {
        errors.push_back({
            "flat-doc boundary: leftover frontmatter param `" + p.name +
            "`; params must be hoisted into the body by the bundler",
            p.source });
    }

    for (const auto& n : doc.nodes) {
        if (n.dead) continue;

        if (const char* name = authoring_construct_name(n.type)) {
            errors.push_back({
                std::string("flat-doc boundary: ") + name +
                " must be lowered by the bundler before reaching the engine",
                n.source });
            continue;
        }

        if (n.type == NodeType::Instance) {
            const auto& ia = std::get<InstanceAttrs>(n.attrs);
            if (!ia.at.empty() || !ia.port.empty()) {
                errors.push_back({
                    "flat-doc boundary: instance `" + ia.ref_name +
                    "` carries at/port; mating instances must be lowered"
                    " by the assembly compiler",
                    n.source });
            }
        }

        if (n.type == NodeType::Unknown) {
            const auto& ua = std::get<UnknownAttrs>(n.attrs);
            errors.push_back({
                "flat-doc boundary: unknown element `" + ua.raw_tag_name + "`",
                n.source });
        }
    }
}

// Get the index of `node` within doc.nodes (the node was obtained via
// the children() iterator which yields const Node&).
std::uint32_t node_index(const Document& doc, const Node& n) {
    return static_cast<std::uint32_t>(&n - doc.nodes.data());
}

// Evaluate a numeric attribute. A failure is reported with the reason
// the expression evaluator gives (always_an_error looks for division by
// zero in it).
std::optional<double> try_eval_num(ExpressionEvaluator& e,
                                   std::string_view expr,
                                   SourceRange src,
                                   Diagnostics& warnings,
                                   const char* label)
{
    std::vector<ExpressionError> errs;
    auto v = e.evaluate_number(expr, src, errs);
    if (!v) {
        warnings.push_back({
            std::string("could not evaluate ") + label + " expression `" +
            shown(expr) + "`" +
            (errs.empty() ? "" : ": " + errs.front().message), src });
    }
    return v;
}

// As above, with 0 for a failure so that the caller can carry on.
double eval_num(ExpressionEvaluator& e,
                 std::string_view expr,
                 SourceRange src,
                 Diagnostics& warnings,
                 const char* label)
{
    return try_eval_num(e, expr, src, warnings, label).value_or(0.0);
}

// A size that must be a number above zero. `label` is `element.attribute`.
std::optional<double> eval_positive(ExpressionEvaluator& e,
                                    std::string_view expr,
                                    const Node& n,
                                    Diagnostics& warnings,
                                    const char* label)
{
    const auto v = try_eval_num(e, expr, n.source, warnings, label);
    if (!v || (std::isfinite(*v) && *v > 0)) return v;
    const std::string_view l(label);
    const auto dot = l.find('.');
    warnings.push_back({
        std::string(l.substr(0, dot)) + ": " +
        attribute(l.substr(dot + 1), expr, *v) +
        " must be a number greater than 0", n.source });
    return std::nullopt;
}

// An explicit `segments`: a whole number from kSegmentsMin to
// kSegmentsMax. Empty when there is none or it cannot be used, so that the
// automatic count applies.
std::optional<int> eval_segments(ExpressionEvaluator& e,
                                 std::string_view expr,
                                 const Node& n,
                                 Diagnostics& warnings,
                                 const char* label)
{
    if (expr.empty()) return std::nullopt;
    const auto v = try_eval_num(e, expr, n.source, warnings, label);
    if (!v) return std::nullopt;
    const std::string_view l(label);
    const std::string what = std::string(l.substr(0, l.find('.'))) + ": " +
                             attribute("segments", expr, *v);
    if (*v > kSegmentsMax) {
        over_limit(what + " is above the limit of " +
                   std::to_string(kSegmentsMax), n);
    }
    const bool in_range = *v >= kSegmentsMin;   // false for NaN
    if (!in_range || *v != std::floor(*v)) {
        warnings.push_back({
            what + " must be a whole number from " +
            std::to_string(kSegmentsMin) + " to " +
            std::to_string(kSegmentsMax) +
            (in_range ? "" : "; the automatic count is used"), n.source });
    }
    if (!in_range) return std::nullopt;
    return static_cast<int>(*v);
}

// Append `b`'s vertices/normals/triangles into `a`, rebasing indices.
void merge_mesh(FlatMesh& a, const FlatMesh& b) {
    const auto base = static_cast<std::uint32_t>(a.vertices.size());
    a.vertices.insert(a.vertices.end(), b.vertices.begin(), b.vertices.end());
    a.normals .insert(a.normals .end(), b.normals .begin(), b.normals .end());
    for (auto idx : b.indices)         a.indices.push_back(idx + base);
    for (auto src : b.triangle_node)   a.triangle_node.push_back(src);
}

// For each mesh, whether its bounding box touches that of another one.
// Boxes are visited in order of their left edge, so a long row of separate
// parts costs little.
std::vector<bool> boxes_that_meet(const std::vector<FlatMesh>& meshes) {
    struct Box { Vec3 lo, hi; std::size_t mesh; };
    std::vector<Box> boxes;
    boxes.reserve(meshes.size());
    for (std::size_t i = 0; i < meshes.size(); ++i) {
        Box b{ meshes[i].vertices.front(), meshes[i].vertices.front(), i };
        for (const auto& v : meshes[i].vertices) {
            b.lo = { std::min(b.lo.x, v.x), std::min(b.lo.y, v.y),
                     std::min(b.lo.z, v.z) };
            b.hi = { std::max(b.hi.x, v.x), std::max(b.hi.y, v.y),
                     std::max(b.hi.z, v.z) };
        }
        boxes.push_back(b);
    }
    std::sort(boxes.begin(), boxes.end(),
              [](const Box& a, const Box& b) { return a.lo.x < b.lo.x; });

    std::vector<bool> meets(meshes.size(), false);
    for (std::size_t i = 0; i < boxes.size(); ++i) {
        const Box& a = boxes[i];
        for (std::size_t j = i + 1;
             j < boxes.size() && boxes[j].lo.x <= a.hi.x; ++j) {
            const Box& b = boxes[j];
            if (a.lo.y <= b.hi.y && b.lo.y <= a.hi.y &&
                a.lo.z <= b.hi.z && b.lo.z <= a.hi.z) {
                meets[a.mesh] = meets[b.mesh] = true;
            }
        }
    }
    return meets;
}

// The union of solids. Only those whose boxes meet go through the boolean
// kernel; the others are simply put side by side. If the kernel fails, all
// are put side by side and `error` says why.
detail::BoolResult join_solids(std::vector<FlatMesh> solids,
                               const Document& doc, const Node& n)
{
    detail::BoolResult out;
    out.ok = true;
    std::erase_if(solids, [](const FlatMesh& m) { return m.vertices.empty(); });
    if (solids.empty()) return out;
    if (solids.size() == 1) {
        out.mesh = std::move(solids.front());
        return out;
    }
    std::vector<FlatMesh> overlapping;
    const std::vector<bool> meets = boxes_that_meet(solids);
    for (std::size_t i = 0; i < solids.size(); ++i) {
        if (meets[i]) overlapping.push_back(std::move(solids[i]));
        else          merge_mesh(out.mesh, solids[i]);
    }
    if (overlapping.empty()) return out;

    count_operands(overlapping.size(), n);
    auto joined = detail::boolean_combine(overlapping, detail::BoolOp::Union,
                                          node_index(doc, n));
    if (joined.ok) {
        count_triangles(joined.mesh.triangle_count(), n);
        merge_mesh(out.mesh, joined.mesh);
    } else {
        for (const auto& solid : overlapping) merge_mesh(out.mesh, solid);
        out.ok    = false;
        out.error = std::move(joined.error);
    }
    return out;
}

// Apply Mat4 to every vertex + normal in `m`. Vertices use full
// transform; normals use direction (rotation only) so they don't pick
// up translation. Operates in place.
//
// Caveat: `transform_direction` includes any scale/shear in M, so
// non-uniform group transforms ARE NOT preserved as unit normals
// after this call. Today it's moot — every primitive emits zero
// normals and a follow-up pass recomputes them from triangle geometry
// — but once real per-vertex normals land, scale-only transforms
// will need explicit re-normalization here (transpose-inverse for
// non-uniform scale).
// 3x3 determinant of M's upper-left rotational/scaling block. Mat4
// is column-major (m[col*4 + row]). We don't need the affine
// translation column. Result is negative iff the transform reverses
// orientation (mirrors, scales with an odd number of negative
// factors, etc.) — used below to keep triangle winding outward.
double mat4_det3(const Mat4& M) {
    const auto& m = M.m;
    return m[0] * (m[5] * m[10] - m[6] * m[9])
         - m[4] * (m[1] * m[10] - m[2] * m[9])
         + m[8] * (m[1] * m[6]  - m[2] * m[5]);
}

// The most that M lengthens any vector: the root of the largest eigenvalue
// of its 3x3 part times its transpose, which has a closed form.
double largest_stretch(const Mat4& M) {
    const Vec3 x{ M.m[0], M.m[4], M.m[8] }, y{ M.m[1], M.m[5], M.m[9] },
               z{ M.m[2], M.m[6], M.m[10] };
    const double mean = (x.dot(x) + y.dot(y) + z.dot(z)) / 3;
    const double a = x.dot(x) - mean, b = y.dot(y) - mean, c = z.dot(z) - mean;
    const double d = x.dot(y), e = y.dot(z), f = x.dot(z);
    const double spread = std::sqrt((a * a + b * b + c * c) / 6 +
                                    (d * d + e * e + f * f) / 3);
    // The same in every direction, but for rounding.
    if (!(spread > 1e-12 * mean)) return std::sqrt(mean);
    const double det = a * (b * c - e * e) - d * (d * c - e * f) +
                       f * (d * e - b * f);
    const double turn = std::acos(std::clamp(
        det / (2 * spread * spread * spread), -1.0, 1.0)) / 3;
    return std::sqrt(mean + 2 * spread * std::cos(turn));
}

// Sets the frame that what is built inside a transform M is drawn in.
class FrameGuard {
public:
    explicit FrameGuard(const Mat4& M)
        : frame_(g_run.frame), scale_(g_run.scale) {
        g_run.frame = frame_ * M;
        g_run.scale = largest_stretch(g_run.frame);
    }
    ~FrameGuard() { g_run.frame = frame_; g_run.scale = scale_; }
    FrameGuard(const FrameGuard&) = delete;
    FrameGuard& operator=(const FrameGuard&) = delete;

private:
    Mat4   frame_;
    double scale_;
};

void apply_transform_to_mesh(FlatMesh& m, const Mat4& M) {
    for (auto& v : m.vertices) v = M.transform_point(v);
    for (auto& n : m.normals)  n = M.transform_direction(n);
    // If the transform reverses orientation (e.g., scale(1, -1, 1)
    // for SVG y-flip, or any odd reflection / odd-negative scale),
    // every triangle's CCW winding becomes CW. Flip them back so
    // outward-facing triangles stay outward — otherwise back-face
    // culling would erase the entire surface.
    if (mat4_det3(M) < 0.0 && !m.indices.empty()) {
        for (std::size_t i = 0; i + 2 < m.indices.size(); i += 3) {
            std::swap(m.indices[i + 1], m.indices[i + 2]);
        }
    }
}

// Parse a CADML transform attribute string into a Mat4. Supported
// SVG-like calls (left-to-right composition; leftmost in string is
// outermost / applied last to a point):
//   translate(tx, ty, tz)
//   rotate(angle_deg, ax, ay, az)
//   scale(sx, sy, sz)
//   mirror(nx, ny, nz)
//
// Diagnostics — appended to `warnings` with `src` as the location:
//   * unparsable number tokens
//   * wrong arg count for a known function
//   * unknown function name
//   * truncated input (missing '(' after a name, or missing ')')
//
// Per-call recovery: on any failure for a given function call we skip
// that call and keep parsing the rest of the chain; the user gets all
// the diagnostics in one pass.
// Pre-process a structured-string attribute by substituting `{expr}`
// tokens with the numeric value of `expr` evaluated in `e`'s scope.
// Used for both `group/@transform` and `path/@d`: their grammars
// only handle literal numbers, so this turns
// `translate(0, 0, {block-height - peg-length})` into
// `translate(0, 0, -5)` before the structured parser sees it.
// Attributes like `extrude.height` flow through evaluate_number
// directly; structured-string attrs are special because their
// values are not single expressions.
//
// Diagnostic strings still say "transform string" — fine for
// transforms, slightly off for path `d`, but the warning text is
// generic enough to remain understandable in either context.
std::string substitute_transform_exprs(
    std::string_view s,
    ExpressionEvaluator& e,
    SourceRange src,
    Diagnostics& warnings)
{
    std::string out;
    out.reserve(s.size());
    std::size_t pos = 0;
    while (pos < s.size()) {
        if (s[pos] == '{') {
            const std::size_t end = s.find('}', pos + 1);
            if (end == std::string_view::npos) {
                warnings.push_back({
                    "transform string: unclosed `{` in `" +
                    shown(s) + "`", src });
                out.append(s.substr(pos));
                break;
            }
            const auto expr = s.substr(pos, end - pos + 1); // include braces
            std::vector<ExpressionError> errs;
            auto v = e.evaluate_number(expr, src, errs);
            if (!v) {
                // Surface the underlying expression error verbatim
                // so always_an_error can detect the
                // div/mod-by-zero marker and reclassify to error.
                std::string detail;
                if (!errs.empty()) {
                    detail = ": " + errs.front().message;
                }
                warnings.push_back({
                    "transform string: cannot evaluate `" +
                    shown(expr) + "`" + detail, src });
                out.push_back('0');     // fall through; parser will use 0
            } else {
                out.append(cadml::format_double_canonical(*v, 17));
            }
            pos = end + 1;
        } else {
            out.push_back(s[pos++]);
        }
    }
    return out;
}

Mat4 parse_transform_string(std::string_view s,
                              SourceRange src,
                              Diagnostics& warnings)
{
    auto is_alpha = [](unsigned char c) { return std::isalpha(c) != 0; };
    auto is_space = [](unsigned char c) { return std::isspace(c) != 0; };

    Mat4 m = Mat4::identity();
    std::size_t pos = 0;
    while (pos < s.size()) {
        while (pos < s.size() && is_space(s[pos])) ++pos;
        if (pos >= s.size()) break;

        const std::size_t name_start = pos;
        while (pos < s.size() && is_alpha(s[pos])) ++pos;
        const std::string name(s.substr(name_start, pos - name_start));
        if (pos >= s.size() || s[pos] != '(') {
            warnings.push_back({
                "transform string: expected `(` after `" + shown(name) + "`", src });
            break;
        }
        ++pos;

        std::vector<double> args;
        std::string buf;
        bool numeric_failure = false;
        auto flush_buf = [&]() {
            if (buf.empty()) return;
            if (auto v = parse_double_strict(buf)) {
                args.push_back(*v);
            } else {
                warnings.push_back({
                    "transform string: cannot parse number `" + shown(buf) +
                    "` in `" + shown(name) + "(...)`", src });
                numeric_failure = true;
            }
            buf.clear();
        };
        while (pos < s.size() && s[pos] != ')') {
            const char c = s[pos];
            if (c == ',' || is_space(static_cast<unsigned char>(c))) flush_buf();
            else                                                     buf.push_back(c);
            ++pos;
        }
        flush_buf();
        if (pos >= s.size()) {
            warnings.push_back({
                "transform string: missing `)` for `" + shown(name) + "(...)`", src });
            break;
        }
        ++pos;  // consume ')'

        if (numeric_failure) continue;  // already warned per-token

        const auto wrong_arity = [&](std::size_t expected) {
            warnings.push_back({
                "transform string: `" + shown(name) + "` expects " +
                std::to_string(expected) + " args, got " +
                std::to_string(args.size()), src });
        };

        // A call that would flatten the solid or leave it where it is,
        // which is never what its author meant.
        const auto no_effect = [&](const char* why) {
            std::string call = name + "(";
            for (std::size_t i = 0; i < args.size(); ++i) {
                call += (i ? ", " : "") + number(args[i]);
            }
            warnings.push_back({
                "transform string: `" + call + ")` " + why, src });
        };
        const auto zero_vector = [&](std::size_t first) {
            return args[first] == 0 && args[first + 1] == 0 &&
                   args[first + 2] == 0;
        };

        if (name == "translate") {
            if (args.size() == 3) m = m * Mat4::translation(args[0], args[1], args[2]);
            else                  wrong_arity(3);
        } else if (name == "rotate") {
            if (args.size() != 4) wrong_arity(4);
            else if (zero_vector(1)) no_effect("has no axis to turn about; give"
                                               " one such as `0, 0, 1`");
            else m = m * Mat4::rotation(args[0], args[1], args[2], args[3]);
        } else if (name == "scale") {
            if (args.size() != 3) wrong_arity(3);
            else if (args[0] == 0 || args[1] == 0 || args[2] == 0) {
                no_effect("flattens the solid; every factor must be other"
                          " than 0");
            } else m = m * Mat4::scaling(args[0], args[1], args[2]);
        } else if (name == "mirror") {
            if (args.size() != 3) wrong_arity(3);
            else if (zero_vector(0)) no_effect("has no plane to mirror in; give"
                                               " its normal, such as `1, 0, 0`");
            else m = m * Mat4::mirror(args[0], args[1], args[2]);
        } else {
            warnings.push_back({
                "transform string: unknown function `" + shown(name) + "`"
                " (supported: translate, rotate, scale, mirror)", src });
        }
    }
    return m;
}

// Forward declarations for mutual recursion between the dispatch helpers.
// `depth` tracks instance nesting and is checked at eval_instance to
// stop unbounded recursion on self-referential defs.
// The outlines of a 2D primitive: one, or one for each sub-path of a
// <path>. Empty, with the reason reported, when there is no outline.
using Profile = std::vector<detail::Polygon2D>;

Profile eval_2d(const Document& doc, const Node& n,
                ExpressionEvaluator& e, Diagnostics& warnings);

std::unordered_map<std::uint32_t, Mat4>
    accumulated_transforms(const Document& doc, Diagnostics& warnings);

FlatMesh eval_3d(const Document& doc, const Node& n,
                  ExpressionEvaluator& e,
                  Diagnostics& warnings,
                  FlatMeshCache* cache,
                  int depth);

FlatMesh eval_group(const Document& doc, const Node& group_node,
                     ExpressionEvaluator& e,
                     Diagnostics& warnings,
                     FlatMeshCache* cache,
                     int depth);

FlatMesh eval_svg(const Document& doc, const Node& svg_node,
                   ExpressionEvaluator& e,
                   Diagnostics& warnings,
                   FlatMeshCache* cache,
                   int depth);

// True iff we're currently evaluating geometry inside an <svg> block
// (any nesting depth). Used to suppress the CW-polygon warning for
// SVG-pasted content where CW is the expected handedness. Defined
// next to eval_svg further down in this file.
bool inside_svg_frame() noexcept;

// Evaluate a <sketch> wrapper: tessellate the contained 2D primitive
// AND lift its vertices into 3D using the sketch's plane / origin /
// rotation / normal frame. Returns nullopt if the sketch lacks a
// 2D primitive child or a frame attribute fails to parse.
std::optional<detail::LoftSection>
    eval_sketch(const Document& doc, const Node& sketch_node,
                 ExpressionEvaluator& e,
                 Diagnostics& warnings);

FlatMesh eval_instance(const Document& doc, const Node& inst_node,
                        ExpressionEvaluator& caller_scope,
                        Diagnostics& warnings,
                        FlatMeshCache* cache,
                        int depth);

// <stl> leaf — decode the embedded STL blob, weld it into a manifold
// solid, and surface any non-manifold status as a diagnostic. The bundler
// lowers an authoring `src=` path into the base64 `data=` read here, so the
// engine itself never touches the filesystem (keeping eval pure and the
// flat document self-contained). A non-watertight import still returns its
// best-effort mesh so the user sees the geometry alongside the warning.
FlatMesh eval_stl(const Document& doc, const Node& n,
                   Diagnostics& warnings)
{
    const auto& a = std::get<StlAttrs>(n.attrs);
    if (a.data.empty()) {
        warnings.push_back({
            a.src.empty()
                ? "stl: no geometry — set `data` (base64 STL) or a `src` path"
                  " the bundler can resolve"
                : "stl: `src=\"" + shown(a.src) + "\"` was not embedded; compile the"
                  " document so the bundler inlines the file",
            n.source });
        return {};
    }
    if (a.encoding != "base64") {
        warnings.push_back({
            "stl: unsupported encoding `" + shown(a.encoding) +
            "` (only `base64`)",
            n.source });
        return {};
    }
    const auto bytes = base64_decode(a.data);
    if (!bytes) {
        warnings.push_back({ "stl: `data` is not valid base64", n.source });
        return {};
    }
    auto parsed = detail::parse_stl(*bytes);
    if (parsed.too_large) over_limit("stl: " + parsed.error, n);
    if (!parsed.ok) {
        warnings.push_back({ "stl: " + parsed.error, n.source });
        return {};
    }
    check_coordinates(parsed.mesh, n);
    auto welded = detail::weld_mesh(std::move(parsed.mesh),
                                    node_index(doc, n));
    if (welded.repeated > 0) {
        warnings.push_back({
            "stl: " + std::to_string(welded.repeated) + " triangle(s) repeat"
            " another one and are left out", n.source, /*advisory=*/true });
    }
    if (!welded.ok) {
        warnings.push_back({ "stl: " + welded.error, n.source,
                             /*advisory=*/true });
    }
    return welded.mesh;
}

// Single-child dispatch: returns the mesh produced by `child`, whether
// it's a primitive (extrude/revolve/booleans), a wrapping <group>, or
// something we can't render (returns empty mesh in that case). Shared
// between eval_geometry_children (which merges results) and the boolean
// dispatch (which keeps them as separate operands).
//
// Only emits a "skipping" diagnostic for SUSPICIOUS types — types we
// know are wrong here. 2D primitives are silently skipped because they
// commonly appear as profile children of a 3D primitive (consumed
// directly by eval_3d, not by this helper).
FlatMesh eval_node_unchecked(const Document& doc, const Node& child,
                              ExpressionEvaluator& e,
                              Diagnostics& warnings,
                              FlatMeshCache* cache,
                              int depth)
{
    switch (child.type) {
        case NodeType::Param:
        case NodeType::Port:
            return {};                  // structural, no geometry
        case NodeType::Group:
            return eval_group(doc, child, e, warnings, cache, depth);
        case NodeType::Svg:
            return eval_svg(doc, child, e, warnings, cache, depth);
        case NodeType::Instance:
            // Bare-instance dispatch: look up the def, evaluate the def's
            // body in a fresh scope. The instance's override expressions
            // evaluate in the CALLER's scope (so `{outer * 2}` can read
            // caller params); the def's own geometry then evaluates in a
            // fresh scope where def-defaults + override RESULTS are bound.
            return eval_instance(doc, child, e, warnings, cache, depth);
        case NodeType::Stl:
            return eval_stl(doc, child, warnings);
        case NodeType::Extrude:
        case NodeType::Revolve:
        case NodeType::Sweep:
        case NodeType::Loft:
        case NodeType::Helix:
        case NodeType::Union:
        case NodeType::Difference:
        case NodeType::Intersect:
        case NodeType::Hull:
        case NodeType::Fillet:
        case NodeType::Chamfer:
        case NodeType::Shell:
        case NodeType::Cut:
            return eval_3d(doc, child, e, warnings, cache, depth);
        default:
            return {};                  // 2D primitives etc.
    }
}

[[noreturn]] CADML_NOINLINE void over_depth(const Node& n)
{
    over_limit("elements are nested more than " +
               std::to_string(g_run.limits.max_depth) + " deep, counting"
               " the elements of every def on the way; flatten the"
               " design", n);
}

// Every solid passes through here on the way to its parent, so this is
// where the limits of an evaluation are kept. An element that reported an
// error hands on nothing: what it built is not what was asked for, and
// what is built from it could take any time.
FlatMesh eval_node(const Document& doc, const Node& child,
                    ExpressionEvaluator& e,
                    Diagnostics& warnings,
                    FlatMeshCache* cache,
                    int depth)
{
    if (g_run.cancel && g_run.cancel->load()) {
        over_limit("the evaluation was cancelled", child);
    }
    if (g_run.depth >= g_run.limits.max_depth) {
        over_depth(child);
    }
    const auto errors_before = warnings.errors();
    ++g_run.depth;
    FlatMesh mesh = eval_node_unchecked(doc, child, e, warnings, cache, depth);
    --g_run.depth;
    if (warnings.errors() != errors_before) return {};
    // These hand on the solids inside them; join_solids counts what it makes.
    if (child.type != NodeType::Group && child.type != NodeType::Svg &&
        child.type != NodeType::Instance && child.type != NodeType::Union) {
        count_triangles(mesh.triangle_count(), child);
    }
    check_coordinates(mesh, child);
    return mesh;
}

// The furthest a curve may be from its facets in a document of 0.4 or
// later, in the units of the element being built: those of the document,
// as the transforms above will scale them. Older documents have no single
// value. The entry file decides for everything it imports, because one
// mesh cannot have two accuracies.
std::optional<double> curve_tolerance(const Document& doc) {
    if (spec_version_from_string(doc.meta.version) < kSpecV04) {
        return std::nullopt;
    }
    return kCurveToleranceMm /
           (units_to_mm_scale(doc.meta.units).value_or(1.0) * g_run.scale);
}

bool is_2d(const Node& n) {
    return n.type == NodeType::Rect || n.type == NodeType::Circle ||
           n.type == NodeType::Path;
}

Profile eval_2d(const Document& doc, const Node& n,
                ExpressionEvaluator& e, Diagnostics& warnings)
{
    const auto tolerance = curve_tolerance(doc);
    switch (n.type) {
        case NodeType::Rect: {
            const auto& a = std::get<RectAttrs>(n.attrs);
            const auto x  = eval_num(e, a.x_expr,      n.source, warnings, "rect.x");
            const auto y  = eval_num(e, a.y_expr,      n.source, warnings, "rect.y");
            const auto w  = eval_positive(e, a.width_expr,  n, warnings, "rect.width");
            const auto h  = eval_positive(e, a.height_expr, n, warnings, "rect.height");
            // rx defaults to 0 (sharp corners); ry empty -> mirror rx.
            double radius[2] = { 0, 0 };
            const std::string* exprs[2] = { &a.rx_expr, &a.ry_expr };
            const char* const names[2] = { "rx", "ry" };
            const char* const labels[2] = { "rect.rx", "rect.ry" };
            for (int i = 0; i < 2; ++i) {
                if (exprs[i]->empty()) continue;
                radius[i] = eval_num(e, *exprs[i], n.source, warnings, labels[i]);
                if (!(radius[i] >= 0) || !std::isfinite(radius[i])) {
                    warnings.push_back({
                        "rect: " + attribute(names[i], *exprs[i], radius[i]) +
                        " must be a number of 0 or more; the corners are"
                        " left sharp", n.source });
                    radius[i] = 0;
                }
            }
            if (!w || !h) return {};
            const int corner_segments = !tolerance ? kRectCornerSegments
                : detail::curve_segments(std::max(radius[0], radius[1]),
                                         *tolerance) / 4;
            return { detail::tessellate_rect(x, y, *w, *h, radius[0],
                                             radius[1], corner_segments) };
        }
        case NodeType::Circle: {
            const auto& a = std::get<CircleAttrs>(n.attrs);
            const auto cx = eval_num(e, a.cx_expr, n.source, warnings, "circle.cx");
            const auto cy = eval_num(e, a.cy_expr, n.source, warnings, "circle.cy");
            const auto r  = eval_positive(e, a.r_expr, n, warnings, "circle.r");
            auto segments = eval_segments(e, a.segments_expr, n, warnings,
                                          "circle.segments");
            if (!r) return {};
            if (!segments && tolerance) {
                segments = detail::curve_segments(*r, *tolerance);
            }
            return { detail::tessellate_circle(cx, cy, *r, segments.value_or(0)) };
        }
        case NodeType::Path: {
            // `d` is not one expression: put the value of each `{expr}`
            // in its place, as for a transform, before reading it.
            const auto& a = std::get<PathAttrs>(n.attrs);
            const auto subbed =
                substitute_transform_exprs(a.d, e, n.source, warnings);
            detail::CurveAccuracy accuracy;
            if (tolerance) accuracy = { *tolerance, kCurveSubdivDepth, true };
            accuracy.max_points = g_run.limits.max_profile_points;
            auto path = detail::tessellate_path(subbed, accuracy);
            if (path.too_many) {
                over_limit("path: its outlines need more than " +
                           std::to_string(accuracy.max_points) + " points;"
                           " draw smaller curves or fewer of them", n);
            }
            // An SVG shape is filled as if each outline were closed.
            if (path.open && !inside_svg_frame()) {
                warnings.push_back({
                    "path: an outline does not end with Z and is closed with"
                    " a straight line back to its start; end each outline"
                    " with Z", n.source });
            }
            if (!path.error.empty()) {
                warnings.push_back({ "path: " + shown(path.error) +
                    "; the path is used up to there", n.source });
            } else if (path.outlines.empty()) {
                warnings.push_back({
                    "path: `d` draws no outline; an outline needs M and at"
                    " least two more points", n.source });
            }
            if (detail::outlines_cross(path.outlines)) {
                warnings.push_back({
                    "path: an outline crosses itself or another outline; a"
                    " profile must not, so split it into shapes and combine"
                    " them with <union>", n.source });
            }
            return std::move(path.outlines);
        }
        default:
            return {};
    }
}

// The profile of an element that is built from exactly one: its first 2D
// child. Empty, with the reason reported, when there is none to build from.
Profile profile_of(const Document& doc, const Node& n, const char* element,
                   ExpressionEvaluator& e, Diagnostics& warnings)
{
    const Node* first = nullptr;
    int count = 0;
    for (auto& child : doc.children(node_index(doc, n))) {
        if (child.dead || !is_2d(child)) continue;
        if (!first) first = &child;
        ++count;
    }
    if (!first) {
        warnings.push_back({
            std::string(element) + ": has no <rect>, <circle> or <path> to"
            " build from", n.source });
        return {};
    }
    if (count > 1) {
        warnings.push_back({
            std::string(element) + ": has " + std::to_string(count) +
            " profiles and builds only the first; give each its own <" +
            element + ">, or draw them as sub-paths of one <path>",
            n.source });
    }
    return eval_2d(doc, *first, e, warnings);
}

// As profile_of, for an element that cannot take holes or islands.
std::optional<detail::Polygon2D>
one_outline(const Document& doc, const Node& n, const char* element,
            ExpressionEvaluator& e, Diagnostics& warnings)
{
    Profile profile = profile_of(doc, n, element, e, warnings);
    if (profile.empty()) return std::nullopt;
    if (profile.size() > 1) {
        warnings.push_back({
            std::string(element) + ": its <path> has " +
            std::to_string(profile.size()) + " outlines and only the first"
            " is used; holes and islands are for <extrude> and <revolve>",
            n.source });
    }
    return std::move(profile.front());
}

// Evaluate a <sketch> wrapper. Returns the 2D-tessellated profile
// AND that profile lifted into 3D using the sketch's frame:
//
//   normal   - from `plane` ("xy"->+Z, "xz"->+Y, "yz"->+X), or
//              from `normal` attribute if explicitly given.
//   up       - "xy"->+Y, "xz"->+Z, "yz"->+Z, or for explicit normal
//              the projection of +Z onto the plane perpendicular to
//              normal (falling back to +Y if normal is parallel
//              to +Z).
//   right    - up x normal (per spec §5.2).
//   rotation - 2D rotation around the normal, applied to the
//              profile vertices in the (right, up) plane before
//              lifting to 3D.
//   origin   - 3D anchor; profile point (px, py) lands at
//              origin + px*right + py*up after rotation.
std::optional<detail::LoftSection>
    eval_sketch(const Document& doc, const Node& sketch_node,
                 ExpressionEvaluator& e,
                 Diagnostics& warnings)
{
    const auto& a = std::get<SketchAttrs>(sketch_node.attrs);

    const auto profile = one_outline(doc, sketch_node, "sketch", e, warnings);
    if (!profile) return std::nullopt;

    // Resolve normal.
    Vec3 normal;
    if (!a.normal_expr.empty()) {
        std::vector<ExpressionError> errs;
        auto n = e.evaluate_vector(a.normal_expr, sketch_node.source, errs);
        if (!n) {
            std::string detail;
            if (!errs.empty()) detail = ": " + errs.front().message;
            warnings.push_back({
                "sketch: invalid `normal=\"" + shown(a.normal_expr) + "\"`" +
                detail, sketch_node.source });
            return std::nullopt;
        }
        normal = n->normalized();
    } else if (a.plane == "xy") {
        normal = { 0, 0, 1 };
    } else if (a.plane == "xz") {
        normal = { 0, 1, 0 };
    } else if (a.plane == "yz") {
        normal = { 1, 0, 0 };
    } else {
        warnings.push_back({
            "sketch: unknown `plane=\"" + shown(a.plane) + "\"`; expected "
            "xy / xz / yz", sketch_node.source });
        return std::nullopt;
    }

    // Resolve up. When a custom normal overrides the plane's default
    // normal we still keep the plane's default up axis (projected onto
    // perp-of-normal so it stays orthogonal). This matters for swept-
    // body authoring like the compressor blade, which sets normal to
    // the meridional tangent and relies on up = +Y so that
    // right = up × normal lands in the meridional plane (radial /
    // axial) rather than purely tangential. If the chosen up is
    // parallel to normal we fall back to a different canonical axis.
    auto project_perp = [&](const Vec3& candidate) -> std::optional<Vec3> {
        const double dot = candidate.x * normal.x +
                            candidate.y * normal.y +
                            candidate.z * normal.z;
        Vec3 p{ candidate.x - dot * normal.x,
                 candidate.y - dot * normal.y,
                 candidate.z - dot * normal.z };
        const double L = std::sqrt(p.x*p.x + p.y*p.y + p.z*p.z);
        if (L < 1e-9) return std::nullopt;
        return Vec3{ p.x / L, p.y / L, p.z / L };
    };
    Vec3 up;
    {
        Vec3 primary  = (a.plane == "xy") ? Vec3{ 0, 1, 0 } : Vec3{ 0, 0, 1 };
        Vec3 fallback = (a.plane == "xy") ? Vec3{ 0, 0, 1 } : Vec3{ 0, 1, 0 };
        if (auto u = project_perp(primary))      up = *u;
        else if (auto u = project_perp(fallback)) up = *u;
        else                                       up = { 1, 0, 0 };
    }

    // right = up × normal (spec §5.2).
    const Vec3 right{
        up.y * normal.z - up.z * normal.y,
        up.z * normal.x - up.x * normal.z,
        up.x * normal.y - up.y * normal.x
    };

    // Origin.
    Vec3 origin{ 0, 0, 0 };
    if (!a.origin_expr.empty()) {
        std::vector<ExpressionError> errs;
        if (auto o = e.evaluate_vector(a.origin_expr, sketch_node.source, errs)) {
            origin = *o;
        } else {
            std::string detail;
            if (!errs.empty()) detail = ": " + errs.front().message;
            warnings.push_back({
                "sketch: invalid `origin=\"" + shown(a.origin_expr) + "\"`" +
                detail, sketch_node.source });
            return std::nullopt;
        }
    }

    // Rotation around the normal (2D rotation in the right/up plane
    // applied to each profile vertex pre-lift). Surface the rich
    // expression error if it threw — always_an_error reads it.
    double rotation_deg = 0;
    if (!a.rotation_expr.empty()) {
        std::vector<ExpressionError> errs;
        if (auto r = e.evaluate_number(a.rotation_expr, sketch_node.source, errs)) {
            rotation_deg = *r;
        } else if (!errs.empty()) {
            warnings.push_back({
                "sketch: invalid `rotation=\"" + shown(a.rotation_expr) +
                "\"`: " + errs.front().message,
                sketch_node.source });
        }
    }
    constexpr double kPi = 3.14159265358979323846;
    const double cos_r = std::cos(rotation_deg * kPi / 180.0);
    const double sin_r = std::sin(rotation_deg * kPi / 180.0);

    // Canonicalize and lift.
    detail::LoftSection sec;
    sec.profile_2d = *profile;
    detail::ensure_ccw(sec.profile_2d);
    sec.ring_3d.reserve(profile->points.size());
    for (const auto& p : sec.profile_2d.points) {
        const double rx = p.x * cos_r - p.y * sin_r;
        const double ry = p.x * sin_r + p.y * cos_r;
        sec.ring_3d.push_back({
            origin.x + rx * right.x + ry * up.x,
            origin.y + rx * right.y + ry * up.y,
            origin.z + rx * right.z + ry * up.z
        });
    }
    return sec;
}

// The solids in a modifier or boolean, joined up without a boolean.
FlatMesh merged(std::vector<FlatMesh> solids)
{
    FlatMesh out;
    for (auto& solid : solids) {
        if (out.vertices.empty()) out = std::move(solid);
        else                      merge_mesh(out, solid);
    }
    return out;
}

// Whether two outlines have the same edges, wherever and whichever way
// round they are drawn.
bool has_equal_outlines(const Profile& profile)
{
    using Point = std::pair<double, double>;
    std::set<std::vector<std::pair<Point, Point>>> seen;
    for (const auto& outline : profile) {
        const auto& p = outline.points;
        std::vector<std::pair<Point, Point>> edges;
        for (std::size_t i = 0; i < p.size(); ++i) {
            const Vec2 q = p[(i + 1) % p.size()];
            edges.push_back(std::minmax(Point{ p[i].x, p[i].y }, Point{ q.x, q.y }));
        }
        std::sort(edges.begin(), edges.end());
        if (!seen.insert(std::move(edges)).second) return true;
    }
    return false;
}

// Builds one 3D element from `solids`, which are the solids its children
// made (none for an element that takes outlines). It never evaluates a
// child itself: see eval_3d.
CADML_NOINLINE FlatMesh build_3d(const Document& doc, const Node& n,
                                 ExpressionEvaluator& e,
                                 Diagnostics& warnings,
                                 std::vector<FlatMesh> solids)
{
    // Surface a diagnostic when a profile polygon is wound CW outside
    // an <svg> block. Inside <svg> CW is expected (the y-flip wrapper
    // is exactly the place where SVG y-down polygons land); outside it
    // it's almost always a mistake — typically a path copy-pasted from
    // an SVG file without the wrapper. ensure_ccw silently fixes the
    // winding either way, so this is purely educational, not blocking.
    auto warn_if_cw = [&](const detail::Polygon2D& p, const char* op) {
        if (inside_svg_frame()) return;
        if (detail::polygon_signed_area(p) >= 0) return;
        warnings.push_back({
            std::string(op) + ": profile polygon is wound clockwise; it is drawn"
            " all the same. y points up here: if the path was pasted from an"
            " SVG file, where it points down, it is upside down, so put it in"
            " an <svg>; else reverse the order of its points",
            n.source, /*advisory=*/true });
    };

    // One solid from the outlines of a profile, each made by `make`. An
    // outline inside an odd number of the others is a hole in them.
    auto solid_of = [&](const Profile& profile, const char* op,
                        auto&& make) -> FlatMesh {
        if (profile.size() == 1) {
            warn_if_cw(profile.front(), op);
            return make(profile.front());
        }
        if (profile.size() > 1 && has_equal_outlines(profile)) {
            warnings.push_back({ std::string(op) + ": two outlines of its"
                " <path> are the same, so neither is a hole in the other;"
                " remove one", n.source });
        }
        const auto depths = detail::nesting_depths(profile);
        const int deepest = *std::max_element(depths.begin(), depths.end());
        FlatMesh solid;
        for (int depth = 0; depth <= deepest; ++depth) {
            std::vector<FlatMesh> level;
            if (depth > 0) level.push_back(std::move(solid));
            for (std::size_t i = 0; i < profile.size(); ++i) {
                if (depths[i] == depth) level.push_back(make(profile[i]));
            }
            detail::BoolResult joined;
            if (depth % 2 == 0) {
                joined = join_solids(std::move(level), doc, n);
            } else {
                count_operands(level.size(), n);
                joined = detail::boolean_combine(
                    level, detail::BoolOp::Difference, node_index(doc, n));
            }
            if (!joined.ok) {
                warnings.push_back({
                    std::string(op) + ": the outlines of its <path> could"
                    " not be combined (" + joined.error + ")", n.source });
                return {};
            }
            solid = std::move(joined.mesh);
            // A solid too flat for the kernel. What stands in its holes
            // is as flat, and the part is reported as empty.
            if (solid.vertices.empty()) return {};
        }
        return solid;
    };
    // The triangles of a solid of `steps` copies of the profile.
    auto check_size = [&](const Profile& profile, double steps) {
        double points = 0;
        for (const auto& outline : profile) {
            points += static_cast<double>(outline.points.size());
        }
        const double triangles = 2 * points * (steps + 1);
        const std::size_t limit = g_run.limits.max_triangles;
        check_triangles(triangles < static_cast<double>(limit)
            ? static_cast<std::size_t>(triangles) : limit + 1, n);
    };

    switch (n.type) {
        case NodeType::Extrude: {
            const auto& a = std::get<ExtrudeAttrs>(n.attrs);
            // The engine implements straight prismatic extrusion only;
            // tapered (scale), drafted, and non-+z extrudes are reserved
            // (see docs/spec/language.md). The bundler rejects them earlier;
            // this second check catches hand-edited .fcadml that bypasses
            // the bundler. Match semantically — `scale="1.0"` is the
            // default just like `scale="1"`.
            auto literal_equals = [](const std::string& expr, double want) {
                auto v = parse_double_strict(expr);
                return v.has_value() && *v == want;
            };
            auto direction_is_plus_z = [](std::string_view expr) {
                while (!expr.empty() && (expr.front() == ' ' || expr.front() == '\t'))
                    expr.remove_prefix(1);
                while (!expr.empty() && (expr.back() == ' ' || expr.back() == '\t'))
                    expr.remove_suffix(1);
                return expr == "+z" || expr == "z" ||
                       expr == "+Z" || expr == "Z";
            };
            if (!literal_equals(a.scale_expr, 1.0) ||
                !literal_equals(a.draft_expr, 0.0) ||
                !direction_is_plus_z(a.direction_expr)) {
                warnings.push_back({
                    "<extrude scale=|draft=|direction=> is not supported "
                    "— remove the attribute or use <loft> for a "
                    "tapered profile.",
                    n.source });
                return {};
            }
            const auto height = eval_positive(e, a.height_expr, n, warnings,
                                              "extrude.height");
            const auto profile = profile_of(doc, n, "extrude", e, warnings);
            if (!height || profile.empty()) return {};
            auto mesh = solid_of(profile, "extrude",
                [&](const detail::Polygon2D& outline) {
                    return detail::extrude_linear(outline, *height,
                                                  node_index(doc, n));
                });
            // symmetric="true" centres the extrude on z=0.
            if (a.symmetric) {
                apply_transform_to_mesh(mesh,
                    Mat4::translation(0, 0, -*height * 0.5));
            }
            return mesh;
        }
        case NodeType::Revolve: {
            const auto& a = std::get<RevolveAttrs>(n.attrs);
            if (a.axis.empty()) {
                warnings.push_back({
                    "revolve missing required `axis` attribute", n.source });
                return {};
            }
            const auto axis = parse_axis_alias(a.axis);
            if (!axis) {
                warnings.push_back({
                    "revolve `axis=\"" + shown(a.axis) + "\"` is not a known axis"
                    " alias (expected x/y/z, +x/+y/+z, or -x/-y/-z)",
                    n.source });
                return {};
            }
            const auto angle = eval_num(e, a.angle_expr, n.source,
                                          warnings, "revolve.angle");
            if (!std::isfinite(angle) || angle == 0) {
                warnings.push_back({
                    "revolve: " + attribute("angle", a.angle_expr, angle) +
                    " sweeps nothing; give an angle other than 0, up to 360",
                    n.source });
                return {};
            }
            if (std::abs(angle) > 360) {
                warnings.push_back({
                    "revolve: " + attribute("angle", a.angle_expr, angle) +
                    " is more than a full turn, and a full turn is built;"
                    " give an angle from -360 to 360", n.source });
            }
            const auto explicit_segments = eval_segments(
                e, a.segments_expr, n, warnings, "revolve.segments");
            const auto profile = profile_of(doc, n, "revolve", e, warnings);
            if (profile.empty()) return {};

            // The distance from the axis is the profile's x, or its y
            // about the x axis.
            double nearest = 0, furthest = 0;
            for (const auto& outline : profile) {
                for (const auto& p : outline.points) {
                    const double r = axis->x != 0 ? p.y : p.x;
                    nearest  = std::min(nearest, r);
                    furthest = std::max(furthest, r);
                }
            }
            const double reach = std::max(-nearest, furthest);
            if (std::min(-nearest, furthest) > 1e-9 * reach) {
                warnings.push_back({
                    "revolve: the profile crosses the axis (it reaches from " +
                    number(nearest) + " to " + number(furthest) + "), so the"
                    " solid would pass through itself; keep the profile on"
                    " one side of the axis", n.source });
            }

            int segments = kRevolveSegmentsDefault;
            if (explicit_segments) {
                segments = *explicit_segments;
            } else if (const auto tolerance = curve_tolerance(doc)) {
                segments = detail::curve_segments(reach, *tolerance);
            }
            check_size(profile, segments);
            return solid_of(profile, "revolve",
                [&](const detail::Polygon2D& outline) {
                    return detail::revolve(outline, *axis, angle, segments,
                                           node_index(doc, n));
                });
        }
        case NodeType::Loft: {
            // Polyhedral loft: 2+ <sketch> children, each providing
            // a positioned 3D ring. Connect with quad strips, ear-
            // clip the start and end caps. All sections must have
            // the same vertex count (we error otherwise).
            //
            // The bundler wraps each <for>-iteration in a <group> for
            // transform composition, so a `<for><sketch/></for>`
            // becomes `<group><sketch/></group>` after unrolling.
            // Descend through transparent <group> wrappers (no
            // transform attribute) to find the actual <sketch>.
            std::vector<detail::LoftSection> sections;
            std::function<void(const Node&)> visit;
            visit = [&](const Node& nd) {
                if (nd.dead) return;
                if (nd.type == NodeType::Param ||
                    nd.type == NodeType::Port) return;
                if (nd.type == NodeType::Sketch) {
                    if (auto s = eval_sketch(doc, nd, e, warnings)) {
                        sections.push_back(std::move(*s));
                    }
                    return;
                }
                if (nd.type == NodeType::Group) {
                    // A <for> leaves each of its sketches in a <group>.
                    const auto& ga = std::get<GroupAttrs>(nd.attrs);
                    if (ga.transform.empty()) {
                        for (auto& gc : doc.children(node_index(doc, nd))) {
                            visit(gc);
                        }
                        return;
                    }
                }
                warnings.push_back({
                    nd.type == NodeType::Group
                        ? "loft: a <group> in it may not have a `transform`;"
                          " place the sketch with its `origin`"
                        : "loft: only a <sketch> can stand in it",
                    nd.source });
            };
            for (auto& child : doc.children(node_index(doc, n))) {
                visit(child);
            }
            if (sections.size() < 2) {
                warnings.push_back({
                    "loft: need at least 2 <sketch> sections (got " +
                    std::to_string(sections.size()) + ")",
                    n.source });
                return {};
            }
            const auto P = sections[0].ring_3d.size();
            for (std::size_t i = 1; i < sections.size(); ++i) {
                if (sections[i].ring_3d.size() != P) {
                    warnings.push_back({
                        "loft: section " + std::to_string(i) +
                        " has " + std::to_string(sections[i].ring_3d.size()) +
                        " vertices but section 0 has " +
                        std::to_string(P) + "; all sections must have "
                        "the same vertex count for the polyhedral loft",
                        n.source });
                    return {};
                }
            }
            // Each section must lie further along than the one before:
            // the faces between two that do not are flat or inside out.
            const auto centre = [](const std::vector<Vec3>& ring) {
                Vec3 c{ 0, 0, 0 };
                for (const Vec3& v : ring) c = c + v;
                return c * (1.0 / static_cast<double>(ring.size()));
            };
            // Twice the area of the ring, along the way it faces.
            const auto facing = [](const std::vector<Vec3>& ring) {
                Vec3 f{ 0, 0, 0 };
                for (std::size_t i = 0; i < ring.size(); ++i) {
                    f = f + ring[i].cross(ring[(i + 1) % ring.size()]);
                }
                return f;
            };
            int direction = 0;
            for (std::size_t i = 0; i + 1 < sections.size(); ++i) {
                const auto& a = sections[i].ring_3d;
                const auto& b = sections[i + 1].ring_3d;
                const Vec3 step = centre(b) - centre(a);
                const Vec3 face = facing(a) + facing(b);
                const double along = step.dot(face);
                const std::string pair = "sections " + std::to_string(i + 1) +
                                         " and " + std::to_string(i + 2);
                if (std::abs(along) <= 1e-9 * step.length() * face.length() ||
                    step.length() == 0) {
                    warnings.push_back({
                        "loft: " + pair + " lie in one plane, so there is"
                        " no height between them; move one along its normal",
                        n.source });
                } else if (direction * along < 0) {
                    warnings.push_back({
                        "loft: " + pair + " go back the way the loft came,"
                        " so it folds through itself; list the sections in"
                        " order along the loft", n.source });
                } else {
                    direction = along > 0 ? 1 : -1;
                }
            }
            return detail::loft_polyhedral(sections, node_index(doc, n));
        }
        case NodeType::Sweep: {
            // <sweep> per spec §5.3: exactly two children, a 2D
            // profile and a <helix> guide curve. Find them, evaluate,
            // hand to detail::sweep_along_helix.
            const Node* helix_node = nullptr;
            for (auto& child : doc.children(node_index(doc, n))) {
                if (!child.dead && child.type == NodeType::Helix) {
                    helix_node = &child;
                }
            }
            const auto profile = one_outline(doc, n, "sweep", e, warnings);
            if (!profile) return {};
            warn_if_cw(*profile, "sweep");
            if (!helix_node) {
                warnings.push_back({
                    "sweep: missing <helix> guide-curve child", n.source });
                return {};
            }

            const auto& ha = std::get<HelixAttrs>(helix_node->attrs);
            const auto rad = eval_positive(e, ha.radius_expr, *helix_node,
                                           warnings, "helix.radius");
            const auto tns = eval_positive(e, ha.turns_expr, *helix_node,
                                           warnings, "helix.turns");
            const auto pit = eval_num(e, ha.pitch_expr,
                helix_node->source, warnings, "helix.pitch");
            const auto tap = ha.taper_expr.empty() ? 0.0
                : eval_num(e, ha.taper_expr,
                    helix_node->source, warnings, "helix.taper");
            if (!rad || !tns) return {};
            if (*tns > kMaxHelixTurns) {
                over_limit("helix: " + attribute("turns", ha.turns_expr, *tns) +
                           " is above the limit of " + number(kMaxHelixTurns),
                           *helix_node);
            }
            if (!std::isfinite(pit) || std::abs(pit) < 1e-12) {
                warnings.push_back({
                    "helix: " + attribute("pitch", ha.pitch_expr, pit) +
                    " gives a flat ring, not a helix; use <revolve> for a"
                    " ring", helix_node->source });
                return {};
            }
            if (!std::isfinite(tap)) {
                warnings.push_back({
                    "helix: " + attribute("taper", ha.taper_expr, tap) +
                    " must be a number", helix_node->source });
                return {};
            }

            int dir_sign = 1;
            if (ha.direction == "cw") {
                dir_sign = -1;
            } else if (!ha.direction.empty() && ha.direction != "ccw") {
                warnings.push_back({
                    "helix: direction must be 'ccw' or 'cw'; got `" +
                    shown(ha.direction) + "`", helix_node->source });
            }

            // The profile's x is its distance outwards from the helix
            // and its y its height along the axis.
            Vec2 lo = profile->points.front(), hi = lo;
            for (const Vec2& p : profile->points) {
                lo = { std::min(lo.x, p.x), std::min(lo.y, p.y) };
                hi = { std::max(hi.x, p.x), std::max(hi.y, p.y) };
            }
            const double end_radius = *rad + tap * *tns;
            const double tall = hi.y - lo.y;
            const double slack = 1e-9 * tall;
            if (std::min(*rad, end_radius) + lo.x < -1e-9 * *rad) {
                warnings.push_back({
                    "sweep: the profile passes through the helix axis (its"
                    " inner edge is at " +
                    number(std::min(*rad, end_radius) + lo.x) + " from it), so"
                    " the solid would pass through itself; use a larger"
                    " `radius` or a smaller `taper`", helix_node->source });
                // Joining a solid that winds through itself this often may
                // never end, so no version draws it.
                return {};
            }
            if (*tns > 1 && hi.x - lo.x > std::abs(tap) + slack) {
                // How wide the flat top of one turn lies on the flat
                // underside of the next, which `taper` moves outwards.
                const double shift = pit > 0 ? tap : -tap;
                double top[2] = { hi.x, lo.x }, under[2] = { hi.x, lo.x };
                for (const Vec2& p : profile->points) {
                    if (p.y >= hi.y - slack) {
                        top[0] = std::min(top[0], p.x);
                        top[1] = std::max(top[1], p.x);
                    }
                    if (p.y <= lo.y + slack) {
                        under[0] = std::min(under[0], p.x + shift);
                        under[1] = std::max(under[1], p.x + shift);
                    }
                }
                const double shared = std::min(top[1], under[1]) -
                                      std::max(top[0], under[0]);
                if (tall > std::abs(pit) + slack) {
                    warnings.push_back({
                        "sweep: the profile is " + number(tall) +
                        " tall but " + attribute("pitch", ha.pitch_expr, pit) +
                        " is less, so each turn runs into the next; use a"
                        " larger `pitch` or a shorter profile",
                        helix_node->source });
                } else if (tall >= std::abs(pit) - slack &&
                           shared > 1e-9 * (hi.x - lo.x)) {
                    warnings.push_back({
                        "sweep: the profile is as tall as " +
                        attribute("pitch", ha.pitch_expr, pit) + ", so each"
                        " turn lies flat on the next and leaves a wall of no"
                        " thickness inside; use a larger `pitch` or a"
                        " shorter profile, or <revolve> for a solid ring",
                        helix_node->source });
                }
            }

            int segments_per_turn = kSweepSegmentsPerTurn;
            if (const auto tolerance = curve_tolerance(doc)) {
                segments_per_turn = detail::curve_segments(
                    std::max(*rad, end_radius) + hi.x, *tolerance);
            }
            check_size({ *profile }, segments_per_turn * *tns);
            return detail::sweep_along_helix(
                *profile, *rad, pit, *tns, tap, dir_sign,
                segments_per_turn, node_index(doc, n));
        }
        case NodeType::Chamfer: {
            const auto& a = std::get<ChamferAttrs>(n.attrs);
            const auto distance = eval_num(e, a.distance_expr, n.source,
                                              warnings, "chamfer.distance");
            if (const auto angle = eval_num(e, a.angle_expr, n.source,
                                            warnings, "chamfer.angle");
                angle != 45) {
                warnings.push_back({
                    "chamfer: " + attribute("angle", a.angle_expr, angle) +
                    " is not supported and the chamfer is cut at 45 degrees;"
                    " remove `angle`", n.source });
            }
            FlatMesh subject = merged(std::move(solids));
            if (subject.vertices.empty()) {
                warnings.push_back({ "chamfer has no 3D child", n.source });
                return {};
            }
            auto sp = cadml::parse_selector(a.select);
            if (!sp.ok) {
                // Syntax is validated by the bundler; a bad selector here
                // means a hand-authored .fcadml skipped that check. Surface
                // it and leave the mesh unmodified (no silent fallback).
                warnings.push_back({ "chamfer: invalid select `" + shown(a.select) +
                    "`: " + sp.error, n.source });
                return subject;
            }
            auto chr = detail::chamfer(subject, distance, sp.selector,
                                        node_index(doc, n));
            if (!chr.ok) {
                warnings.push_back({ chr.error, n.source });
                return subject;       // best-effort: return unchamfered subject
            }
            if (!chr.warning.empty())
                warnings.push_back({ chr.warning, n.source });
            return chr.mesh;
        }
        case NodeType::Fillet: {
            const auto& a = std::get<FilletAttrs>(n.attrs);
            const auto radius = eval_num(e, a.radius_expr, n.source,
                                            warnings, "fillet.radius");
            FlatMesh subject = merged(std::move(solids));
            if (subject.vertices.empty()) {
                warnings.push_back({ "fillet has no 3D child", n.source });
                return {};
            }
            auto sp = cadml::parse_selector(a.select);
            if (!sp.ok) {
                warnings.push_back({ "fillet: invalid select `" + shown(a.select) +
                    "`: " + sp.error, n.source });
                return subject;
            }
            // Before 0.4 a round had the facets of a 16-sided circle.
            const auto tolerance = curve_tolerance(doc);
            const int segments = tolerance
                ? detail::curve_segments(radius, *tolerance)
                : detail::kFilletCylinderSegments;
            auto fr = detail::fillet(subject, radius, sp.selector, segments,
                                      node_index(doc, n));
            if (!fr.ok) {
                warnings.push_back({ fr.error, n.source });
                return subject;       // best-effort: unfilleted subject
            }
            if (!fr.warning.empty())
                warnings.push_back({ fr.warning, n.source });
            return fr.mesh;
        }
        case NodeType::Shell: {
            // <shell> needs to inspect its child's TYPE: shell-via-2D-
            // offset works on <extrude> of a convex profile (and
            // <revolve> in a future slice). Other inputs error per
            // spec §13.
            const auto& a = std::get<ShellAttrs>(n.attrs);
            const auto thickness = eval_num(e, a.thickness_expr,
                n.source, warnings, "shell.thickness");

            // Find the single 3D-producing child.
            const Node* child_3d = nullptr;
            for (auto& child : doc.children(node_index(doc, n))) {
                if (child.dead) continue;
                if (child.type == NodeType::Param ||
                    child.type == NodeType::Port) continue;
                child_3d = &child;
                break;
            }
            if (!child_3d) {
                warnings.push_back({ "shell has no 3D child", n.source });
                return {};
            }

            // `open` is resolved per-profile inside the extrude branch
            // below — it may be a §13 face selector that has to be
            // evaluated against the shell's actual cap faces.

            if (child_3d->type == NodeType::Extrude) {
                const auto& ea = std::get<ExtrudeAttrs>(child_3d->attrs);
                const auto height = eval_num(e, ea.height_expr,
                    child_3d->source, warnings, "extrude.height");
                const auto profile =
                    one_outline(doc, *child_3d, "shell", e, warnings);
                if (!profile) return {};

                // Resolve `open`. Two forms are accepted:
                //   * legacy keywords `start` / `end` (and `start end`),
                //     mapping to the -Z / +Z cap faces, and
                //   * a §13 face selector (e.g. face:normal=+z,
                //     face:position.z=0), evaluated against the two cap
                //     faces (start = the lower, end = the upper).
                // Empty = closed; open="all" is invalid (spec §12.4).
                // Where the shell stands; its extrude would stand there too.
                const double bottom = ea.symmetric ? -height * 0.5 : 0.0;
                bool open_start = false, open_end = false;
                {
                    const std::string raw = a.open;
                    std::size_t b = 0, en = raw.size();
                    auto ws = [](char c){ return c==' '||c=='\t'||c=='\n'||c=='\r'; };
                    while (b < en && ws(raw[b])) ++b;
                    while (en > b && ws(raw[en - 1])) --en;
                    const std::string s = raw.substr(b, en - b);
                    if (!s.empty()) {
                        std::vector<std::string> toks;
                        std::size_t i = 0;
                        auto is_sep = [](char c){ return c==','||c==' '||c=='\t'; };
                        while (i < s.size()) {
                            while (i < s.size() && is_sep(s[i])) ++i;
                            const std::size_t ts = i;
                            while (i < s.size() && !is_sep(s[i])) ++i;
                            if (i > ts) toks.push_back(s.substr(ts, i - ts));
                        }
                        bool all_kw = !toks.empty();
                        for (const auto& t : toks)
                            if (t != "start" && t != "end") { all_kw = false; break; }
                        if (all_kw) {
                            for (const auto& t : toks) {
                                if (t == "start") open_start = true;
                                else              open_end   = true;
                            }
                        } else {
                            auto sp = cadml::parse_selector(s);
                            if (!sp.ok) {
                                warnings.push_back({ "shell open=`" + shown(s) + "`: " +
                                    sp.error,
                                    n.source });
                            } else if (sp.selector.is_all()) {
                                warnings.push_back({ "shell open=\"all\" is "
                                    "invalid (would remove every face)",
                                    n.source });
                            } else if (!sp.selector.is_face()) {
                                warnings.push_back({ "shell open expects a face "
                                    "selector (face:…) or `start`/`end`",
                                    n.source });
                            } else {
                                double cx = 0, cy = 0;
                                for (const auto& pt : profile->points) {
                                    cx += pt.x; cy += pt.y;
                                }
                                if (!profile->points.empty()) {
                                    cx /= static_cast<double>(profile->points.size());
                                    cy /= static_cast<double>(profile->points.size());
                                }
                                const double area = std::fabs(
                                    detail::polygon_signed_area(*profile));
                                const cadml::FaceProps start_cap{
                                    {0, 0, -1}, {cx, cy, bottom}, area };
                                const cadml::FaceProps end_cap{
                                    {0, 0, 1}, {cx, cy, bottom + height}, area };
                                open_start = sp.selector.matches(start_cap);
                                open_end   = sp.selector.matches(end_cap);
                                if (!open_start && !open_end) {
                                    warnings.push_back({ "shell open=`" + shown(s) +
                                        "` matched no cap face; the caps are at"
                                        " z=" + number(bottom) + " and z=" +
                                        number(bottom + height), n.source });
                                }
                            }
                        }
                    }
                }

                auto sr = detail::shell_extrude(*profile, height,
                    thickness, open_start, open_end,
                    node_index(doc, n));
                if (!sr.ok) {
                    warnings.push_back({ sr.error, n.source });
                    // Fall back to the unshelled subject so the user
                    // still sees something.
                    sr.mesh = detail::extrude_linear(*profile, height,
                        node_index(doc, *child_3d));
                }
                if (ea.symmetric) {
                    apply_transform_to_mesh(sr.mesh,
                        Mat4::translation(0, 0, bottom));
                }
                return sr.mesh;
            }

            warnings.push_back({
                "shell: works only on an <extrude>, and this holds something"
                " else",
                n.source });
            return {};
        }
        case NodeType::Union:
        case NodeType::Difference:
        case NodeType::Intersect: {
            detail::BoolResult br;
            if (n.type == NodeType::Union) {
                br = join_solids(std::move(solids), doc, n);
            } else {
                count_operands(solids.size(), n);
                br = detail::boolean_combine(
                    solids, n.type == NodeType::Difference
                                ? detail::BoolOp::Difference
                                : detail::BoolOp::Intersect,
                    node_index(doc, n));
            }
            if (!br.ok) {
                warnings.push_back({ br.error, n.source });
                return {};
            }
            return br.mesh;
        }
        case NodeType::Hull: {
            // Convex hull of all 3D-producing children. Single child
            // is allowed (returns the hull of that single solid);
            // empty child list is a warning.
            if (solids.empty()) {
                warnings.push_back({
                    "hull: no 3D children", n.source });
                return {};
            }
            count_operands(solids.size(), n);
            auto hr = detail::hull_combine(solids, node_index(doc, n));
            if (!hr.ok) {
                warnings.push_back({ hr.error, n.source });
                return {};
            }
            return hr.mesh;
        }
        case NodeType::Cut: {
            // <cut> per spec §12.5: build a tilted cutting slab pivoted
            // on the "stays" edge of the target's bbox, intersect with
            // a bounding box so steep angles don't clip the opposite
            // face, then subtract from the target. Mode 1 (typed:
            // miter/bevel/compound): synthesised slab. Mode 2 (freeform):
            // additional children act as user-supplied cutter geometry,
            // subtracted in turn.
            const auto& a = std::get<CutAttrs>(n.attrs);

            // First = target, rest = freeform cutters.
            if (solids.empty()) {
                warnings.push_back({
                    "cut: no target mesh (first child must produce geometry)",
                    n.source });
                return {};
            }
            FlatMesh target = std::move(solids[0]);

            // Validate face attribute.
            const std::string& face = a.face;
            if (face != "start" && face != "end") {
                warnings.push_back({
                    "cut: face must be `start` or `end` (got `" + shown(face) + "`)",
                    n.source });
                return target;
            }

            // ── Mode 1: synthesised cut wedge ─────────────────────────
            const std::string& cut_type = a.type;
            if (!cut_type.empty()) {
                double miter_deg = 0;
                double bevel_deg = 0;
                if      (cut_type == "miter")   miter_deg = eval_num(e, a.angle_expr,  n.source, warnings, "cut.angle");
                else if (cut_type == "bevel")   bevel_deg = eval_num(e, a.angle_expr,  n.source, warnings, "cut.angle");
                else if (cut_type == "compound") {
                    miter_deg = eval_num(e, a.miter_expr, n.source, warnings, "cut.miter");
                    bevel_deg = eval_num(e, a.bevel_expr, n.source, warnings, "cut.bevel");
                } else {
                    warnings.push_back({
                        "cut: type must be one of miter/bevel/compound (got `" +
                        shown(cut_type) + "`)", n.source });
                    return target;
                }
                // At 90 degrees the cutting plane runs along the stock.
                const bool compound = cut_type == "compound";
                const struct {
                    double angle; const char* name; const std::string& expr;
                } angles[] = {
                    { miter_deg, compound ? "miter" : "angle",
                      compound ? a.miter_expr : a.angle_expr },
                    { bevel_deg, compound ? "bevel" : "angle",
                      compound ? a.bevel_expr : a.angle_expr },
                };
                for (const auto& [angle, name, expr] : angles) {
                    if (std::abs(angle) < 90) continue;   // false for NaN
                    warnings.push_back({
                        "cut: " + attribute(name, expr, angle) + " must be"
                        " between -90 and 90 degrees; nothing is cut",
                        n.source });
                    return target;
                }

                // Sub-degree angles: nothing to cut. Skip the slab and
                // return the target unmodified.
                if (std::abs(miter_deg) > 0.01 || std::abs(bevel_deg) > 0.01) {
                    // Compute target's bbox by walking vertices.
                    double mnx = target.vertices[0].x, mxx = mnx;
                    double mny = target.vertices[0].y, mxy = mny;
                    double mnz = target.vertices[0].z, mxz = mnz;
                    for (const auto& v : target.vertices) {
                        mnx = std::min(mnx, v.x); mxx = std::max(mxx, v.x);
                        mny = std::min(mny, v.y); mxy = std::max(mxy, v.y);
                        mnz = std::min(mnz, v.z); mxz = std::max(mxz, v.z);
                    }
                    const double face_z = (face == "end") ? mxz : mnz;
                    const double cx     = (mnx + mxx) * 0.5;
                    const double cy     = (mny + mxy) * 0.5;
                    const double dx     = mxx - mnx;
                    const double dy     = mxy - mny;
                    double extent = std::max(dx, dy);
                    if (extent < 1e-6) extent = 1.0;
                    const double pad = 1.0;
                    const double stock_len = mxz - mnz;
                    const double slab_size = std::max(extent * 3, stock_len + extent);

                    // Slab: a flat 2D rectangle extruded along +z. Big
                    // enough to cover anything past the cutting plane
                    // before we bound it.
                    auto slab_profile = detail::tessellate_rect(
                        -slab_size, -slab_size, slab_size * 2, slab_size * 2);
                    FlatMesh slab = detail::extrude_linear(
                        slab_profile, slab_size, node_index(doc, n));

                    // For the start face, the slab must extend in -z
                    // before rotation (it lives below z=0 in its local
                    // frame). End face gets the natural +z extrusion.
                    if (face == "start") {
                        apply_transform_to_mesh(slab,
                            Mat4::translation(0, 0, -slab_size));
                    }

                    // Pivot at the stays-edge per the spec sign rule.
                    // Positive miter -> -X edge stays, +X edge cut.
                    // Negative miter -> the reverse. Bevel = same on Y.
                    const double sign = (face == "end") ? 1.0 : -1.0;
                    Mat4 rot = Mat4::identity();
                    double pivot_x = cx;
                    double pivot_y = cy;
                    if (std::abs(miter_deg) > 0.01) {
                        rot = Mat4::rotation(sign * miter_deg, 0, 1, 0) * rot;
                        pivot_x = (miter_deg > 0) ? mnx : mxx;
                    }
                    if (std::abs(bevel_deg) > 0.01) {
                        rot = Mat4::rotation(-sign * bevel_deg, 1, 0, 0) * rot;
                        pivot_y = (bevel_deg > 0) ? mny : mxy;
                    }

                    apply_transform_to_mesh(slab,
                        Mat4::translation(pivot_x, pivot_y, face_z) * rot);

                    // How far along the stock the cutting plane runs from
                    // the face: the furthest of the four corners below it.
                    const Vec3 normal = rot.transform_direction({ 0, 0, 1 });
                    double cut_depth = 0;
                    for (const double x : { mnx, mxx }) {
                        for (const double y : { mny, mxy }) {
                            cut_depth = std::max(cut_depth, sign *
                                (normal.x * (x - pivot_x) +
                                 normal.y * (y - pivot_y)) / normal.z);
                        }
                    }
                    if (cut_depth > stock_len * (1 + 1e-9)) {
                        const auto& steep =
                            angles[std::abs(miter_deg) >= std::abs(bevel_deg) ? 0 : 1];
                        warnings.push_back({
                            "cut: at " +
                            attribute(steep.name, steep.expr, steep.angle) +
                            " the cut runs " + number(cut_depth) + " along"
                            " the stock, which is only " + number(stock_len) +
                            " long, so it comes out of the far end; use a"
                            " smaller angle or longer stock", n.source });
                    }
                    // Keep the slab to the part of the stock it cuts.
                    const double bound_h =
                        std::min(cut_depth, stock_len) + 2 * pad;

                    auto bound_profile = detail::tessellate_rect(
                        mnx - pad, mny - pad, dx + 2 * pad, dy + 2 * pad);
                    FlatMesh bound = detail::extrude_linear(
                        bound_profile, bound_h, node_index(doc, n));
                    const double bound_z = (face == "end")
                        ? face_z - bound_h + pad
                        : face_z - pad;
                    apply_transform_to_mesh(bound,
                        Mat4::translation(0, 0, bound_z));

                    // cutting_volume = slab ∩ bound; target = target − cutting_volume.
                    std::vector<FlatMesh> isect_inputs;
                    isect_inputs.push_back(std::move(slab));
                    isect_inputs.push_back(std::move(bound));
                    auto ir = detail::boolean_combine(
                        isect_inputs, detail::BoolOp::Intersect, node_index(doc, n));
                    if (!ir.ok) {
                        warnings.push_back({
                            std::string("cut: bound intersect failed: ") + ir.error,
                            n.source });
                    } else {
                        std::vector<FlatMesh> diff_inputs;
                        diff_inputs.push_back(std::move(target));
                        diff_inputs.push_back(std::move(ir.mesh));
                        auto dr = detail::boolean_combine(
                            diff_inputs, detail::BoolOp::Difference, node_index(doc, n));
                        if (!dr.ok) {
                            warnings.push_back({
                                std::string("cut: difference failed: ") + dr.error,
                                n.source });
                            // Recover the target from the diff inputs (it
                            // was moved). On boolean failure we just skip
                            // the slab and continue to mode-2 freeform.
                            target = std::move(diff_inputs[0]);
                        } else {
                            target = std::move(dr.mesh);
                        }
                    }
                }
            }

            // ── Mode 2: freeform cutters (additional children) ───────
            if (solids.size() == 1) return target;
            count_operands(solids.size(), n);
            solids[0] = std::move(target);
            auto dr = detail::boolean_combine(
                solids, detail::BoolOp::Difference, node_index(doc, n));
            if (!dr.ok) {
                warnings.push_back({
                    std::string("cut: freeform subtract failed: ") + dr.error,
                    n.source });
                return std::move(solids[0]);
            }
            return std::move(dr.mesh);
        }
        default:
            // Only <helix> gets here: eval_node sends nothing else.
            warnings.push_back({
                "helix: draws nothing by itself; it is the path of a <sweep>,"
                " so put it in one beside a profile", n.source });
            return {};
    }
}

CADML_NOINLINE void report_empty_operand(const Node& n, const Node& child,
                                         Diagnostics& warnings)
{
    warnings.push_back({
        n.type == NodeType::Difference
            ? "difference: the first shape is empty, so there is nothing to"
              " cut from"
            : "intersect: a shape in it is empty, so the result is empty",
        child.source });
}

// 3D dispatch. The evaluation recurses through here once for each element
// inside another, and a program's stack may be small (1 MB on Windows, half
// that in a thread on macOS). So this keeps next to nothing on the stack:
// it evaluates the children, and build_3d does the work once they are done.
FlatMesh eval_3d(const Document& doc, const Node& n,
                  ExpressionEvaluator& e,
                  Diagnostics& warnings,
                  FlatMeshCache* cache,
                  int depth)
{
    std::vector<FlatMesh> solids;
    const bool intersect  = n.type == NodeType::Intersect;
    const bool difference = n.type == NodeType::Difference;
    if (intersect || difference || n.type == NodeType::Union ||
        n.type == NodeType::Hull || n.type == NodeType::Cut ||
        n.type == NodeType::Chamfer || n.type == NodeType::Fillet) {
        bool first = true;
        for (auto& child : doc.children(node_index(doc, n))) {
            if (child.dead || child.type == NodeType::Param ||
                child.type == NodeType::Port) {
                continue;
            }
            const auto errors_before = warnings.errors();
            FlatMesh sub = eval_node(doc, child, e, warnings, cache, depth);
            // Nothing minus a cutter is nothing, and so is what a shape
            // shares with nothing. Leaving the empty child out would
            // turn the next one into the result.
            if (sub.vertices.empty() &&
                (intersect || (difference && first))) {
                // Its own error has said why it is empty.
                if (warnings.errors() == errors_before) {
                    report_empty_operand(n, child, warnings);
                }
                return {};
            }
            first = false;
            if (!sub.vertices.empty()) solids.push_back(std::move(sub));
        }
    }
    return build_3d(doc, n, e, warnings, std::move(solids));
}

// Siblings make one solid.
CADML_NOINLINE FlatMesh join_siblings(std::vector<FlatMesh> solids,
                                      const Document& doc, const Node& parent,
                                      Diagnostics& warnings)
{
    auto joined = join_solids(std::move(solids), doc, parent);
    if (!joined.ok) {
        warnings.push_back({
            "shapes in this element overlap but could not be joined into one"
            " solid (" + joined.error + "); its volume counts the overlap"
            " twice", parent.source, /*advisory=*/true });
    }
    return std::move(joined.mesh);
}

// Walk a node's children and union every geometry-producing result.
// Shared by eval_part, eval_group, and eval_instance; routes per-child
// through eval_node so the dispatch table lives in one place.
FlatMesh eval_geometry_children(const Document& doc, const Node& parent,
                                  ExpressionEvaluator& e,
                                  Diagnostics& warnings,
                                  FlatMeshCache* cache,
                                  int depth)
{
    std::vector<FlatMesh> solids;
    for (auto& child : doc.children(node_index(doc, parent))) {
        if (child.dead) continue;
        FlatMesh sub = eval_node(doc, child, e, warnings, cache, depth);
        if (!sub.vertices.empty()) solids.push_back(std::move(sub));
    }
    return join_siblings(std::move(solids), doc, parent, warnings);
}

CADML_NOINLINE Mat4 group_transform(const Node& group_node,
                                    ExpressionEvaluator& e,
                                    Diagnostics& warnings)
{
    const auto subbed = substitute_transform_exprs(
        std::get<GroupAttrs>(group_node.attrs).transform, e,
        group_node.source, warnings);
    return parse_transform_string(subbed, group_node.source, warnings);
}

// <group transform="..."> — evaluate children, then apply the
// transform to the result mesh (vertices + normals).
FlatMesh eval_group(const Document& doc, const Node& group_node,
                     ExpressionEvaluator& e,
                     Diagnostics& warnings,
                     FlatMeshCache* cache,
                     int depth)
{
    const auto& ga = std::get<GroupAttrs>(group_node.attrs);
    if (ga.transform.empty()) {
        return eval_geometry_children(doc, group_node, e, warnings, cache,
                                      depth);
    }
    const Mat4 M = group_transform(group_node, e, warnings);
    // Curves inside are faceted for the size they have once scaled.
    const FrameGuard frame(M);
    FlatMesh inner = eval_geometry_children(doc, group_node, e, warnings,
                                              cache, depth);
    apply_transform_to_mesh(inner, M);
    return inner;
}

// <svg> — coordinate-frame wrapper for pasted SVG content. SVG's
// y-down convention puts +y on screen as -y in CADML's y-up math
// space; we apply scale(1, -1, 1) to descendant geometry so a
// pasted snippet renders right-side-up (matching how the SVG
// looked in its source). Per-polygon winding canonicalisation
// (`ensure_ccw` in extrude_linear / revolve) plus the negative-
// determinant winding flip in `apply_transform_to_mesh` together
// keep face orientation outward through the y-flip.
//
// Nested <svg> composes naturally — two flips compose to identity
// (det = +1, no winding flip), so an <svg> inside <svg> renders
// in the original CADML orientation. Useful pattern for
// re-orienting an authored CADML snippet inside an SVG paste.
//
// `<svg>` carries no authored attributes today; future revisions
// may add `viewBox` for SVG-units-to-mm mapping.
// Thread-local depth counter for "are we inside an <svg> block?" —
// used to suppress the CW-polygon warning for content inside <svg>
// (where SVG-pasted polygons are EXPECTED to be CW in math y-up).
// Engine evaluation is single-threaded today (per the FlatMeshCache
// header), so a thread_local counter is well-defined.
thread_local int g_svg_depth = 0;

struct SvgDepthGuard {
    SvgDepthGuard()  noexcept { ++g_svg_depth; }
    ~SvgDepthGuard() noexcept { --g_svg_depth; }
    SvgDepthGuard(const SvgDepthGuard&) = delete;
    SvgDepthGuard& operator=(const SvgDepthGuard&) = delete;
};

bool inside_svg_frame() noexcept { return g_svg_depth > 0; }

FlatMesh eval_svg(const Document& doc, const Node& svg_node,
                   ExpressionEvaluator& e,
                   Diagnostics& warnings,
                   FlatMeshCache* cache,
                   int depth)
{
    SvgDepthGuard guard;
    const Mat4 flip = Mat4::scaling(1, -1, 1);
    const FrameGuard frame(flip);
    FlatMesh inner = eval_geometry_children(doc, svg_node, e, warnings,
                                              cache, depth);
    apply_transform_to_mesh(inner, flip);
    return inner;
}

// Bind <param> children of `part_node` into `e`. If a default
// expression throws (div-by-zero, undefined identifier, …) surface the
// rich message as a warning so the user knows why a downstream
// expression references an unbound param. always_an_error
// finds division and modulo by zero in it.
void bind_part_params(const Document& doc, const Node& part_node,
                       ExpressionEvaluator& e,
                       Diagnostics& warnings)
{
    for (auto& child : doc.children(node_index(doc, part_node))) {
        if (child.dead) continue;
        if (child.type != NodeType::Param) continue;
        const auto& pa = std::get<ParamAttrs>(child.attrs);
        std::vector<ExpressionError> errs;
        if (auto v = e.evaluate_number(pa.value_expr, child.source, errs)) {
            e.set_param(pa.name, *v);
        } else if (!errs.empty()) {
            warnings.push_back({
                "param `" + shown(pa.name) +
                "` default expression `" + shown(pa.value_expr) +
                "` failed: " + errs.front().message,
                child.source });
        }
    }
}

FlatMesh eval_part(const Document& doc, const Node& part_node,
                    Diagnostics& warnings,
                    FlatMeshCache* cache)
{
    ExpressionEvaluator e;
    bind_part_params(doc, part_node, e, warnings);
    return eval_geometry_children(doc, part_node, e, warnings, cache,
                                  /*depth=*/0);
}

// Def names are unique across the document: the bundler gives each imported
// def its own (`arm.bolt`) and points instances at it.
std::int64_t resolve_def_for_instance(const Document& doc,
                                        const Node& inst_node)
{
    const auto it = doc.defs.find(std::get<InstanceAttrs>(inst_node.attrs).ref_name);
    if (it == doc.defs.end()) return -1;
    return static_cast<std::int64_t>(it->second);
}

// <my-part-name [k="v" ...]/> — bare instance dispatch.
//
// Two-stage scope handling:
//   1. Override expressions evaluate in the CALLER's scope so that
//      `<plate size="{outer * 2}"/>` can reference caller params. The
//      caller's ExpressionEvaluator (`caller_scope`) is used here.
//   2. The def's body evaluates in a FRESH scope built from:
//        a. the def's own <param> children (defaults),
//        b. then override RESULTS (numeric, post-eval) shadow them.
//      The caller's scope is NOT visible inside the def — defs have
//      their own scope per the CADML spec (defs are reusable, scope
//      is local).
//
// Recursion guard: `depth` is incremented per nested instance and
// short-circuits at kMaxInstanceDepth so self-referential defs
// don't stack-overflow (`<def name="A"><A/></def>`).
//
// Source attribution note: triangles produced by an
// instance are attributed to the def's internal nodes (extrude,
// revolve, etc.), not the instance node. Click-to-source from a
// rendered triangle jumps to the def's geometry, not the
// instantiation site. This is the right default — the geometry is
// authored at the def. Future work could carry both via a separate
// channel if highlighting wants it.
//
// An override of a param the def does not declare, and an element written
// inside an instance, have no effect here; the compiler reports both.
FlatMesh eval_instance(const Document& doc, const Node& inst_node,
                        ExpressionEvaluator& caller_scope,
                        Diagnostics& warnings,
                        FlatMeshCache* cache,
                        int depth)
{
    const auto& ia = std::get<InstanceAttrs>(inst_node.attrs);

    if (depth >= kMaxInstanceDepth) {
        over_limit("instance `" + shown(ia.ref_name) + "`: defs are used"
                   " inside each other more than " +
                   std::to_string(kMaxInstanceDepth) + " deep; a def may"
                   " not use itself", inst_node);
    }

    const auto def_resolved = resolve_def_for_instance(doc, inst_node);
    if (def_resolved < 0) {
        std::string msg =
            "instance `" + ia.ref_name + "` references unknown def";
        // The likely authoring mistake behind an unknown ref that matches
        // a NEWER spec's built-in (e.g. <stl> in a `version 0.1` file,
        // where §15.2 pinning keeps the name unreserved) is an outdated
        // version declaration — say so.
        if (const auto since = builtin_since(ia.ref_name);
            since && spec_version_from_string(doc.meta.version) < *since) {
            msg += " — `" + ia.ref_name + "` is a built-in element since"
                   " spec version " + to_string(*since) + "; this document"
                   " declares `version " + doc.meta.version + "`";
        }
        warnings.push_back({ std::move(msg), inst_node.source });
        return {};
    }
    const auto def_idx = static_cast<std::uint32_t>(def_resolved);
    const auto& def_node = doc.nodes[def_idx];
    if (def_node.dead) return {};   // defensive — shouldn't happen

    // Stage 1: evaluate override expressions in the CALLER's scope.
    // std::map (sorted) so the cache key is canonical regardless of
    // the param_overrides hash-map iteration order.
    std::map<std::string, double> override_values;
    for (const auto& [name, expr] : ia.param_overrides) {
        std::vector<ExpressionError> errs;
        auto v = caller_scope.evaluate_number(expr, inst_node.source, errs);
        if (!v) {
            warnings.push_back({
                "instance `" + shown(ia.ref_name) +
                "`: cannot evaluate override `" + shown(name + "=" + expr) +
                "` in caller scope", inst_node.source });
            continue;
        }
        override_values.emplace(name, *v);
    }

    // Cache key uses the def's CANONICAL name (the host-level qualified
    // entry from doc.defs, not the local ref_name) so two different
    // call sites that resolve to the same def share the same cache
    // entry. Pull it from the resolved def's attrs.
    const std::string canonical_def_name =
        (def_node.type == NodeType::Def)  ? std::get<DefAttrs>(def_node.attrs).name
      : (def_node.type == NodeType::Part) ? std::get<PartAttrs>(def_node.attrs).name
                                           : ia.ref_name;

    // What a def draws depends on the scale it is drawn at, which sets
    // its facets.
    if (cache) {
        override_values.emplace("", g_run.scale);
        const auto* hit = FlatMeshCacheAccess::lookup(
            *cache, canonical_def_name, override_values);
        override_values.erase("");
        if (hit) return *hit;     // copy out — caller may transform/merge
    }
    const auto diagnostics_before = warnings.reports();

    // Stage 2: build the def's scope in declaration order, an override in
    // place of its param's default, so params derived from it follow.
    // Same diagnostic propagation as eval_part above so a
    // div-by-zero in a def's param default surfaces.
    ExpressionEvaluator def_scope;
    for (auto& child : doc.children(def_idx)) {
        if (child.dead) continue;
        if (child.type != NodeType::Param) continue;
        const auto& pa = std::get<ParamAttrs>(child.attrs);
        if (const auto o = override_values.find(pa.name);
            o != override_values.end()) {
            def_scope.set_param(pa.name, o->second);
            continue;
        }
        std::vector<ExpressionError> errs;
        if (auto v = def_scope.evaluate_number(pa.value_expr, child.source, errs)) {
            def_scope.set_param(pa.name, *v);
        } else if (!errs.empty()) {
            warnings.push_back({
                "param `" + shown(pa.name) +
                "` default expression `" + shown(pa.value_expr) +
                "` failed: " + errs.front().message,
                child.source });
        }
    }
    for (const auto& [name, val] : override_values) {
        def_scope.set_param(name, val);
    }

    auto mesh = eval_geometry_children(doc, def_node, def_scope, warnings,
                                         cache, depth + 1);
    // A hit reports nothing, so only what was built without a word is kept.
    if (cache && warnings.reports() == diagnostics_before) {
        override_values.emplace("", g_run.scale);
        FlatMeshCacheAccess::store(*cache, canonical_def_name,
                                     override_values, mesh);
    }
    return mesh;
}

// Visit `root` and everything below it in document order, going from an
// instance into its def (each def once), until `found` returns true. The
// document may nest far deeper than the stack allows, so this keeps its
// own.
template <typename Found>
void walk_drawn(const Document& doc, const Node& root, Found&& found) {
    std::unordered_set<std::uint32_t> visited_defs;
    std::vector<std::uint32_t> pending{ node_index(doc, root) };
    while (!pending.empty()) {
        const std::uint32_t index = pending.back();
        pending.pop_back();
        const Node& n = doc.nodes[index];
        if (found(n)) return;
        const auto first = static_cast<std::ptrdiff_t>(pending.size());
        const auto add_children = [&](std::uint32_t parent) {
            for (const auto& c : doc.children(parent)) {
                if (!c.dead) pending.push_back(node_index(doc, c));
            }
        };
        if (n.type == NodeType::Instance) {
            const auto it = doc.defs.find(
                std::get<InstanceAttrs>(n.attrs).ref_name);
            if (it != doc.defs.end() &&
                doc.nodes[it->second].type == NodeType::Def &&
                visited_defs.insert(it->second).second) {
                if (found(doc.nodes[it->second])) return;
                add_children(it->second);
            }
        }
        add_children(index);
        std::reverse(pending.begin() + first, pending.end());
    }
}

// The colour of a part that declares none: the first `fill` of a 2D
// primitive below it, or the colour the bundler left on the def of an
// imported `<part color>`, whichever comes first. Names such as "red" are
// resolved later, in parse_color_rgba.
std::string first_descendant_fill(const Document& doc, const Node& root) {
    std::string colour;
    walk_drawn(doc, root, [&](const Node& n) {
        std::visit([&](const auto& a) {
            using A = std::decay_t<decltype(a)>;
            if constexpr (std::is_same_v<A, CircleAttrs> ||
                          std::is_same_v<A, RectAttrs>   ||
                          std::is_same_v<A, PathAttrs>) {
                colour = a.fill;
            } else if constexpr (std::is_same_v<A, DefAttrs>) {
                colour = a.color;
            }
        }, n.attrs);
        return !colour.empty();
    });
    return colour;
}

// The texture of a part that declares none: that of the first def below
// it which carries one, as the bundler leaves on the def of an imported
// `<part texture>`.
const TextureAttrs* first_descendant_def_texture(const Document& doc,
                                                  const Node& root) {
    const TextureAttrs* texture = nullptr;
    walk_drawn(doc, root, [&](const Node& n) {
        if (n.type != NodeType::Def) return false;
        const auto& da = std::get<DefAttrs>(n.attrs);
        if (!da.texture.empty()) texture = &da.texture;
        return texture != nullptr;
    });
    return texture;
}

// Decode a resolved TextureAttrs into the renderer-facing PartTexture.
// `scale_expr` is evaluated in the part's param scope; an unset or
// non-positive scale falls back to the mesh's largest AABB extent (1.0
// for an empty mesh) so consumers always receive a usable tile size.
// Returns nullopt (with a warning) when the image cannot be delivered.
std::optional<PartTexture> resolve_part_texture(const Document& doc,
                                                const Node& part_node,
                                                const TextureAttrs& t,
                                                const FlatMesh& mesh,
                                                Diagnostics& warnings)
{
    if (t.data.empty()) {
        warnings.push_back({
            t.src.empty()
                ? "texture: no image — set `texture-data` (base64 image)"
                  " or a `texture` path the bundler can resolve"
                : "texture: `texture=\"" + shown(t.src) + "\"` was not embedded;"
                  " compile the document so the bundler inlines the file",
            part_node.source });
        return std::nullopt;
    }
    if (t.type != "image/png" && t.type != "image/jpeg") {
        warnings.push_back({
            t.type.empty()
                ? std::string("texture: `texture-data` has no `texture-type`")
                : "texture: unsupported `texture-type` `" + shown(t.type) +
                  "` (image/png or image/jpeg)",
            part_node.source });
        return std::nullopt;
    }
    auto bytes = base64_decode(t.data);
    if (!bytes || bytes->empty()) {
        warnings.push_back({ "texture: `texture-data` is not valid base64",
                             part_node.source });
        return std::nullopt;
    }

    double scale = 0;
    if (!t.scale_expr.empty()) {
        ExpressionEvaluator e;
        bind_part_params(doc, part_node, e, warnings);
        scale = eval_num(e, t.scale_expr, part_node.source, warnings,
                         "texture-scale");
        if (!(scale > 0)) {
            warnings.push_back({
                "texture: `texture-scale` must be positive (got `" +
                shown(t.scale_expr) + "`); using the part's extent instead",
                part_node.source, /*advisory=*/true });
            scale = 0;
        }
    }
    if (!(scale > 0)) {
        double extent = 0;
        if (!mesh.vertices.empty()) {
            Vec3 lo = mesh.vertices.front(), hi = lo;
            for (const auto& v : mesh.vertices) {
                lo.x = std::min(lo.x, v.x); hi.x = std::max(hi.x, v.x);
                lo.y = std::min(lo.y, v.y); hi.y = std::max(hi.y, v.y);
                lo.z = std::min(lo.z, v.z); hi.z = std::max(hi.z, v.z);
            }
            extent = std::max({ hi.x - lo.x, hi.y - lo.y, hi.z - lo.z });
        }
        scale = extent > 0 ? extent : 1.0;
    }

    return PartTexture{ t.type, std::move(*bytes), scale };
}

void collect_parts(const Document& doc, FlatEvalResult& out,
                    Diagnostics& warnings, FlatMeshCache* cache)
{
    for (const auto& n : doc.nodes) {
        if (n.dead) continue;
        if (n.type != NodeType::Part) continue;
        // Only top-level <part> elements count as renderable outputs.
        // A <part> nested inside a <def> is malformed authoring (defs
        // hold reusable geometry, not parts) — we ignore it here; the
        // parser/bundler is responsible for catching it upstream.
        if (n.parent != NO_NODE) continue;
        const auto& pa = std::get<PartAttrs>(n.attrs);
        // Color resolution order:
        //   1. Explicit `<part color="...">`.
        //   2. First non-empty `fill="..."` on a 2D primitive
        //      descendant — convention for SVG-pasted content where
        //      the author left fills on the source shapes instead of
        //      hand-authoring a part-level color.
        //   3. Empty (the renderer falls back to its default).
        std::string color = pa.color;
        if (color.empty()) {
            color = first_descendant_fill(doc, n);
        }
        const auto warnings_before = warnings.reports();
        FlatEvalResult::Part part{ pa.name, color,
                                   eval_part(doc, n, warnings, cache),
                                   std::nullopt };
        // An empty result without a word is the hardest mistake to find.
        if (part.mesh.vertices.empty() &&
            warnings.reports() == warnings_before) {
            for (const auto& child : doc.children(node_index(doc, n))) {
                if (child.dead || child.type == NodeType::Param ||
                    child.type == NodeType::Port) {
                    continue;
                }
                warnings.push_back({
                    "part `" + shown(pa.name) + "` is empty: its shapes have no"
                    " size, or nothing is left after cutting", n.source });
                break;
            }
        }
        // Texture resolution order mirrors colour: the part's own
        // `texture`, else the one carried by an instanced def.
        const TextureAttrs* tex = pa.texture.empty()
            ? first_descendant_def_texture(doc, n) : &pa.texture;
        if (tex) {
            part.texture = resolve_part_texture(doc, n, *tex, part.mesh,
                                                warnings);
        }
        out.parts.push_back(std::move(part));
    }
}

}  // namespace

FlatEvalResult evaluate_flat(const Document& doc, const EvalOptions& opts) {
    FlatEvalResult result;

    validate_boundary(doc, result.errors);
    if (!result.ok()) return result;

    Diagnostics warnings(doc);
    g_run = {};
    g_run.limits = opts.limits;
    g_run.cancel = opts.cancel;
    if (opts.cache) FlatMeshCacheAccess::begin(*opts.cache, doc);
    try {
        collect_parts(doc, result, warnings, opts.cache);

        // Per-node world transforms — populated by re-walking the doc
        // with the same parse + substitute logic the eval recursion
        // uses. Independent pass keeps the eval recursion uncluttered.
        result.node_world_transforms = accumulated_transforms(doc, warnings);
    } catch (const LimitExceeded& limit) {
        result.parts.clear();
        result.errors.push_back(limit.error);
    } catch (const std::bad_alloc&) {
        result.parts.clear();
        result.errors.push_back({
            "this document needs more memory than there is", {} });
    } catch (const std::length_error&) {
        result.parts.clear();
        result.errors.push_back({
            "this document needs more memory than there is", {} });
    }

    warnings.take(result.errors, result.warnings);
    return result;
}

// Walk a part subtree binding its <param> children into a fresh
// evaluator (mirrors eval_part), then recurse over <group transform>
// children to accumulate transforms.
namespace {
void walk_part_for_transforms(const Document& doc,
                                std::uint32_t part_root,
                                Mat4 root_world,
                                std::unordered_map<std::uint32_t, Mat4>& out,
                                Diagnostics& warnings)
{
    if (part_root == NO_NODE || part_root >= doc.nodes.size()) return;
    const auto& part = doc.nodes[part_root];
    out[part_root] = root_world;

    ExpressionEvaluator e;
    // Both <part> and <def> can host their own <param> scope.
    // Defs are visited so that flat_holes' def-internal <circle>
    // nodes get a world transform too.
    if (part.type == NodeType::Part || part.type == NodeType::Def) {
        for (auto& cn : doc.children(part_root)) {
            if (cn.dead || cn.type != NodeType::Param) continue;
            const auto& pa = std::get<ParamAttrs>(cn.attrs);
            std::vector<ExpressionError> errs;
            if (auto v = e.evaluate_number(pa.value_expr, cn.source, errs)) {
                e.set_param(pa.name, *v);
            } else if (!errs.empty()) {
                // Same diagnostic propagation as eval_part /
                // eval_instance so the world-transform walk's
                // unbound params get a user-visible explanation.
                warnings.push_back({
                    "param `" + shown(pa.name) +
                    "` default expression `" + shown(pa.value_expr) +
                    "` failed: " + errs.front().message,
                    cn.source });
            }
        }
    }

    // Iterative DFS within this part's subtree. Use doc.children()
    // consistently — same idiom every other engine pass uses.
    struct Frame { std::uint32_t node_idx; Mat4 parent_world; };
    std::vector<Frame> stack;
    for (auto& cn : doc.children(part_root)) {
        stack.push_back({node_index(doc, cn), root_world});
    }
    while (!stack.empty()) {
        const Frame f = stack.back(); stack.pop_back();
        if (f.node_idx == NO_NODE || f.node_idx >= doc.nodes.size()) continue;
        const auto& n = doc.nodes[f.node_idx];
        if (n.dead) continue;

        Mat4 local = Mat4::identity();
        if (n.type == NodeType::Group) {
            const auto& ga = std::get<GroupAttrs>(n.attrs);
            if (!ga.transform.empty()) {
                const auto subbed = substitute_transform_exprs(
                    ga.transform, e, n.source, warnings);
                local = parse_transform_string(
                    subbed, n.source, warnings);
            }
        }
        const Mat4 world = f.parent_world * local;
        out[f.node_idx] = world;

        for (auto& cn : doc.children(f.node_idx)) {
            stack.push_back({node_index(doc, cn), world});
        }
    }
}

std::unordered_map<std::uint32_t, Mat4>
accumulated_transforms(const Document& doc, Diagnostics& warnings) {
    std::unordered_map<std::uint32_t, Mat4> out;
    // Each Part / Def is its own param scope. Walk every reachable
    // Part or Def root and accumulate transforms from there. Other
    // root types get identity (they have no geometry).
    //
    // Defs are walked because flat_holes / flat_topology surface
    // node ids from inside def bodies — callers that hand those
    // ids to anchors / measure / hole-axis features must find a
    // world transform.
    for (std::uint32_t i = 0; i < doc.nodes.size(); ++i) {
        const auto& n = doc.nodes[i];
        if (n.dead) continue;
        if (n.parent != NO_NODE) continue;   // only top-level
        if (n.type == NodeType::Part || n.type == NodeType::Def) {
            walk_part_for_transforms(doc, i, Mat4::identity(),
                                       out, warnings);
        } else {
            out[i] = Mat4::identity();
        }
    }
    return out;
}
}  // namespace

std::unordered_map<std::uint32_t, Mat4>
accumulated_transforms(const Document& doc,
                        std::vector<FlatEvalError>& warnings) {
    Diagnostics found(doc);
    auto out = accumulated_transforms(doc, found);
    found.take(warnings, warnings);
    return out;
}

}  // namespace cadml::engine
