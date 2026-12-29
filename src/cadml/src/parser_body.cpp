// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/parser.hpp>

#include <cadml/expression.hpp>
#include <cadml/text.hpp>

#include "parser_checks.hpp"

#include <pugixml.hpp>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ios>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_set>

namespace cadml {

namespace {

// ─── Source location ─────────────────────────────────────────────────────

struct LineCol {
    std::uint32_t line = 1;
    std::uint32_t column = 1;
};

// Precomputed line-start offsets for O(log N) line-col lookup. Built once
// per body parse; used by every node's source-range computation.
struct LineIndex {
    std::vector<std::uint32_t> line_starts;  // byte offset of each line start
    std::uint32_t              base_line = 1; // line number for line_starts[0]

    static LineIndex build(std::string_view body, std::uint32_t base) {
        LineIndex idx;
        idx.base_line = base;
        idx.line_starts.reserve(body.size() / 40 + 1);
        idx.line_starts.push_back(0);
        for (std::size_t i = 0; i < body.size(); ++i) {
            if (body[i] == '\n') {
                idx.line_starts.push_back(static_cast<std::uint32_t>(i + 1));
            }
        }
        return idx;
    }

    LineCol locate(std::ptrdiff_t offset) const {
        if (offset < 0) return { base_line, 1 };
        // Binary-search for the largest line-start ≤ offset.
        const auto target = static_cast<std::uint32_t>(offset);
        auto it = std::upper_bound(line_starts.begin(), line_starts.end(), target);
        if (it == line_starts.begin()) return { base_line, 1 };
        --it;
        const auto line_idx = static_cast<std::uint32_t>(it - line_starts.begin());
        return { base_line + line_idx,
                 static_cast<std::uint32_t>(target - *it + 1) };
    }
};

// Construct a SourceRange for a pugi::xml_node. pugixml's `offset_debug`
// returns the byte offset into the wrapped source; subtract the synthetic-
// root prefix length to get the offset into the user's body text.
SourceRange make_range(const pugi::xml_node& n,
                        const LineIndex& idx,
                        std::size_t prefix_len,
                        SourceFileId file_id) {
    SourceRange r;
    r.file = file_id;
    const auto raw_offset = n.offset_debug();
    const auto rel = (raw_offset < (std::ptrdiff_t)prefix_len)
                         ? std::ptrdiff_t{0}
                         : raw_offset - (std::ptrdiff_t)prefix_len;
    const auto lc = idx.locate(rel);
    r.line = lc.line;
    r.column = lc.column;
    return r;
}

// ─── Attribute helpers ───────────────────────────────────────────────────

// Pull an attribute value as std::string (empty if absent).
std::string attr(const pugi::xml_node& n, const char* name) {
    return n.attribute(name).value();
}

// Pull an attribute, applying a default if absent.
std::string attr_or(const pugi::xml_node& n, const char* name,
                     std::string_view default_value) {
    auto v = n.attribute(name);
    if (!v) return std::string(default_value);
    return v.value();
}

// Pull a boolean attribute. Accepts true/false (lowercase).
bool attr_bool(const pugi::xml_node& n, const char* name, bool default_value) {
    auto v = n.attribute(name);
    if (!v) return default_value;
    std::string s = v.value();
    return s == "true" || s == "1";
}

// Set of reserved attribute names on instance elements (Section 6.7).
// `src` is structural metadata (the bundler's source-map back-pointer);
// without it on this list a re-parsed `.fcadml` treats `src="0:5:2"`
// as a user-authored param override and validation rejects every
// instance whose def doesn't declare a `src` param. That broke
// cadml_compile's documented idempotence on flat input (spec §10.7).
bool is_reserved_instance_attr(std::string_view name) {
    return name == "id" || name == "at" || name == "port" || name == "src";
}

// ─── Per-element attribute extraction ────────────────────────────────────

// Shared by <part> and <def>: the four `texture*` attributes of spec 0.3
// §5.1. Read unconditionally — an older-spec document that carries them
// is diagnosed by the bundler (§15.2), where the error can name the
// version to bump, rather than silently dropped here.
TextureAttrs build_texture_attrs(const pugi::xml_node& n) {
    TextureAttrs t;
    t.src        = attr(n, "texture");
    t.data       = attr(n, "texture-data");
    t.type       = attr(n, "texture-type");
    t.scale_expr = attr(n, "texture-scale");
    return t;
}

NodeAttrs build_part_attrs(const pugi::xml_node& n) {
    PartAttrs a;
    a.name    = attr(n, "name");
    a.color   = attr(n, "color");
    a.texture = build_texture_attrs(n);
    return a;
}

NodeAttrs build_def_attrs(const pugi::xml_node& n) {
    DefAttrs a;
    a.name    = attr(n, "name");
    a.color   = attr(n, "color");
    a.texture = build_texture_attrs(n);
    return a;
}

NodeAttrs build_assembly_attrs(const pugi::xml_node& n) {
    AssemblyAttrs a;
    a.name = attr(n, "name");
    return a;
}

NodeAttrs build_connect_attrs(const pugi::xml_node& n) {
    ConnectAttrs a;
    a.a = attr(n, "a");
    a.b = attr(n, "b");
    // `allow-interference="true"` opts the connected pair out of the
    // `cadml_check` interference report. Any value other than "true"
    // (including missing) leaves the default `false`. Other booleans
    // (`yes`, `1`) are intentionally NOT accepted — keep the spec
    // surface narrow.
    a.allow_interference = (attr(n, "allow-interference") == "true");
    return a;
}

NodeAttrs build_port_attrs(const pugi::xml_node& n) {
    PortAttrs a;
    a.name           = attr(n, "name");
    a.position_expr  = attr(n, "position");
    a.normal_expr    = attr(n, "normal");
    a.up_expr        = attr(n, "up");
    return a;
}

NodeAttrs build_group_attrs(const pugi::xml_node& n) {
    GroupAttrs a;
    a.id        = attr(n, "id");
    a.transform = attr(n, "transform");
    a.color     = attr(n, "color");
    return a;
}

NodeAttrs build_script_attrs(const pugi::xml_node& n) {
    ScriptAttrs a;
    a.lang   = attr_or(n, "lang", "lua");
    // A script holding `]]>` is written as several CDATA sections.
    for (auto child = n.first_child(); child; child = child.next_sibling()) {
        if (child.type() == pugi::node_pcdata ||
            child.type() == pugi::node_cdata) {
            a.source += child.value();
        }
    }
    a.source = without_control_characters(a.source);
    return a;
}

NodeAttrs build_for_attrs(const pugi::xml_node& n) {
    ForAttrs a;
    a.var         = attr(n, "var");
    a.from_expr   = attr(n, "from");
    a.to_expr     = attr(n, "to");
    a.steps_expr  = attr(n, "steps");
    a.values      = attr(n, "values");
    return a;
}

// Pull SVG-style fill / stroke into the FillStrokeAttrs base. We
// keep the raw string verbatim — colour-name → "#rrggbb" canonicalisation
// happens later in the engine where the central colour parser lives.
template <class A>
void read_fill_stroke(A& a, const pugi::xml_node& n) {
    a.fill   = attr(n, "fill");
    a.stroke = attr(n, "stroke");
}

NodeAttrs build_circle_attrs(const pugi::xml_node& n) {
    CircleAttrs a;
    a.cx_expr       = attr_or(n, "cx", "0");
    a.cy_expr       = attr_or(n, "cy", "0");
    a.r_expr        = attr(n, "r");
    a.segments_expr = attr(n, "segments");
    read_fill_stroke(a, n);
    return a;
}

NodeAttrs build_rect_attrs(const pugi::xml_node& n) {
    RectAttrs a;
    a.x_expr      = attr_or(n, "x", "0");
    a.y_expr      = attr_or(n, "y", "0");
    a.width_expr  = attr(n, "width");
    a.height_expr = attr(n, "height");
    a.rx_expr     = attr_or(n, "rx", "0");
    a.ry_expr     = attr(n, "ry");  // empty defaults to rx
    read_fill_stroke(a, n);
    return a;
}

NodeAttrs build_path_attrs(const pugi::xml_node& n) {
    PathAttrs a;
    a.d = attr(n, "d");
    read_fill_stroke(a, n);
    return a;
}

NodeAttrs build_sketch_attrs(const pugi::xml_node& n) {
    SketchAttrs a;
    a.plane         = attr_or(n, "plane",    "xy");
    a.origin_expr   = attr_or(n, "origin",   "0 0 0");
    a.rotation_expr = attr_or(n, "rotation", "0");
    a.normal_expr   = attr(n, "normal");
    return a;
}

NodeAttrs build_extrude_attrs(const pugi::xml_node& n) {
    ExtrudeAttrs a;
    a.height_expr    = attr(n, "height");
    a.scale_expr     = attr_or(n, "scale", "1");
    a.draft_expr     = attr_or(n, "draft", "0");
    a.symmetric      = attr_bool(n, "symmetric", false);
    a.direction_expr = attr_or(n, "direction", "+z");
    return a;
}

NodeAttrs build_revolve_attrs(const pugi::xml_node& n) {
    RevolveAttrs a;
    a.axis          = attr(n, "axis");
    a.angle_expr    = attr_or(n, "angle", "360");
    a.segments_expr = attr_or(n, "segments", "");
    return a;
}

NodeAttrs build_helix_attrs(const pugi::xml_node& n) {
    HelixAttrs a;
    a.radius_expr = attr(n, "radius");
    a.pitch_expr  = attr(n, "pitch");
    a.turns_expr  = attr(n, "turns");
    a.taper_expr  = attr_or(n, "taper", "0");
    a.direction   = attr_or(n, "direction", "ccw");
    return a;
}

NodeAttrs build_stl_attrs(const pugi::xml_node& n, bool compiled) {
    StlAttrs a;
    // In compiler output the mesh is in `data`, and `src` is the position
    // in the source that every element carries, not a file to read.
    if (!compiled) a.src = attr(n, "src");
    a.data     = attr(n, "data");
    a.encoding = attr_or(n, "encoding", "base64");
    return a;
}

NodeAttrs build_fillet_attrs(const pugi::xml_node& n) {
    FilletAttrs a;
    a.radius_expr = attr(n, "radius");
    a.select      = attr_or(n, "select", "all");
    return a;
}

NodeAttrs build_chamfer_attrs(const pugi::xml_node& n) {
    ChamferAttrs a;
    a.distance_expr = attr(n, "distance");
    a.angle_expr    = attr_or(n, "angle", "45");
    a.select        = attr_or(n, "select", "all");
    return a;
}

NodeAttrs build_shell_attrs(const pugi::xml_node& n) {
    ShellAttrs a;
    a.thickness_expr = attr(n, "thickness");
    a.open           = attr(n, "open");
    return a;
}

NodeAttrs build_cut_attrs(const pugi::xml_node& n) {
    CutAttrs a;
    a.face       = attr(n, "face");
    a.type       = attr(n, "type");
    a.angle_expr = attr(n, "angle");
    a.miter_expr = attr(n, "miter");
    a.bevel_expr = attr(n, "bevel");
    return a;
}

NodeAttrs build_pattern_attrs(const pugi::xml_node& n) {
    PatternAttrs a;
    a.type         = attr(n, "type");
    a.count_expr   = attr(n, "count");
    a.axis         = attr_or(n, "axis", "z");
    a.spacing_expr = attr(n, "spacing");
    a.angle_expr   = attr_or(n, "angle", "360");
    return a;
}

NodeAttrs build_param_attrs(const pugi::xml_node& n) {
    ParamAttrs a;
    a.name       = attr(n, "name");
    a.value_expr = attr(n, "value");
    // min/max are strict numeric literals — bad input is left empty
    // here and surfaces as a Schema error in parser_body's caller
    // (build_node_attrs validates the result).
    auto min_attr = n.attribute("min");
    auto max_attr = n.attribute("max");
    if (min_attr) a.min = parse_double_strict(min_attr.value());
    if (max_attr) a.max = parse_double_strict(max_attr.value());
    return a;
}

NodeAttrs build_sources_attrs(const pugi::xml_node&) { return SourcesAttrs{}; }

// Ids index `Document::source_files`, so a file must not be able to pick
// one that is negative, overflows, or makes the table huge.
constexpr std::uint32_t kMaxSourceFiles = 65536;

std::optional<std::uint32_t> parse_source_id(const std::string& text) {
    std::uint32_t id = 0;
    const char* const end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, id);
    if (ec != std::errc{} || ptr != end || id >= kMaxSourceFiles) {
        return std::nullopt;
    }
    return id;
}

NodeAttrs build_source_attrs(const pugi::xml_node& n) {
    SourceAttrs a;
    // A bad id becomes NO_FILE here and is reported by parse().
    a.id   = parse_source_id(attr(n, "id")).value_or(NO_FILE);
    a.path = attr(n, "path");
    a.hash = attr(n, "hash");
    a.version = attr(n, "version");
    return a;
}

NodeAttrs build_instance_attrs(const pugi::xml_node& n) {
    InstanceAttrs a;
    a.ref_name = n.name();
    a.id       = attr(n, "id");
    a.at       = attr(n, "at");
    a.port     = attr(n, "port");
    for (auto& ar : n.attributes()) {
        const std::string name = ar.name();
        if (is_reserved_instance_attr(name)) continue;
        a.param_overrides.emplace(name, ar.value());
    }
    return a;
}

NodeAttrs build_unknown_attrs(const pugi::xml_node& n) {
    UnknownAttrs a;
    a.raw_tag_name = n.name();
    for (auto& ar : n.attributes()) {
        a.raw_attrs.emplace_back(ar.name(), ar.value());
    }
    return a;
}

// Dispatch element name → NodeType + NodeAttrs.
struct TypedAttrs {
    NodeType  type;
    NodeAttrs attrs;
};

TypedAttrs classify(const pugi::xml_node& n, SpecVersion spec, bool compiled) {
    const std::string_view name = n.name();
    const NodeType bt = node_type_from_builtin_name(name, spec);

    if (bt == NodeType::Unknown) {
        // Identifier-like names are instance references; anything else
        // is an unknown element (parser-level error follows). A name
        // reserved only by a NEWER spec than this file declares lands
        // here too (§15.2 pinning) — it stays an ordinary instance
        // reference, resolvable against the file's own defs/imports.
        if (!name.empty() &&
            ((name[0] >= 'a' && name[0] <= 'z'))) {
            return { NodeType::Instance, build_instance_attrs(n) };
        }
        return { NodeType::Unknown, build_unknown_attrs(n) };
    }

    switch (bt) {
        case NodeType::Part:       return { bt, build_part_attrs(n) };
        case NodeType::Def:        return { bt, build_def_attrs(n) };
        case NodeType::Assembly:   return { bt, build_assembly_attrs(n) };
        case NodeType::Connect:    return { bt, build_connect_attrs(n) };
        case NodeType::Port:       return { bt, build_port_attrs(n) };
        case NodeType::Group:      return { bt, build_group_attrs(n) };
        case NodeType::Script:     return { bt, build_script_attrs(n) };
        case NodeType::For:        return { bt, build_for_attrs(n) };

        case NodeType::Circle:     return { bt, build_circle_attrs(n) };
        case NodeType::Rect:       return { bt, build_rect_attrs(n) };
        case NodeType::Path:       return { bt, build_path_attrs(n) };
        case NodeType::Sketch:     return { bt, build_sketch_attrs(n) };

        case NodeType::Extrude:    return { bt, build_extrude_attrs(n) };
        case NodeType::Revolve:    return { bt, build_revolve_attrs(n) };
        case NodeType::Sweep:      return { bt, SweepAttrs{} };
        case NodeType::Loft:       return { bt, LoftAttrs{} };
        case NodeType::Helix:      return { bt, build_helix_attrs(n) };

        case NodeType::Stl:        return { bt, build_stl_attrs(n, compiled) };

        case NodeType::Union:      return { bt, UnionAttrs{} };
        case NodeType::Difference: return { bt, DifferenceAttrs{} };
        case NodeType::Intersect:  return { bt, IntersectAttrs{} };
        case NodeType::Hull:       return { bt, HullAttrs{} };
        case NodeType::Svg:        return { bt, SvgAttrs{} };

        case NodeType::Fillet:     return { bt, build_fillet_attrs(n) };
        case NodeType::Chamfer:    return { bt, build_chamfer_attrs(n) };
        case NodeType::Shell:      return { bt, build_shell_attrs(n) };
        case NodeType::Cut:        return { bt, build_cut_attrs(n) };
        case NodeType::Pattern:    return { bt, build_pattern_attrs(n) };

        case NodeType::Param:      return { bt, build_param_attrs(n) };
        case NodeType::Sources:    return { bt, build_sources_attrs(n) };
        case NodeType::Source:     return { bt, build_source_attrs(n) };

        case NodeType::Instance:
        case NodeType::Unknown:
            // Should not reach here — handled above.
            break;
    }
    return { NodeType::Unknown, build_unknown_attrs(n) };
}

// ─── Attributes each element takes ───────────────────────────────────────

enum class Kind {
    Text,       // not checked here
    Number,     // one number: a literal or an expression
    Numbers,    // a list of them: a vector, a transform
    PathData,   // text that embeds `{...}` numbers
    Bool,       // `true` or `false`
    Name,       // a name the file declares, §2.8
    Color,
};

struct Attribute {
    std::string_view name;
    Kind             kind = Kind::Text;
    bool             required = false;
};

// The one list of what may and what must be written on a built-in
// element. `src`, and `iteration` on a group, belong to compiler output
// and are handled apart. An instance takes its def's params instead.
std::span<const Attribute> attributes_of(NodeType type) {
    using K = Kind;
    static constexpr Attribute kPart[] = {
        {"name", K::Name}, {"color", K::Color}, {"texture"},
        {"texture-data"}, {"texture-type"}, {"texture-scale", K::Number} };
    static constexpr Attribute kDef[] = {
        {"name", K::Name, true}, {"color", K::Color}, {"texture"},
        {"texture-data"}, {"texture-type"}, {"texture-scale", K::Number} };
    static constexpr Attribute kAssembly[] = { {"name", K::Name} };
    static constexpr Attribute kConnect[] = {
        {"a", K::Text, true}, {"b", K::Text, true},
        {"allow-interference", K::Bool} };
    static constexpr Attribute kPort[] = {
        {"name", K::Name, true}, {"position", K::Numbers, true},
        {"normal", K::Numbers, true}, {"up", K::Numbers} };
    static constexpr Attribute kGroup[] = {
        {"id", K::Name}, {"transform", K::Numbers}, {"color", K::Color} };
    static constexpr Attribute kScript[] = { {"lang"} };
    static constexpr Attribute kFor[] = {
        {"var", K::Name, true}, {"from", K::Number}, {"to", K::Number},
        {"steps", K::Number}, {"values"} };
    static constexpr Attribute kCircle[] = {
        {"cx", K::Number}, {"cy", K::Number}, {"r", K::Number, true},
        {"segments", K::Number}, {"fill"}, {"stroke"} };
    static constexpr Attribute kRect[] = {
        {"x", K::Number}, {"y", K::Number}, {"width", K::Number, true},
        {"height", K::Number, true}, {"rx", K::Number}, {"ry", K::Number},
        {"fill"}, {"stroke"} };
    static constexpr Attribute kPath[] = {
        {"d", K::PathData, true}, {"fill"}, {"stroke"} };
    static constexpr Attribute kSketch[] = {
        {"plane"}, {"origin", K::Numbers}, {"rotation", K::Number},
        {"normal", K::Numbers} };
    static constexpr Attribute kExtrude[] = {
        {"height", K::Number, true}, {"scale", K::Numbers},
        {"draft", K::Number}, {"symmetric", K::Bool},
        {"direction", K::Numbers} };
    static constexpr Attribute kRevolve[] = {
        {"axis", K::Text, true}, {"angle", K::Number},
        {"segments", K::Number} };
    static constexpr Attribute kHelix[] = {
        {"radius", K::Number, true}, {"pitch", K::Number, true},
        {"turns", K::Number, true}, {"taper", K::Number}, {"direction"} };
    static constexpr Attribute kStl[] = { {"src"}, {"data"}, {"encoding"} };
    static constexpr Attribute kFillet[] = {
        {"radius", K::Number, true}, {"select"} };
    static constexpr Attribute kChamfer[] = {
        {"distance", K::Number, true}, {"angle", K::Number}, {"select"} };
    static constexpr Attribute kShell[] = {
        {"thickness", K::Number, true}, {"open"} };
    static constexpr Attribute kCut[] = {
        {"face", K::Text, true}, {"type"}, {"angle", K::Number},
        {"miter", K::Number}, {"bevel", K::Number} };
    static constexpr Attribute kPattern[] = {
        {"type", K::Text, true}, {"count", K::Number, true}, {"axis"},
        {"spacing", K::Number}, {"angle", K::Number} };
    static constexpr Attribute kParam[] = {
        {"name", K::Name, true}, {"value", K::Number, true},
        {"min"}, {"max"} };
    static constexpr Attribute kSource[] = {
        {"id", K::Text, true}, {"path"}, {"hash"}, {"version"} };

    switch (type) {
        case NodeType::Part:     return kPart;
        case NodeType::Def:      return kDef;
        case NodeType::Assembly: return kAssembly;
        case NodeType::Connect:  return kConnect;
        case NodeType::Port:     return kPort;
        case NodeType::Group:    return kGroup;
        case NodeType::Script:   return kScript;
        case NodeType::For:      return kFor;
        case NodeType::Circle:   return kCircle;
        case NodeType::Rect:     return kRect;
        case NodeType::Path:     return kPath;
        case NodeType::Sketch:   return kSketch;
        case NodeType::Extrude:  return kExtrude;
        case NodeType::Revolve:  return kRevolve;
        case NodeType::Helix:    return kHelix;
        case NodeType::Stl:      return kStl;
        case NodeType::Fillet:   return kFillet;
        case NodeType::Chamfer:  return kChamfer;
        case NodeType::Shell:    return kShell;
        case NodeType::Cut:      return kCut;
        case NodeType::Pattern:  return kPattern;
        case NodeType::Param:    return kParam;
        case NodeType::Source:   return kSource;
        default:                 return {};
    }
}

// A name may be built by a loop: `leg-{i}`. Judge it with each block
// standing for a digit.
// Compiled text also names what came from an import as `alias.name`, and
// the second instance without an id as `name#2`.
bool is_name_pattern(std::string_view text, bool compiled = false) {
    if (const auto hash = text.rfind('#');
        compiled && hash != std::string_view::npos) {
        const auto count = text.substr(hash + 1);
        const bool digits = !count.empty() && count.size() <= 9 &&
            count.find_first_not_of("0123456789") == std::string_view::npos;
        return digits && is_name_pattern(text.substr(0, hash), true);
    }
    if (const auto dot = text.find('.');
        compiled && dot != std::string_view::npos) {
        return is_name(text.substr(0, dot)) &&
               is_name_pattern(text.substr(dot + 1), true);
    }
    std::string plain;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '{') { plain += text[i]; continue; }
        const auto close = text.find('}', i);
        if (close == std::string_view::npos) return false;
        plain += '0';
        i = close;
    }
    return is_name(plain);
}

// The start of `text`, safe to put in a message.
std::string shown(std::string_view text) {
    constexpr std::size_t kMost = 40;
    std::string out = printable(text.substr(0, kMost));
    if (text.size() > kMost) out += "...";
    return out;
}

// `src="file:line:column"`; the column may be left out.
std::optional<SourceRange> parse_source_ref(std::string_view text) {
    std::uint32_t part[3] = { 0, 0, 0 };
    int count = 0;
    const char* at = text.data();
    const char* const end = at + text.size();
    while (count < 3) {
        const auto [next, ec] = std::from_chars(at, end, part[count]);
        if (ec != std::errc{}) return std::nullopt;
        ++count;
        at = next;
        if (at == end) break;
        if (*at != ':' || count == 3) return std::nullopt;
        ++at;
    }
    if (count < 2) return std::nullopt;
    SourceRange r;
    r.file   = part[0];
    r.line   = part[1];
    r.column = part[2];
    return r;
}

// ─── Recursive walker ────────────────────────────────────────────────────

// Elements that hold only what they are built from, and the shapes those
// are built from.
bool is_shape(NodeType t) {
    return t == NodeType::Rect || t == NodeType::Circle || t == NodeType::Path;
}
bool takes_a_shape(NodeType t) {
    return t == NodeType::Extrude || t == NodeType::Revolve ||
           t == NodeType::Sweep || t == NodeType::Sketch;
}
bool holds_nothing(NodeType t) {
    return is_shape(t) || t == NodeType::Helix || t == NodeType::Stl ||
           t == NodeType::Port || t == NodeType::Param || t == NodeType::Connect;
}
bool is_repeat_or_group(NodeType t) {
    return t == NodeType::For || t == NodeType::Pattern || t == NodeType::Group;
}

// Whether something in `n` draws a solid.
bool holds_a_solid(const pugi::xml_node& n) {
    std::vector<pugi::xml_node> stack{ n };
    while (!stack.empty()) {
        const auto at = stack.back();
        stack.pop_back();
        for (auto c = at.first_child(); c; c = c.next_sibling()) {
            const std::string_view tag = c.name();
            if (tag == "extrude" || tag == "revolve" || tag == "sweep" ||
                tag == "loft" || tag == "stl") return true;
            stack.push_back(c);
        }
    }
    return false;
}

struct Walker {
    BodyResult&            result;
    const LineIndex&       line_index;
    std::size_t            prefix_len;
    SourceFileId           file_id;
    SpecVersion            spec;    // declared spec version — selects the
                                    // reserved built-in set (§15.2)
    bool                   compiled;        // believe `src` and `iteration`
    std::uint32_t          source_count;    // entries of `<sources>`
    // Names an expression may use, for the hint about `w-2`.
    std::unordered_set<std::string> declared;
    // "<parent index> <port|param> <name>" of what each parent declares.
    std::unordered_set<std::string> declared_in_parent = {};

    // SECURITY: cap XML nesting depth to prevent stack overflow on
    // pathological inputs (e.g. 100k nested `<group>` elements). 256
    // is well above any legitimate authoring depth.
    static constexpr int kMaxDepth = 256;
    int                    depth = 0;
    // The version of each source of a compiled file.
    std::vector<SpecVersion> file_specs = {};
    int                    assembly_depth = 0;
    // In a <def> of 2D shapes alone, which draws nothing and says so when
    // something uses it.
    bool                   in_shape_def = false;
    // Elements reported as standing where nothing reads them.
    std::unordered_set<std::uint32_t> misplaced = {};

    static constexpr const char* kNameRule =
        "a name starts with a lowercase letter and holds only lowercase "
        "letters, digits and hyphens";
    static constexpr const char* kSrcIsNotAuthored =
        ": `src` is written by the compiler and is not read here; remove it";

    void push_error(ParseError::Category cat, std::string msg, SourceRange r) {
        ParseError e;
        e.category = cat;
        e.message = std::move(msg);
        e.source = r;
        result.errors.push_back(std::move(e));
    }

    // For what 0.4 made an error; an older file gets a warning.
    void tighten(ParseError::Category cat, std::string msg, SourceRange r) {
        ParseError e;
        e.category = cat;
        e.message = std::move(msg);
        e.source = r;
        (spec_at(r) < kSpecV04 ? result.warnings : result.errors)
            .push_back(std::move(e));
    }

    // The version that judges what is written at `r`: in compiler output,
    // that of the file the element came from.
    SpecVersion spec_at(SourceRange r) const {
        return r.file < file_specs.size() ? file_specs[r.file] : spec;
    }

    // An expression that does not read to its end. A file from before 0.4
    // keeps what was read of it then; returns true if `a` was cut to that.
    bool report_expression(pugi::xml_attribute a, const std::string& where,
                           const ExpressionError& found, bool whole,
                           SourceRange range) {
        const std::string& problem = found.message;
        if (found.kind == ExpressionError::TooDeep) {
            push_error(ParseError::Expression, where + ": " + problem, range);
            return false;
        }
        const std::string read = spec < kSpecV04
            ? leading_expression(a.value(), whole) : std::string(a.value());
        if (read == a.value()) {
            tighten(ParseError::Expression, where + ": " + problem, range);
            return false;
        }
        tighten(ParseError::Expression,
                where + ": " + problem + "; read as `" + shown(read) + "`",
                range);
        a.set_value(read.c_str());
        return true;
    }

    // Check what is written on `xml_node` against attributes_of(). Returns
    // true if a value was changed, so that the element must be read again.
    bool check_attributes(const pugi::xml_node& xml_node, NodeType type,
                          SourceRange range) {
        bool changed = false;
        const std::string tag = "<" + std::string(xml_node.name()) + ">";
        const auto written = [&](const pugi::xml_attribute& a) {
            return "<" + std::string(xml_node.name()) + " " + a.name() +
                   "=\"" + shown(a.value()) + "\">";
        };
        const auto is_declared = [&](std::string_view name) {
            return declared.count(std::string(name)) != 0;
        };

        if (type == NodeType::Instance) {
            const auto id = xml_node.attribute("id");
            if (id && !is_name_pattern(id.value(), compiled)) {
                tighten(ParseError::Schema, written(id) + ": " + kNameRule,
                        range);
            }
            if (xml_node.attribute("src") && !compiled) {
                tighten(ParseError::Schema, tag + kSrcIsNotAuthored, range);
            }
            // Every other attribute passes a number to a param.
            for (const auto& a : xml_node.attributes()) {
                const std::string_view name = a.name();
                if (name == "id" || name == "at" || name == "port" ||
                    name == "src" || !*a.value()) continue;
                if (const auto problem = check_expression(a.value(), is_declared)) {
                    changed |= report_expression(a, written(a), *problem,
                                                 /*whole=*/true, range);
                }
            }
            return changed;
        }
        if (type == NodeType::Unknown) return false;

        const auto allowed = attributes_of(type);
        for (const auto& a : xml_node.attributes()) {
            const std::string_view name = a.name();
            const std::string_view value = a.value();
            if (name == "iteration" && type == NodeType::Group &&
                (compiled || spec < kSpecV04)) {
                continue;       // 0.3 wrote it without marking the file
            }
            if (compiled && name == "src") continue;
            const auto rule = std::find_if(allowed.begin(), allowed.end(),
                [&](const Attribute& r) { return r.name == name; });
            if (rule == allowed.end()) {
                if (name == "src") {
                    tighten(ParseError::Schema, tag + kSrcIsNotAuthored, range);
                    continue;
                }
                std::string msg = tag + " has no attribute `" + shown(name) + "`";
                std::vector<std::string_view> names;
                for (const auto& r : allowed) names.push_back(r.name);
                if (type == NodeType::Param && name == "default") {
                    msg += "; the default is written `value`";
                } else if (const auto closest = nearest_name(name, names);
                           !closest.empty()) {
                    msg += "; did you mean `" + std::string(closest) + "`?";
                } else if (names.empty()) {
                    msg += "; it takes none";
                } else {
                    msg += "; it takes";
                    for (const auto n : names) msg += " `" + std::string(n) + "`";
                }
                tighten(ParseError::Schema, std::move(msg), range);
                continue;
            }
            if (value.empty()) continue;
            std::optional<std::string> problem;
            std::optional<ExpressionError> misread;
            switch (rule->kind) {
                case Kind::Text:
                    break;
                case Kind::Number:
                    misread = check_expression(value, is_declared);
                    break;
                case Kind::Numbers:
                    misread = check_numbers(value, is_declared);
                    break;
                case Kind::PathData:
                    misread = check_expression_blocks(value, is_declared);
                    break;
                case Kind::Bool:
                    if (value != "true" && value != "false") {
                        problem = "write `true` or `false`";
                    }
                    break;
                case Kind::Name:
                    // Not only for authored text: saying `compiled` must
                    // not let a hand-written file past the rule.
                    if (!is_name_pattern(value, compiled)) problem = kNameRule;
                    break;
                case Kind::Color:
                    if (!is_color(value) &&
                        value.find('{') == std::string_view::npos) {
                        problem = "a colour is `#rgb`, `#rrggbb` or one of " +
                                  std::string(color_names());
                    }
                    break;
            }
            if (misread) {
                changed |= report_expression(a, written(a), *misread,
                                             rule->kind == Kind::Number, range);
            } else if (problem) {
                tighten(ParseError::Schema, written(a) + ": " + *problem, range);
            }
        }
        for (const auto& r : allowed) {
            // The names are literals, so `data()` ends in a NUL.
            if (r.required && !*xml_node.attribute(r.name.data()).value()) {
                tighten(ParseError::Schema,
                        tag + " needs `" + std::string(r.name) + "`", range);
            }
        }
        return changed;
    }

    // A port's vectors have three components, and its normal a direction.
    void check_port(const PortAttrs& p, SourceRange range) {
        const std::pair<const char*, const std::string*> vectors[] = {
            { "position", &p.position_expr }, { "normal", &p.normal_expr },
            { "up", &p.up_expr } };
        for (const auto& [name, text] : vectors) {
            if (text->empty()) continue;
            // What stands in braces is one number, known later.
            std::string plain;
            int depth = 0;
            for (const char c : *text) {
                if (c == '{' && depth++ == 0) plain += '1';
                if (depth == 0) plain += c;
                if (c == '}') --depth;
            }
            std::vector<ExpressionError> ignored;
            const auto v = ExpressionEvaluator().evaluate_vector(plain, range, ignored);
            const auto where = "<port name=\"" + shown(p.name) + "\" " + name +
                               "=\"" + shown(*text) + "\">: ";
            if (!v) {
                tighten(ParseError::Schema,
                    where + "write three numbers, separated by spaces" +
                    (text == &p.position_expr ? "" : ", or an axis such as `+z`"),
                    range);
            } else if (text == &p.normal_expr && v->length() == 0) {
                tighten(ParseError::Schema,
                    where + "a normal has a direction, so it is not zero", range);
            }
        }
    }

    // What is read but never drawn or used where it stands.
    void check_place(const pugi::xml_node& xml_node, NodeType type,
                     std::uint32_t parent, SourceRange range) {
        const std::string tag = "<" + std::string(xml_node.name()) + ">";
        std::unordered_set<std::string_view> names;
        for (const auto& a : xml_node.attributes()) {
            if (names.insert(a.name()).second) continue;
            tighten(ParseError::Parse,
                "<" + std::string(xml_node.name()) + " " + a.name() + "> is"
                " written twice; the first value, `" +
                shown(xml_node.attribute(a.name()).value()) + "`, is used",
                range);
        }
        if (type == NodeType::For && xml_node.attribute("values") &&
            (xml_node.attribute("from") || xml_node.attribute("to") ||
             xml_node.attribute("steps"))) {
            tighten(ParseError::Schema,
                "<for> has both `values` and a range; `values` is used."
                " Remove `from`, `to` and `steps`, or `values`", range);
        }
        if (type == NodeType::Pattern) {
            const std::string_view kind = xml_node.attribute("type").value();
            const char* unread = kind == "circular" ? "spacing"
                               : kind == "linear"   ? "angle" : nullptr;
            if (unread && xml_node.attribute(unread)) {
                tighten(ParseError::Schema,
                    "<pattern type=\"" + std::string(kind) + "\"> does not"
                    " read `" + unread + "`; " + (kind == "circular"
                        ? "its copies are spread over `angle`"
                        : "its copies are `spacing` apart"), range);
            }
        }
        // In compiled text a loop has been written out, perhaps as one shape.
        if (type == NodeType::Cut && !compiled &&
            !*xml_node.attribute("type").value()) {
            int shapes = 0;
            for (const auto& child : xml_node.children()) {
                if (child.type() != pugi::node_element) continue;
                const std::string_view name = child.name();
                shapes += name == "for" || name == "pattern" ? 2 : 1;
            }
            if (shapes < 2) {
                tighten(ParseError::Schema,
                    "<cut> cuts nothing; give it `type` (`miter`, `bevel` or"
                    " `compound`) and an angle, or a second shape to cut"
                    " with", range);
            }
        }
        if (type == NodeType::Unknown) return;
        if (parent == NO_NODE) {
            if (type != NodeType::Part && type != NodeType::Assembly &&
                type != NodeType::Def && type != NodeType::Script &&
                type != NodeType::Sources) {
                tighten(ParseError::Schema,
                    tag + " is outside every <part>, so it is not drawn;"
                    " move it into one", range);
            }
            return;
        }
        if (type == NodeType::Part && !misplaced.count(parent)) {
            tighten(ParseError::Schema,
                "<part> inside another element is not drawn: a part stands"
                " at the top level of a file. Use a <group> here, or a <def>"
                " and an instance of it", range);
        } else if (misplaced.count(parent)) {
            misplaced.insert(static_cast<std::uint32_t>(result.nodes.size()));
        } else if (const auto why = why_misplaced(type, parent); !why.empty()) {
            tighten(ParseError::Schema, tag + why, range);
            misplaced.insert(static_cast<std::uint32_t>(result.nodes.size()));
        }
    }

    // Why an element of `type` is not read inside node `parent`, to follow
    // its name, or nothing if it is. What the engine or the compiler
    // reports anyway is left to them.
    std::string why_misplaced(NodeType type, std::uint32_t parent) const {
        const auto holder = result.nodes[parent].type;
        const std::string held = "<" +
            std::string(builtin_name_from_node_type(holder)) + ">";
        const auto in = " inside " + held + " ";
        const bool in_body = holder == NodeType::Part ||
            holder == NodeType::Def || holder == NodeType::Assembly;
        if (holder == NodeType::Unknown || holder == NodeType::Instance ||
            holder == NodeType::Script || holder == NodeType::Sources) return {};
        if (type == NodeType::Def || type == NodeType::Script ||
            type == NodeType::Assembly) {
            return in + "has no place: it stands at the top level of a file,"
                        " beside the parts";
        }
        if (holds_nothing(holder)) {
            return in + "is not read: " + held + " holds nothing. Write it"
                        " beside the " + held;
        }
        if (takes_a_shape(holder)) {
            if (is_shape(type) ||
                (type == NodeType::Helix && holder == NodeType::Sweep)) return {};
            return in + "is not read: " + held + " is built from a <rect>,"
                        " <circle> or <path> written directly in it" +
                   (holder == NodeType::Sweep ? ", and a <helix>" : "");
        }
        if ((type == NodeType::Port || type == NodeType::Param) && !in_body) {
            return in + "is not read: write it directly in the <part> or <def>";
        }
        if (type == NodeType::Connect && assembly_depth == 0) {
            return in + "is not read: it belongs in an <assembly>";
        }
        if (in_shape_def || assembly_depth > 0) return {};
        if (is_shape(type) && holder != NodeType::Loft) {
            return in + "is a 2D shape and draws nothing: put it in an"
                        " <extrude>, a <revolve> or a <sweep>";
        }
        if (type == NodeType::Sketch) {
            auto up = parent;
            while (up != NO_NODE && is_repeat_or_group(result.nodes[up].type)) {
                up = result.nodes[up].parent;
            }
            if (up != NO_NODE && result.nodes[up].type == NodeType::Loft) return {};
            return in + "draws nothing: a sketch is a cross-section of a <loft>";
        }
        return {};
    }

    // A port or a param may be declared once in its parent.
    void check_declared_once(const pugi::xml_node& xml_node, NodeType type,
                             std::uint32_t parent, SourceRange range) {
        if (type != NodeType::Port && type != NodeType::Param) return;
        const std::string name = xml_node.attribute("name").value();
        if (name.empty()) return;
        const char* const what = type == NodeType::Port ? "port" : "param";
        if (!declared_in_parent.insert(std::to_string(parent) + " " + what +
                                       " " + name).second) {
            tighten(ParseError::Schema,
                    "<" + std::string(what) + " name=\"" + shown(name) +
                    "\"> is declared twice here; remove one or rename it",
                    range);
        }
    }

    // Text between elements is read by nothing, so say that it is there.
    void check_loose_text(const pugi::xml_node& text, bool top_level) {
        const std::string_view all = text.value();
        const auto begin = all.find_first_not_of(" \t\r\n");
        if (begin == std::string_view::npos) return;
        auto range = make_range(text, line_index, prefix_len, file_id);
        // The node starts at its leading white space; point at the text.
        for (const char c : all.substr(0, begin)) {
            if (c == '\n') { ++range.line; range.column = 1; }
            else ++range.column;
        }
        const auto line = all.substr(begin, all.find_first_of("\r\n", begin) - begin);
        const auto word = line.substr(0, line.find_first_of(" \t"));
        if (top_level && detail::is_frontmatter_keyword(word)) {
            tighten(ParseError::Parse,
                "`" + shown(line) + "` is below the first `<`, where the "
                "frontmatter ends, so it is not read. Move it above; a "
                "comment up there starts with `#`, not `<!--`", range);
        } else {
            tighten(ParseError::Parse,
                "the text `" + shown(line) + "` is not inside an attribute "
                "and is not read; remove it or make it a `<!-- comment -->`",
                range);
        }
    }

    // Walk `xml_node` and append a Node for it (and recurse for children).
    // Returns the index of the newly-pushed node, or NO_NODE if `xml_node`
    // shouldn't produce a node (text, comment, etc.).
    std::uint32_t walk(const pugi::xml_node& xml_node, std::uint32_t parent) {
        if (xml_node.type() != pugi::node_element) return NO_NODE;
        if (depth >= kMaxDepth) {
            const auto range = make_range(xml_node, line_index,
                                            prefix_len, file_id);
            push_error(ParseError::Schema,
                "XML element nesting exceeds " + std::to_string(kMaxDepth) +
                " levels; refusing to recurse further",
                range);
            return NO_NODE;
        }
        struct DepthGuard {
            int& d;
            explicit DepthGuard(int& depth) : d(depth) { ++d; }
            ~DepthGuard() { --d; }
        } guard(depth);

        auto range = make_range(xml_node, line_index, prefix_len, file_id);

        for (auto a : xml_node.attributes()) {
            if (!has_control_characters(a.value())) continue;
            tighten(ParseError::Parse,
                "<" + std::string(xml_node.name()) + " " + a.name() + "=\"" +
                shown(a.value()) + "\"> holds a control character or a byte that is not"
                " UTF-8; remove it",
                range);
            a.set_value(without_control_characters(a.value()).c_str());
        }

        // Compiler output says where each element came from; keep that
        // position rather than the element's place in the compiled text.
        // Only compiler output is believed: a hand-written `src` could
        // point every diagnostic at a line of the author's choosing.
        if (auto src_attr = xml_node.attribute("src"); src_attr && compiled) {
            const auto ref = parse_source_ref(src_attr.value());
            if (ref && ref->file < source_count) {
                range = *ref;
            } else {
                push_error(ParseError::Schema,
                    "<" + std::string(xml_node.name()) + " src=\"" +
                    shown(src_attr.value()) + "\">: `src` is "
                    "`file:line:column`, with `file` one of the " +
                    std::to_string(source_count) + " listed in <sources>",
                    range);
            }
        }

        auto typed = classify(xml_node, spec, compiled);
        if (check_attributes(xml_node, typed.type, range)) {
            typed = classify(xml_node, spec, compiled);
        }
        check_place(xml_node, typed.type, parent, range);
        if (typed.type == NodeType::Assembly) ++assembly_depth;
        const bool around = in_shape_def;
        if (typed.type == NodeType::Def) in_shape_def = !holds_a_solid(xml_node);
        check_declared_once(xml_node, typed.type, parent, range);
        if (typed.type == NodeType::Port) {
            check_port(std::get<PortAttrs>(typed.attrs), range);
        }

        if (typed.type == NodeType::Unknown) {
            std::string lower = xml_node.name();
            for (char& c : lower) {
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            }
            const auto closest = nearest_name(lower, builtin_names(spec_at(range)));
            push_error(ParseError::Vocabulary,
                "unknown element <" + std::string(xml_node.name()) + ">" +
                (closest.empty() ? "" : "; did you mean <" +
                                        std::string(closest) + ">?"),
                range);
        }

        Node node;
        node.type = typed.type;
        node.parent = parent;
        node.attrs = std::move(typed.attrs);
        node.source = range;
        if (const auto it = xml_node.attribute("iteration");
            it && (compiled || spec < kSpecV04) &&
            typed.type == NodeType::Group) {
            const std::string_view text = it.value();
            const auto [end, ec] = std::from_chars(
                text.data(), text.data() + text.size(), node.iteration);
            if (ec != std::errc{} || end != text.data() + text.size()) {
                push_error(ParseError::Schema,
                    "<group iteration=\"" + shown(text) +
                    "\">: `iteration` is a whole number", range);
                node.iteration = UINT32_MAX;
            }
        }

        const auto idx = (std::uint32_t)result.nodes.size();
        result.nodes.push_back(std::move(node));

        // <param min=… max=…> values are strict numeric literals.
        // Detect "attribute present but unparseable" here, because
        // build_param_attrs silently drops bad input into nullopt.
        if (typed.type == NodeType::Param) {
            auto reject_bad = [&](const char* aname) {
                auto a = xml_node.attribute(aname);
                if (!a) return;
                if (parse_double_strict(a.value())) return;
                push_error(ParseError::Schema,
                    std::string("<param name=\"") +
                        xml_node.attribute("name").value() + "\" " +
                        aname + "=\"" + a.value() +
                        "\"> is not a valid number",
                    range);
            };
            reject_bad("min");
            reject_bad("max");
        }

        // Track def + export indices.
        if (typed.type == NodeType::Def) {
            const auto& da = std::get<DefAttrs>(result.nodes[idx].attrs);
            if (da.name.empty()) {
                push_error(ParseError::Schema,
                    "<def> requires a `name` attribute", range);
            } else if (node_type_from_builtin_name(da.name, spec)
                           != NodeType::Unknown) {
                push_error(ParseError::Vocabulary,
                    "<def name=\"" + da.name + "\"> collides with a built-in"
                    " element name", range);
            } else if (result.defs.count(da.name)) {
                push_error(ParseError::Vocabulary,
                    "duplicate <def name=\"" + da.name + "\"> in this file", range);
            } else {
                result.defs[da.name] = idx;
            }
        }

        // Top-level <part>/<assembly> exports tracked when parent is the
        // synthetic root (parent index NO_NODE).
        if (parent == NO_NODE &&
            (typed.type == NodeType::Part || typed.type == NodeType::Assembly)) {
            std::string export_name;
            if (typed.type == NodeType::Part) {
                export_name = std::get<PartAttrs>(result.nodes[idx].attrs).name;
            } else {
                export_name = std::get<AssemblyAttrs>(result.nodes[idx].attrs).name;
            }
            // Empty name is OK at parse time; the bundler fills in
            // filename-based default if needed.
            if (!export_name.empty()) {
                if (result.exports.count(export_name)) {
                    push_error(ParseError::Vocabulary,
                        "duplicate top-level export `" + export_name + "`",
                        range);
                } else {
                    result.exports[export_name] = idx;
                }
            } else {
                // Use a sentinel key so the compiler can still find it.
                static const std::string kAnonymous{"<anonymous>"};
                result.exports[kAnonymous] = idx;
            }
        }

        // Recurse for element children.
        std::uint32_t prev_sibling = NO_NODE;
        std::uint32_t first_child = NO_NODE;

        for (auto child = xml_node.first_child(); child;
             child = child.next_sibling()) {
            if (child.type() != pugi::node_element) {
                const bool text = child.type() == pugi::node_pcdata ||
                                  child.type() == pugi::node_cdata;
                if (text && typed.type != NodeType::Script) {
                    check_loose_text(child, /*top_level=*/false);
                }
                continue;
            }
            const auto child_idx = walk(child, idx);
            if (child_idx == NO_NODE) continue;
            if (first_child == NO_NODE) first_child = child_idx;
            if (prev_sibling != NO_NODE) {
                result.nodes[prev_sibling].next_sibling = child_idx;
            }
            prev_sibling = child_idx;
        }
        result.nodes[idx].first_child = first_child;
        if (typed.type == NodeType::Assembly) --assembly_depth;
        in_shape_def = around;
        return idx;
    }
};

// Recursively search the parsed tree for an XML processing instruction,
// XML declaration, or DOCTYPE node. pugixml is configured to MATERIALISE
// these (parse_pi | parse_doctype | parse_declaration) precisely so they
// can be rejected here. Doing it structurally — rather than scanning the
// raw byte buffer for `<?` / `<!DOCTYPE` — catches them at ANY depth and
// ANY offset (closing the old 16 KiB-prefix gap), and never false-
// positives on those character sequences appearing inside CDATA, text,
// or attribute values. Returns a human-readable description of the first
// offending node, or nullptr if the tree is clean.
const char* find_forbidden_xml_node(const pugi::xml_node& root) {
    // SECURITY: iterative (explicit-stack) DFS, NOT recursion. pugixml's
    // own parser is iterative and happily materialises a tree tens of
    // thousands of nodes deep; a recursive scan here would overflow the
    // call stack on such input — and this runs *before* the Walker's
    // depth cap, so that cap can't save us. The work stack lives on the
    // heap, so depth is bounded by memory, not the call stack. (Anything
    // deeper than the Walker's 256-level cap is rejected by the walker
    // anyway; we still scan the whole tree so a forbidden node at any
    // depth is reported with the same message regardless of nesting.)
    std::vector<pugi::xml_node> stack;
    for (auto c = root.first_child(); c; c = c.next_sibling()) {
        stack.push_back(c);
    }
    while (!stack.empty()) {
        const pugi::xml_node n = stack.back();
        stack.pop_back();
        switch (n.type()) {
            case pugi::node_pi:
                return "processing instruction (`<?…?>`)";
            case pugi::node_declaration:
                return "declaration (`<?xml …?>`)";
            case pugi::node_doctype:
                return "DOCTYPE declaration (`<!DOCTYPE …>`)";
            default:
                break;
        }
        for (auto c = n.first_child(); c; c = c.next_sibling()) {
            stack.push_back(c);
        }
    }
    return nullptr;
}

}  // namespace

// ─── Public entry ───────────────────────────────────────────────────────

BodyResult parse_body(std::string_view body, SourceFileId file_id,
                       std::uint32_t body_line_offset,
                       const BodyContext& context) {
    const SpecVersion spec = context.spec;
    BodyResult out;

    if (body.empty() || std::all_of(body.begin(), body.end(),
                                     [](char c) { return std::isspace(static_cast<unsigned char>(c)); })) {
        // Empty body — caller decides whether that's an error (via the
        // 1:1 file rule check, which lives at the document level).
        return out;
    }

    // Wrap in synthetic root.
    static constexpr std::string_view kPrefix = "<__cadml_root__>";
    static constexpr std::string_view kSuffix = "</__cadml_root__>";
    std::string wrapped;
    wrapped.reserve(kPrefix.size() + body.size() + kSuffix.size());
    wrapped.append(kPrefix);
    wrapped.append(body);
    wrapped.append(kSuffix);

    pugi::xml_document doc;
    // parse_pi | parse_doctype | parse_declaration: keep these nodes in
    // the tree (pugixml strips them silently by default) so the body can
    // be rejected if it contains any — see find_forbidden_xml_node.
    auto load_result = doc.load_buffer(
        wrapped.data(), wrapped.size(),
        pugi::parse_default | pugi::parse_ws_pcdata
            | pugi::parse_pi | pugi::parse_doctype | pugi::parse_declaration);

    const auto line_index = LineIndex::build(body, body_line_offset);

    if (!load_result) {
        ParseError e;
        e.category = ParseError::Parse;
        // The parse_pi / parse_doctype flags make pugixml *attempt* the
        // reserved `<?xml …?>` declaration and `<!DOCTYPE …>` forms and
        // fail at load time (a generic PI like `<?foo?>` parses fine and
        // is caught structurally below instead). Map those two statuses
        // to our own wording rather than surfacing
        // pugixml's generic text.
        if (load_result.status == pugi::status_bad_pi) {
            e.message = "XML processing instructions (`<?…?>`) are not "
                        "permitted in CADML";
        } else if (load_result.status == pugi::status_bad_doctype) {
            e.message = "XML DOCTYPE declarations are not permitted in "
                        "CADML";
        } else {
            e.message = std::string("XML parse error: ")
                      + load_result.description();
        }
        const auto raw = (std::ptrdiff_t)load_result.offset;
        const auto rel = (raw < (std::ptrdiff_t)kPrefix.size())
                             ? std::ptrdiff_t{0}
                             : raw - (std::ptrdiff_t)kPrefix.size();
        const auto lc = line_index.locate(rel);
        e.source.file = file_id;
        e.source.line = lc.line;
        e.source.column = lc.column;
        out.errors.push_back(std::move(e));
        return out;
    }

    auto root = doc.child("__cadml_root__");
    if (!root) {
        ParseError e;
        e.category = ParseError::Parse;
        e.message  = "internal: synthetic root not found";
        out.errors.push_back(std::move(e));
        return out;
    }

    // SECURITY (spec §2.3): reject XML processing instructions, the XML
    // declaration, and DOCTYPE anywhere in the body. They were
    // materialised by the parse_* flags above; find the first one and
    // error out before building any nodes.
    if (const char* forbidden = find_forbidden_xml_node(doc)) {
        ParseError e;
        e.category = ParseError::Parse;
        e.message  = std::string("XML ") + forbidden +
                     " is not permitted in CADML";
        e.source.file = file_id;
        out.errors.push_back(std::move(e));
        return out;
    }

    const auto sources = root.child("sources");
    out.compiled = context.compiled || (spec < kSpecV04 && sources);

    std::uint32_t source_count = 0;
    std::vector<SpecVersion> file_specs;
    for (auto s = sources.child("source"); s; s = s.next_sibling("source")) {
        const auto id = parse_source_id(s.attribute("id").value());
        if (!id) continue;
        source_count = std::max(source_count, *id + 1);
        if (!out.compiled) continue;
        file_specs.resize(source_count, spec);
        if (const auto own = spec_version_parse_strict(
                s.attribute("version").value())) {
            file_specs[*id] = *own;
        }
    }

    // Every name an expression in this file may mean.
    std::unordered_set<std::string> declared(context.params.begin(),
                                             context.params.end());
    {
        std::vector<pugi::xml_node> stack{ root };
        while (!stack.empty()) {
            const pugi::xml_node n = stack.back();
            stack.pop_back();
            const std::string_view tag = n.name();
            if (tag == "param") declared.insert(n.attribute("name").value());
            if (tag == "for") declared.insert(n.attribute("var").value());
            for (auto c = n.first_child(); c; c = c.next_sibling()) {
                if (c.type() == pugi::node_element) stack.push_back(c);
            }
        }
    }

    Walker walker{ out, line_index, kPrefix.size(), file_id, spec,
                   out.compiled, source_count, std::move(declared) };
    walker.file_specs = std::move(file_specs);

    // Walk top-level children.
    std::uint32_t prev_sibling = NO_NODE;
    for (auto child = root.first_child(); child; child = child.next_sibling()) {
        if (child.type() == pugi::node_pcdata ||
            child.type() == pugi::node_cdata) {
            walker.check_loose_text(child, /*top_level=*/true);
        }
        if (child.type() != pugi::node_element) continue;
        const auto idx = walker.walk(child, NO_NODE);
        if (idx == NO_NODE) continue;
        if (prev_sibling != NO_NODE) {
            out.nodes[prev_sibling].next_sibling = idx;
        }
        prev_sibling = idx;
    }

    return out;
}

// ─── parse() — frontmatter + body ────────────────────────────────────────

ParseResult parse(std::string_view source, SourceFileId file_id) {
    ParseResult result;

    // No file needs control characters, and they must not reach a terminal
    // or the compiled output. Blank them here, keeping every offset.
    std::string cleaned;
    std::optional<std::size_t> first_control;
    if (has_control_characters(source)) {
        cleaned = without_control_characters(source);
        first_control = std::mismatch(source.begin(), source.end(),
                                      cleaned.begin()).first - source.begin();
        source = cleaned;
    }

    // SECURITY: cap source-buffer size before invoking the rest of the
    // pipeline. pugixml allocates a parse tree proportional to input
    // size; without a cap, a malicious multi-GiB input exhausts
    // memory. 64 MiB is much larger than any legitimate document.
    constexpr std::size_t kMaxSourceBytes = 64ull * 1024 * 1024;
    if (source.size() > kMaxSourceBytes) {
        ParseError e;
        e.category = ParseError::Parse;
        e.message = "source too large (" + std::to_string(source.size()) +
                    " bytes; limit " + std::to_string(kMaxSourceBytes) + ")";
        result.errors.push_back(std::move(e));
        return result;
    }

    // NOTE: XML processing-instruction / declaration / DOCTYPE rejection
    // (spec §2.3) is now done structurally in parse_body() via
    // find_forbidden_xml_node — it catches them at any depth and offset,
    // unlike the old first-16-KiB byte-prefix scan that lived here.

    auto fm = parse_frontmatter(source, file_id);
    const bool version_explicitly_set = fm.version_explicitly_set;
    const bool fm_has_content =
        !fm.imports.empty() || !fm.params.empty() ||
        !fm.meta.description.empty() || !fm.meta.tags.empty() ||
        !fm.meta.catalogue_version.empty() ||
        !fm.meta.interference_tolerance.empty() ||
        version_explicitly_set ||
        fm.meta.units != "mm";  // any non-default settings

    result.document.meta    = std::move(fm.meta);
    result.document.imports = std::move(fm.imports);
    result.document.params  = std::move(fm.params);
    for (auto& e : fm.errors)   result.errors.push_back(std::move(e));
    for (auto& w : fm.warnings) result.warnings.push_back(std::move(w));

    const SpecVersion spec =
        spec_version_from_string(result.document.meta.version);
    auto& since_04 = spec < kSpecV04 ? result.warnings : result.errors;
    if (first_control) {
        ParseError e;
        e.category = ParseError::Parse;
        e.message  = "the file holds a control character or a byte that is not UTF-8;"
                     " remove it";
        e.source.file = file_id;
        e.source.line = 1 + static_cast<std::uint32_t>(std::count(
            source.begin(), source.begin() + *first_control, '\n'));
        const auto line_start = source.rfind('\n', *first_control);
        e.source.column = static_cast<std::uint32_t>(
            *first_control - (line_start == std::string_view::npos
                                  ? 0 : line_start + 1) + 1);
        since_04.push_back(std::move(e));
    }

    // Compute body line offset — frontmatter's last consumed line.
    std::uint32_t body_line = 1;
    for (std::size_t i = 0; i < fm.body_offset && i < source.size(); ++i) {
        if (source[i] == '\n') ++body_line;
    }

    bool body_has_content = false;
    if (fm.body_offset < source.size()) {
        const auto body_view = source.substr(fm.body_offset);
        for (char ch : body_view) {
            if (!std::isspace(static_cast<unsigned char>(ch))) {
                body_has_content = true;
                break;
            }
        }
        BodyContext context;
        context.spec = spec;
        context.compiled = result.document.meta.compiled;
        for (const auto& p : result.document.params) {
            context.params.push_back(p.name);
        }
        auto body = parse_body(body_view, file_id, body_line, context);
        result.document.meta.compiled = body.compiled;
        result.document.nodes   = std::move(body.nodes);
        result.document.defs    = std::move(body.defs);
        result.document.exports = std::move(body.exports);
        for (auto& e : body.errors)   result.errors.push_back(std::move(e));
        for (auto& w : body.warnings) result.warnings.push_back(std::move(w));
    }

    // Spec §3.3: `version` is required when the file has any content.
    // Empty / whitespace-only files are exempt (incremental editing).
    if (!version_explicitly_set && (fm_has_content || body_has_content)) {
        ParseError e;
        e.category = ParseError::Parse;
        e.message  = "missing required `version` setting in frontmatter";
        e.source.file = file_id;
        e.source.line = 1;
        e.source.column = 1;
        result.errors.push_back(std::move(e));
    }

    // The <sources> table of compiler output becomes
    // Document.source_files, and its nodes are marked dead so they are
    // not written a second time. Anywhere else the table is not believed:
    // it would let a file state the hashes of its own sources.
    for (std::uint32_t i = 0; i < result.document.nodes.size(); ++i) {
        auto& n = result.document.nodes[i];
        if (n.parent != NO_NODE) continue;
        if (n.type != NodeType::Sources) continue;
        if (n.dead) continue;
        if (!result.document.meta.compiled) {
            ParseError e;
            e.category = ParseError::Schema;
            e.message  = "<sources> is written by the compiler and is not "
                         "read here; remove it";
            e.source   = n.source;
            since_04.push_back(std::move(e));
            n.dead = true;
            continue;
        }

        for (std::uint32_t c = n.first_child; c != NO_NODE;
             c = result.document.nodes[c].next_sibling) {
            if (result.document.nodes[c].type != NodeType::Source) continue;
            const auto& sa =
                std::get<SourceAttrs>(result.document.nodes[c].attrs);
            if (sa.id == NO_FILE) {
                ParseError e;
                e.category = ParseError::Schema;
                e.message  = "<source>: `id` must be a whole number from 0"
                             " to " + std::to_string(kMaxSourceFiles - 1);
                e.source   = result.document.nodes[c].source;
                result.errors.push_back(std::move(e));
                result.document.nodes[c].dead = true;
                continue;
            }
            SourceFile sf;
            sf.id   = sa.id;
            sf.path = sa.path;
            sf.hash = sa.hash;
            if (spec_version_parse_strict(sa.version)) sf.version = sa.version;
            if (sa.id >= result.document.source_files.size()) {
                result.document.source_files.resize(sa.id + 1);
            }
            result.document.source_files[sa.id] = sf;
            result.document.nodes[c].dead = true;
        }
        n.dead = true;
    }

    return result;
}

ParseResult parse_file(const std::filesystem::path& path) {
    ParseResult result;
    auto push_io_error = [&](std::string msg) {
        ParseError e;
        e.category = ParseError::Parse;
        e.message  = std::move(msg);
        result.errors.push_back(std::move(e));
    };

    // SECURITY: refuse non-regular files (pipes, devices, directories) —
    // fseek-based sizing returns -1 on non-seekable streams, which casts
    // to SIZE_MAX and aborts the subsequent string allocation.
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
        push_io_error("cannot open file (not a regular file): " + path.string());
        return result;
    }

    // SECURITY: cap input size. 64 MiB is comfortably larger than any
    // legitimate .cadml/.fcadml but small enough that a malicious
    // multi-GiB input does not exhaust memory before we even start
    // parsing.
    constexpr std::uintmax_t kMaxFileBytes = 64ull * 1024 * 1024;
    const auto file_size = std::filesystem::file_size(path, ec);
    if (ec) {
        push_io_error("cannot stat file: " + path.string());
        return result;
    }
    if (file_size > kMaxFileBytes) {
        push_io_error("file too large (" + std::to_string(file_size) +
                      " bytes; limit " + std::to_string(kMaxFileBytes) +
                      "): " + path.string());
        return result;
    }

    std::ifstream f(path, std::ios::binary);
    if (!f) {
        push_io_error("cannot open file: " + path.string());
        return result;
    }
    std::string buf;
    buf.resize(static_cast<std::size_t>(file_size));
    if (file_size > 0) {
        f.read(buf.data(), static_cast<std::streamsize>(file_size));
        if (f.bad() || (f.gcount() != static_cast<std::streamsize>(file_size) &&
                        !f.eof())) {
            push_io_error("short read on file: " + path.string());
            return result;
        }
        // Trim to actual bytes read (handles eof + partial last read).
        buf.resize(static_cast<std::size_t>(f.gcount()));
    }

    result = parse(buf, /*file_id=*/0);

    // Register the entry file at source_files[0]. Path is the filename
    // only; the bundler will rewrite to a relative-to-entry-directory path
    // and compute the hash when it has the full project context.
    //
    // Skip when parse() has already populated source_files from a top-
    // level <sources> block (i.e. the input is a .fcadml round-trip).
    // Overwriting in that case would clobber the original source-file
    // table and break the src= back-references emitted into the body.
    if (result.document.source_files.empty()) {
        SourceFile sf;
        sf.id = 0;
        sf.path = path.filename().string();
        result.document.source_files = { sf };
    }
    return result;
}

}  // namespace cadml
