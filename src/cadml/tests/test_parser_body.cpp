// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/parser.hpp>
#include <cadml/text.hpp>

#include <gtest/gtest.h>

using namespace cadml;

namespace {

BodyResult parse_body_str(std::string_view body, std::uint32_t line_offset = 1) {
    return parse_body(body, /*file_id=*/0, line_offset);
}

// The same body in a file that declares version 0.3.
BodyResult parse_older(std::string_view body) {
    BodyContext context;
    context.spec = kSpecV03;
    return parse_body(body, /*file_id=*/0, /*body_line_offset=*/1, context);
}

// An element on its own, to look at how it is read. Outside a <part> it
// is not drawn, which only an older file may leave at a warning.
BodyResult parse_fragment(std::string_view body) { return parse_older(body); }

// The one diagnostic `body` gets: an error from 0.4, the same text as a
// warning before.
std::string complaint(std::string_view body) {
    const auto now = parse_body_str(body);
    const auto older = parse_older(body);
    EXPECT_EQ(now.errors.size(), 1u) << body;
    EXPECT_TRUE(now.warnings.empty()) << body;
    EXPECT_TRUE(older.errors.empty()) << body;
    EXPECT_EQ(older.warnings.size(), 1u) << body;
    if (now.errors.empty() || older.warnings.empty()) return "";
    // An older file is also told what was read of a cut expression.
    const auto& told = older.warnings[0].message;
    EXPECT_EQ(now.errors[0].message, told.substr(0, told.find("; read as `")));
    return now.errors[0].message;
}

bool has(const std::string& text, std::string_view part) {
    return text.find(part) != std::string::npos;
}

}  // namespace

// ─── Empty + whitespace ──────────────────────────────────────────────

TEST(BodyParser, EmptyInput) {
    auto r = parse_body_str("");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.nodes.size(), 0u);
}

TEST(BodyParser, WhitespaceOnlyInput) {
    auto r = parse_body_str("\n  \n");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.nodes.size(), 0u);
}

// ─── Built-in dispatch ────────────────────────────────────────────────

TEST(BodyParser, ExtrudeWithCircleChild) {
    auto r = parse_fragment(R"(<extrude height="10"><circle r="5"/></extrude>)");
    EXPECT_TRUE(r.ok());
    ASSERT_EQ(r.nodes.size(), 2u);
    EXPECT_EQ(r.nodes[0].type, NodeType::Extrude);
    EXPECT_EQ(r.nodes[1].type, NodeType::Circle);
    EXPECT_EQ(r.nodes[0].first_child, 1u);

    const auto& ext = std::get<ExtrudeAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(ext.height_expr, "10");
    EXPECT_EQ(ext.scale_expr, "1");      // default
    EXPECT_EQ(ext.direction_expr, "+z"); // default
    EXPECT_FALSE(ext.symmetric);

    const auto& cir = std::get<CircleAttrs>(r.nodes[1].attrs);
    EXPECT_EQ(cir.r_expr, "5");
}

TEST(BodyParser, RectAttributes) {
    auto r = parse_fragment(
        R"(<rect x="-10" y="-5" width="20" height="10" rx="2"/>)");
    EXPECT_TRUE(r.ok());
    const auto& rect = std::get<RectAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(rect.x_expr, "-10");
    EXPECT_EQ(rect.y_expr, "-5");
    EXPECT_EQ(rect.width_expr, "20");
    EXPECT_EQ(rect.height_expr, "10");
    EXPECT_EQ(rect.rx_expr, "2");
}

TEST(BodyParser, PathPreservesD) {
    auto r = parse_fragment(R"(<path d="M 0,0 L 10,0 L 10,10 Z"/>)");
    EXPECT_TRUE(r.ok());
    const auto& p = std::get<PathAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(p.d, "M 0,0 L 10,0 L 10,10 Z");
}

TEST(BodyParser, SketchWithAllAttrs) {
    auto r = parse_fragment(
        R"(<sketch plane="xz" origin="0 5 0" rotation="45" normal="0 1 0"/>)");
    EXPECT_TRUE(r.ok());
    const auto& s = std::get<SketchAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(s.plane, "xz");
    EXPECT_EQ(s.origin_expr, "0 5 0");
    EXPECT_EQ(s.rotation_expr, "45");
    EXPECT_EQ(s.normal_expr, "0 1 0");
}

TEST(BodyParser, SketchDefaults) {
    auto r = parse_fragment(R"(<sketch/>)");
    EXPECT_TRUE(r.ok());
    const auto& s = std::get<SketchAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(s.plane, "xy");
    EXPECT_EQ(s.origin_expr, "0 0 0");
    EXPECT_EQ(s.rotation_expr, "0");
    EXPECT_EQ(s.normal_expr, "");
}

TEST(BodyParser, RevolveAndAxis) {
    auto r = parse_fragment(R"(<revolve axis="+y" angle="180"/>)");
    EXPECT_TRUE(r.ok());
    const auto& rv = std::get<RevolveAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(rv.axis, "+y");
    EXPECT_EQ(rv.angle_expr, "180");
}

TEST(BodyParser, HelixAttrs) {
    auto r = parse_fragment(
        R"(<helix radius="5" pitch="2" turns="10" taper="0.1" direction="cw"/>)");
    EXPECT_TRUE(r.ok());
    const auto& h = std::get<HelixAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(h.radius_expr, "5");
    EXPECT_EQ(h.pitch_expr, "2");
    EXPECT_EQ(h.turns_expr, "10");
    EXPECT_EQ(h.taper_expr, "0.1");
    EXPECT_EQ(h.direction, "cw");
}

TEST(BodyParser, BooleansHaveNoAttrs) {
    auto r = parse_fragment(
        "<union><circle r=\"1\"/><circle r=\"2\"/></union>");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.nodes[0].type, NodeType::Union);
    EXPECT_TRUE(std::holds_alternative<UnionAttrs>(r.nodes[0].attrs));
}

TEST(BodyParser, DifferenceAndIntersect) {
    auto r1 = parse_body_str("<difference/>");
    EXPECT_EQ(r1.nodes[0].type, NodeType::Difference);
    auto r2 = parse_body_str("<intersect/>");
    EXPECT_EQ(r2.nodes[0].type, NodeType::Intersect);
}

TEST(BodyParser, ModifiersWithDefaults) {
    auto r = parse_fragment(R"(<fillet radius="2"/>)");
    EXPECT_TRUE(r.ok());
    const auto& f = std::get<FilletAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(f.radius_expr, "2");
    EXPECT_EQ(f.select, "all");
}

TEST(BodyParser, ChamferAttrs) {
    auto r = parse_body_str(R"(<chamfer distance="1" angle="60" select="edge:along=+x"/>)");
    const auto& c = std::get<ChamferAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(c.distance_expr, "1");
    EXPECT_EQ(c.angle_expr, "60");
    EXPECT_EQ(c.select, "edge:along=+x");
}

TEST(BodyParser, ShellAttrs) {
    auto r = parse_body_str(R"(<shell thickness="3" open="face:normal=+z"/>)");
    const auto& s = std::get<ShellAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(s.thickness_expr, "3");
    EXPECT_EQ(s.open, "face:normal=+z");
}

TEST(BodyParser, CutAttrs) {
    auto r = parse_body_str(R"(<cut face="end" type="miter" angle="-45"/>)");
    const auto& c = std::get<CutAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(c.face, "end");
    EXPECT_EQ(c.type, "miter");
    EXPECT_EQ(c.angle_expr, "-45");
}

TEST(BodyParser, CompoundCut) {
    auto r = parse_body_str(R"(<cut face="start" type="compound" miter="30" bevel="15"/>)");
    const auto& c = std::get<CutAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(c.miter_expr, "30");
    EXPECT_EQ(c.bevel_expr, "15");
}

TEST(BodyParser, PatternLinear) {
    auto r = parse_body_str(R"(<pattern type="linear" count="5" axis="+x" spacing="10"/>)");
    const auto& p = std::get<PatternAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(p.type, "linear");
    EXPECT_EQ(p.count_expr, "5");
    EXPECT_EQ(p.axis, "+x");
    EXPECT_EQ(p.spacing_expr, "10");
}

TEST(BodyParser, PatternCircular) {
    auto r = parse_body_str(R"(<pattern type="circular" count="3" axis="z"/>)");
    const auto& p = std::get<PatternAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(p.type, "circular");
    EXPECT_EQ(p.angle_expr, "360");  // default
}

TEST(BodyParser, GroupWithTransform) {
    auto r = parse_body_str(R"XML(<group transform="translate(5, 0, 0)" color="#aabbcc"/>)XML");
    const auto& g = std::get<GroupAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(g.transform, "translate(5, 0, 0)");
    EXPECT_EQ(g.color, "#aabbcc");
    EXPECT_EQ(g.id, "");
}

TEST(BodyParser, GroupWithExplicitId) {
    auto r = parse_body_str(R"(<group id="my-group"/>)");
    const auto& g = std::get<GroupAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(g.id, "my-group");
}

TEST(BodyParser, ScriptCapturesBody) {
    auto r = parse_body_str(R"(<script lang="lua">function f() return 42 end</script>)");
    const auto& s = std::get<ScriptAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(s.lang, "lua");
    EXPECT_EQ(s.source, "function f() return 42 end");
}

TEST(BodyParser, ForUniformRange) {
    auto r = parse_body_str(R"(<for var="i" from="0" to="10" steps="11"/>)");
    const auto& f = std::get<ForAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(f.var, "i");
    EXPECT_EQ(f.from_expr, "0");
    EXPECT_EQ(f.to_expr, "10");
    EXPECT_EQ(f.steps_expr, "11");
}

TEST(BodyParser, ForExplicitValues) {
    auto r = parse_body_str(R"(<for var="c" values="nw ne sw se"/>)");
    const auto& f = std::get<ForAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(f.var, "c");
    EXPECT_EQ(f.values, "nw ne sw se");
}

TEST(BodyParser, PortAttrs) {
    auto r = parse_body_str(
        R"(<port name="hole" position="0 0 6" normal="+z" up="+x"/>)");
    const auto& p = std::get<PortAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(p.name, "hole");
    EXPECT_EQ(p.position_expr, "0 0 6");
    EXPECT_EQ(p.normal_expr, "+z");
    EXPECT_EQ(p.up_expr, "+x");
}

// ─── Synthetic root ─────────────────────────────────────────────────

TEST(BodyParser, MultipleTopLevelSiblings) {
    auto r = parse_body_str(
        R"(<def name="blade"><circle r="1"/></def>)"
        R"(<part name="propeller"><group/></part>)");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.nodes[0].type, NodeType::Def);
    // First node's next_sibling should point at the part.
    EXPECT_NE(r.nodes[0].next_sibling, NO_NODE);
    EXPECT_EQ(r.nodes[r.nodes[0].next_sibling].type, NodeType::Part);
}

// ─── Instance dispatch ──────────────────────────────────────────────

TEST(BodyParser, BareInstance) {
    auto r = parse_fragment(R"(<bolt/>)");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.nodes[0].type, NodeType::Instance);
    const auto& inst = std::get<InstanceAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(inst.ref_name, "bolt");
    EXPECT_EQ(inst.id, "");
    EXPECT_EQ(inst.at, "");
    EXPECT_EQ(inst.port, "");
    EXPECT_TRUE(inst.param_overrides.empty());
}

TEST(BodyParser, MatingInstance) {
    auto r = parse_fragment(R"(<bolt id="b1" at="hole" port="head"/>)");
    EXPECT_TRUE(r.ok());
    const auto& inst = std::get<InstanceAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(inst.id, "b1");
    EXPECT_EQ(inst.at, "hole");
    EXPECT_EQ(inst.port, "head");
}

TEST(BodyParser, InstanceWithParamOverrides) {
    auto r = parse_fragment(R"(<bolt length="20" d="8"/>)");
    EXPECT_TRUE(r.ok());
    const auto& inst = std::get<InstanceAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(inst.param_overrides.size(), 2u);
    EXPECT_EQ(inst.param_overrides.at("length"), "20");
    EXPECT_EQ(inst.param_overrides.at("d"), "8");
}

TEST(BodyParser, InstanceMixedReservedAndOverrides) {
    auto r = parse_fragment(R"(<bolt id="b1" at="hole" port="head" length="20"/>)");
    EXPECT_TRUE(r.ok());
    const auto& inst = std::get<InstanceAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(inst.id, "b1");
    EXPECT_EQ(inst.at, "hole");
    EXPECT_EQ(inst.port, "head");
    EXPECT_EQ(inst.param_overrides.size(), 1u);
    EXPECT_EQ(inst.param_overrides.at("length"), "20");
}

// ─── Param min/max strict numeric validation ────────────────────────

TEST(BodyParser, ParamMinIsValidatedStrict) {
    // The bundler used to silently treat min="abc" as min=0 (strtod
    // returns 0 on no parse). Reject it as a Schema error so the
    // author sees the real problem.
    auto r = parse_body_str(R"(<part><param name="x" value="1" min="abc"/></part>)");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.errors[0].category, ParseError::Schema);
    EXPECT_NE(r.errors[0].message.find("min"), std::string::npos);
}

TEST(BodyParser, ParamMaxIsValidatedStrict) {
    auto r = parse_body_str(R"(<part><param name="x" value="1" max="1e9999"/></part>)");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.errors[0].category, ParseError::Schema);
    EXPECT_NE(r.errors[0].message.find("max"), std::string::npos);
}

TEST(BodyParser, ParamMinMaxLiteralsParseClean) {
    auto r = parse_body_str(R"(<part><param name="x" value="1" min="0" max="10"/></part>)");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
}

// ─── Def + export tracking ──────────────────────────────────────────

TEST(BodyParser, DefIndexed) {
    auto r = parse_body_str(R"(<def name="blade"><circle r="1"/></def>)");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.defs.size(), 1u);
    EXPECT_EQ(r.defs.at("blade"), 0u);
}

TEST(BodyParser, DefMissingNameErrors) {
    auto r = parse_body_str(R"(<def><circle r="1"/></def>)");
    EXPECT_FALSE(r.ok());
    EXPECT_EQ(r.errors[0].category, ParseError::Schema);
}

TEST(BodyParser, DefNameCollidesWithBuiltinErrors) {
    auto r = parse_body_str(R"(<def name="circle"/>)");
    EXPECT_FALSE(r.ok());
    EXPECT_EQ(r.errors[0].category, ParseError::Vocabulary);
}

TEST(BodyParser, DuplicateDefErrors) {
    auto r = parse_body_str(
        R"(<def name="blade"/><def name="blade"/>)");
    EXPECT_FALSE(r.ok());
    EXPECT_EQ(r.errors[0].category, ParseError::Vocabulary);
}

TEST(BodyParser, PartExportTracked) {
    auto r = parse_body_str(R"(<part name="bolt"/>)");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.exports.count("bolt"), 1u);
}

TEST(BodyParser, AssemblyExportTracked) {
    auto r = parse_body_str(R"(<assembly name="rig"/>)");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.exports.count("rig"), 1u);
}

TEST(BodyParser, AnonymousPartTrackedAsAnonymous) {
    auto r = parse_body_str(R"(<part/>)");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.exports.count("<anonymous>"), 1u);
}

TEST(BodyParser, DuplicateExportErrors) {
    auto r = parse_body_str(R"(<part name="x"/><part name="x"/>)");
    EXPECT_FALSE(r.ok());
}

// ─── Source ranges ──────────────────────────────────────────────────

TEST(BodyParser, SourceRangeOnFirstLine) {
    auto r = parse_body_str(R"(<part/>)");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.nodes[0].source.line, 1u);
    EXPECT_GE(r.nodes[0].source.column, 1u);
}

TEST(BodyParser, SourceRangeWithLineOffset) {
    // Body parser invoked with body_line_offset=5, simulating a
    // frontmatter that consumed lines 1-4.
    auto r = parse_body("<part/>", /*file_id=*/0, /*body_line_offset=*/5);
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.nodes[0].source.line, 5u);
}

TEST(BodyParser, SourceRangeOnDeeperLine) {
    auto r = parse_body_str("<part>\n  <group/>\n</part>");
    EXPECT_TRUE(r.ok());
    ASSERT_EQ(r.nodes.size(), 2u);
    // <group> is on the 2nd line of the body.
    EXPECT_EQ(r.nodes[1].source.line, 2u);
}

// ─── Tree structure ─────────────────────────────────────────────────

TEST(BodyParser, ChildLinking) {
    auto r = parse_fragment(R"(<union><circle r="1"/><rect width="2" height="2"/><sketch/></union>)");
    EXPECT_TRUE(r.ok());
    ASSERT_EQ(r.nodes.size(), 4u);
    // node 0 = union, parent NO_NODE, first_child = 1
    EXPECT_EQ(r.nodes[0].type, NodeType::Union);
    EXPECT_EQ(r.nodes[0].first_child, 1u);
    // siblings: 1 → 2 → 3
    EXPECT_EQ(r.nodes[1].next_sibling, 2u);
    EXPECT_EQ(r.nodes[2].next_sibling, 3u);
    EXPECT_EQ(r.nodes[3].next_sibling, NO_NODE);
    // parents
    EXPECT_EQ(r.nodes[1].parent, 0u);
    EXPECT_EQ(r.nodes[2].parent, 0u);
    EXPECT_EQ(r.nodes[3].parent, 0u);
}

// ─── Malformed XML ──────────────────────────────────────────────────

TEST(BodyParser, MalformedXMLProducesParseError) {
    auto r = parse_body_str(R"(<extrude height="10")");
    EXPECT_FALSE(r.ok());
    EXPECT_EQ(r.errors[0].category, ParseError::Parse);
}

// ─── XML comments (H4) ─────────────────────────────────────────────

TEST(BodyParser, XMLCommentsAtTopLevelIgnored) {
    auto r = parse_body_str(
        "<!-- file header -->"
        "<part><group/></part>");
    EXPECT_TRUE(r.ok());
    // Only the part + group nodes; comment is discarded.
    ASSERT_EQ(r.nodes.size(), 2u);
    EXPECT_EQ(r.nodes[0].type, NodeType::Part);
    EXPECT_EQ(r.nodes[1].type, NodeType::Group);
}

TEST(BodyParser, XMLCommentsInsideElementsIgnored) {
    auto r = parse_body_str(
        "<part>"
        "<!-- a comment between children -->"
        "<group/>"
        "<!-- and another -->"
        "<union/>"
        "</part>");
    EXPECT_TRUE(r.ok());
    ASSERT_EQ(r.nodes.size(), 3u);
    EXPECT_EQ(r.nodes[0].type, NodeType::Part);
    EXPECT_EQ(r.nodes[1].type, NodeType::Group);
    EXPECT_EQ(r.nodes[2].type, NodeType::Union);
}

// ─── <for> with element children (M1) ──────────────────────────────

TEST(BodyParser, ForWithChildElements) {
    auto r = parse_fragment(R"XML(<for var="i" from="0" to="3" steps="4"><group transform="translate({i}, 0, 0)"><circle r="1"/></group></for>)XML");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    ASSERT_EQ(r.nodes.size(), 3u);
    EXPECT_EQ(r.nodes[0].type, NodeType::For);
    EXPECT_EQ(r.nodes[0].first_child, 1u);
    EXPECT_EQ(r.nodes[1].type, NodeType::Group);
    EXPECT_EQ(r.nodes[1].first_child, 2u);
    EXPECT_EQ(r.nodes[2].type, NodeType::Circle);
}

TEST(BodyParser, ForExplicitValuesWithChildren) {
    auto r = parse_fragment(
        R"(<for var="c" values="nw ne sw se">)"
        R"(<bolt at="hole-{c}" port="head" length="20"/>)"
        R"(</for>)");
    EXPECT_TRUE(r.ok());
    ASSERT_EQ(r.nodes.size(), 2u);
    const auto& f = std::get<ForAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(f.values, "nw ne sw se");
    EXPECT_EQ(r.nodes[1].type, NodeType::Instance);
}

// ─── <script> with realistic Lua (M2) ──────────────────────────────

TEST(BodyParser, ScriptWithSimpleLua) {
    auto r = parse_body_str(
        R"(<script lang="lua">)"
        R"(function f(x) return x * 2 end)"
        R"(</script>)");
    EXPECT_TRUE(r.ok());
    const auto& s = std::get<ScriptAttrs>(r.nodes[0].attrs);
    EXPECT_NE(s.source.find("function f(x)"), std::string::npos);
}

TEST(BodyParser, ScriptWithCDATAPreservesLessThan) {
    // Per spec §5.1: scripts containing `<` or `>` MUST be wrapped in
    // CDATA. This test confirms the wrapping survives parsing.
    auto r = parse_body_str(
        "<script lang=\"lua\"><![CDATA[\n"
        "function naca(c, t, n)\n"
        "  for i = 0, n do\n"
        "    if i < 5 then return i end\n"
        "  end\n"
        "end\n"
        "]]></script>");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    const auto& s = std::get<ScriptAttrs>(r.nodes[0].attrs);
    EXPECT_NE(s.source.find("if i < 5 then"), std::string::npos);
    EXPECT_NE(s.source.find("for i = 0, n do"), std::string::npos);
}

TEST(BodyParser, MultipleScriptBlocks) {
    auto r = parse_body_str(
        "<script lang=\"lua\">function a() return 1 end</script>"
        "<script lang=\"lua\">function b() return 2 end</script>");
    EXPECT_TRUE(r.ok());
    ASSERT_EQ(r.nodes.size(), 2u);
    EXPECT_EQ(r.nodes[0].type, NodeType::Script);
    EXPECT_EQ(r.nodes[1].type, NodeType::Script);
}

// ─── <sources>/<source> in body (M3) ───────────────────────────────

TEST(BodyParser, FlatOutputSourcesElement) {
    auto r = parse_body_str(
        R"(<sources>)"
        R"(<source id="0" path="bolt.cadml" hash="abc123"/>)"
        R"(<source id="1" path="plate.cadml" hash="def456"/>)"
        R"(</sources>)");
    EXPECT_TRUE(r.ok());
    ASSERT_EQ(r.nodes.size(), 3u);
    EXPECT_EQ(r.nodes[0].type, NodeType::Sources);
    EXPECT_EQ(r.nodes[1].type, NodeType::Source);
    const auto& s0 = std::get<SourceAttrs>(r.nodes[1].attrs);
    EXPECT_EQ(s0.id, 0u);
    EXPECT_EQ(s0.path, "bolt.cadml");
    EXPECT_EQ(s0.hash, "abc123");
}

// ─── Nested instances with at/port (M4) ────────────────────────────

TEST(BodyParser, NestedInstanceWithAtPort) {
    auto r = parse_body_str(
        R"(<assembly>)"
        R"(<plate>)"
        R"(<bolt at="hole" port="head" length="20"/>)"
        R"(</plate>)"
        R"(</assembly>)");
    EXPECT_TRUE(r.ok());
    ASSERT_EQ(r.nodes.size(), 3u);
    EXPECT_EQ(r.nodes[0].type, NodeType::Assembly);
    EXPECT_EQ(r.nodes[1].type, NodeType::Instance);
    EXPECT_EQ(r.nodes[2].type, NodeType::Instance);

    // Plate (instance under assembly) — no at/port.
    const auto& plate = std::get<InstanceAttrs>(r.nodes[1].attrs);
    EXPECT_EQ(plate.ref_name, "plate");
    EXPECT_EQ(plate.at, "");
    EXPECT_EQ(plate.port, "");

    // Bolt (mating instance under plate).
    const auto& bolt = std::get<InstanceAttrs>(r.nodes[2].attrs);
    EXPECT_EQ(bolt.ref_name, "bolt");
    EXPECT_EQ(bolt.at, "hole");
    EXPECT_EQ(bolt.port, "head");
    EXPECT_EQ(bolt.param_overrides.at("length"), "20");

    // Tree linkage.
    EXPECT_EQ(r.nodes[1].parent, 0u);
    EXPECT_EQ(r.nodes[2].parent, 1u);
}

TEST(BodyParser, ConnectElementParsedInsideAssembly) {
    auto r = parse_body_str(
        R"(<assembly>)"
        R"(<plate id="p"/>)"
        R"(<bolt id="b"/>)"
        R"(<connect a="b.head" b="p.hole"/>)"
        R"(</assembly>)");
    EXPECT_TRUE(r.ok());
    ASSERT_EQ(r.nodes.size(), 4u);
    EXPECT_EQ(r.nodes[3].type, NodeType::Connect);
    const auto& c = std::get<ConnectAttrs>(r.nodes[3].attrs);
    EXPECT_EQ(c.a, "b.head");
    EXPECT_EQ(c.b, "p.hole");
    EXPECT_FALSE(c.allow_interference);
}

TEST(BodyParser, ConnectAllowInterferenceParsed) {
    auto r = parse_body_str(
        R"(<assembly>)"
        R"(<plate id="p"/>)"
        R"(<bolt id="b"/>)"
        R"(<connect a="b.head" b="p.hole" allow-interference="true"/>)"
        R"(</assembly>)");
    EXPECT_TRUE(r.ok());
    ASSERT_EQ(r.nodes.size(), 4u);
    const auto& c = std::get<ConnectAttrs>(r.nodes[3].attrs);
    EXPECT_TRUE(c.allow_interference);
}

TEST(BodyParser, ConnectAllowInterferenceFalseStringIsFalse) {
    // Only the literal "true" sets the flag — anything else stays false,
    // and an older file is told so.
    auto r = parse_older(
        R"(<assembly>)"
        R"(<plate id="p"/>)"
        R"(<bolt id="b"/>)"
        R"(<connect a="b.head" b="p.hole" allow-interference="yes"/>)"
        R"(</assembly>)");
    EXPECT_TRUE(r.ok());
    ASSERT_EQ(r.warnings.size(), 1u);
    EXPECT_NE(r.warnings[0].message.find("write `true` or `false`"),
              std::string::npos);
    const auto& c = std::get<ConnectAttrs>(r.nodes[3].attrs);
    EXPECT_FALSE(c.allow_interference);
}

// ─── Deep nesting (M5) ─────────────────────────────────────────────

TEST(BodyParser, DeeplyNestedTree) {
    auto r = parse_body_str(
        R"(<part>)"
        R"(<group>)"
        R"(<group>)"
        R"(<difference>)"
        R"(<extrude height="10"><circle r="5"/></extrude>)"
        R"(<extrude height="11"><circle r="3"/></extrude>)"
        R"(</difference>)"
        R"(</group>)"
        R"(</group>)"
        R"(</part>)");
    EXPECT_TRUE(r.ok());
    // Walk parents to count depth from circle r=5 back to part.
    std::uint32_t depth = 0;
    std::uint32_t idx = NO_NODE;
    for (std::uint32_t i = 0; i < r.nodes.size(); ++i) {
        if (r.nodes[i].type == NodeType::Circle) {
            const auto& c = std::get<CircleAttrs>(r.nodes[i].attrs);
            if (c.r_expr == "5") { idx = i; break; }
        }
    }
    ASSERT_NE(idx, NO_NODE);
    while (r.nodes[idx].parent != NO_NODE) {
        idx = r.nodes[idx].parent;
        ++depth;
    }
    // circle → extrude → difference → group → group → part = 5 steps
    EXPECT_EQ(depth, 5u);
}

// ─── texture attributes (spec 0.3 §5.1) ──────────────────────────────

TEST(BodyParser, PartTextureAttrs) {
    auto r = parse_body_str(
        R"XML(<part name="wall" color="#888" texture="brick.png" texture-scale="{2 * 125}"/>)XML");
    ASSERT_EQ(r.nodes.size(), 1u);
    const auto& p = std::get<PartAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(p.color, "#888");
    EXPECT_EQ(p.texture.src, "brick.png");
    EXPECT_EQ(p.texture.scale_expr, "{2 * 125}");
    EXPECT_TRUE(p.texture.data.empty());
    EXPECT_TRUE(p.texture.type.empty());
    EXPECT_FALSE(p.texture.empty());
}

TEST(BodyParser, PartTextureEmbeddedForm) {
    auto r = parse_body_str(
        R"XML(<part texture-data="QUJDRA==" texture-type="image/jpeg"/>)XML");
    const auto& p = std::get<PartAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(p.texture.data, "QUJDRA==");
    EXPECT_EQ(p.texture.type, "image/jpeg");
    EXPECT_TRUE(p.texture.src.empty());
}

TEST(BodyParser, PartWithoutTextureHasEmptyTextureAttrs) {
    auto r = parse_body_str(R"XML(<part name="p" color="red"/>)XML");
    const auto& p = std::get<PartAttrs>(r.nodes[0].attrs);
    EXPECT_TRUE(p.texture.empty());
    EXPECT_TRUE(p.texture.scale_expr.empty());
}

TEST(BodyParser, DefTextureAttrs) {
    // <def> carries the same quartet (the bundler's carrier for an
    // imported <part texture>).
    auto r = parse_body_str(
        R"XML(<def name="plank" texture="oak.jpg" texture-scale="40"/>)XML");
    const auto& d = std::get<DefAttrs>(r.nodes[0].attrs);
    EXPECT_EQ(d.texture.src, "oak.jpg");
    EXPECT_EQ(d.texture.scale_expr, "40");
}

// ─── What may and must be written on an element ─────────────────────

TEST(BodyChecks, AnUnknownAttributeIsNamedWithTheNearestOne) {
    EXPECT_TRUE(has(complaint(
        R"(<part name="p"><extrude heigth="5" height="5"><circle r="1"/></extrude></part>)"),
        "<extrude> has no attribute `heigth`; did you mean `height`?"));
    EXPECT_TRUE(has(complaint(
        R"(<part name="p"><extrude height="5"><circle r="1" radius="2"/></extrude></part>)"),
        "<circle> has no attribute `radius`; did you mean `r`?"));
    EXPECT_TRUE(has(complaint(
        R"(<part name="p"><union colour="red"/></part>)"),
        "<union> has no attribute `colour`; it takes none"));
    EXPECT_TRUE(has(complaint(
        R"(<part name="p"><fillet radius="1" edges="all"/></part>)"),
        "it takes `radius` `select`"));
}

TEST(BodyChecks, AMissingRequiredAttributeIsNamed) {
    EXPECT_EQ(complaint(R"(<part name="p"><extrude><circle r="1"/></extrude></part>)"),
              "<extrude> needs `height`");
    EXPECT_EQ(complaint(R"(<part name="p"><extrude height="1"><circle/></extrude></part>)"),
              "<circle> needs `r`");
    EXPECT_EQ(complaint(R"(<part name="p"><extrude height="1"><circle r=""/></extrude></part>)"),
              "<circle> needs `r`");
    EXPECT_EQ(complaint(R"(<part name="p"><revolve><rect width="1" height="1"/></revolve></part>)"),
              "<revolve> needs `axis`");

    // The misspelt attribute and the one it left missing are both said.
    const auto r = parse_body_str(
        R"(<part name="p"><extrude heigth="5"><circle r="1"/></extrude></part>)");
    ASSERT_EQ(r.errors.size(), 2u);
    EXPECT_TRUE(has(r.errors[0].message, "did you mean `height`?"));
    EXPECT_EQ(r.errors[1].message, "<extrude> needs `height`");
    EXPECT_EQ(r.errors[0].category, ParseError::Schema);
}

TEST(BodyChecks, AParamElementSaysValueWhenDefaultIsWritten) {
    const auto r = parse_body_str(
        R"(<def name="d"><param name="w" default="3"/></def>)");
    ASSERT_EQ(r.errors.size(), 2u);
    EXPECT_EQ(r.errors[0].message,
              "<param> has no attribute `default`; the default is written `value`");
    EXPECT_EQ(r.errors[1].message, "<param> needs `value`");
}

TEST(BodyChecks, APatternNamesTheAttributeItsTypeDoesNotRead) {
    const auto pattern = [](const std::string& attributes) {
        return "<part name=\"p\"><pattern count=\"3\" " + attributes + ">"
               "<extrude height=\"1\"><circle r=\"1\"/></extrude></pattern></part>";
    };
    EXPECT_TRUE(has(complaint(pattern("type=\"circular\" spacing=\"5\"")),
                    "<pattern type=\"circular\"> does not read `spacing`"));
    EXPECT_TRUE(has(complaint(pattern("type=\"linear\" spacing=\"5\" angle=\"90\"")),
                    "<pattern type=\"linear\"> does not read `angle`"));
    EXPECT_TRUE(parse_body_str(pattern("type=\"circular\" angle=\"90\"")).ok());
    EXPECT_TRUE(parse_body_str(pattern("type=\"linear\" spacing=\"5\"")).ok());
}

TEST(BodyChecks, ACutNeedsATypeOrACutter) {
    const std::string box =
        "<extrude height=\"5\"><rect width=\"4\" height=\"4\"/></extrude>";
    const auto cut = [&](const std::string& attributes, const std::string& more) {
        return "<part name=\"p\"><cut face=\"end\" " + attributes + ">" + box +
               more + "</cut></part>";
    };
    EXPECT_TRUE(has(complaint(cut("", "")), "<cut> cuts nothing; give it `type`"));
    EXPECT_TRUE(has(complaint(cut("angle=\"30\"", "")), "<cut> cuts nothing"));
    EXPECT_TRUE(parse_body_str(cut("type=\"miter\" angle=\"30\"", "")).ok());
    EXPECT_TRUE(parse_body_str(cut("", box)).ok());
}

TEST(BodyChecks, BooleansAreTrueOrFalse) {
    EXPECT_TRUE(has(complaint(
        R"(<part name="p"><extrude height="1" symmetric="yes"><circle r="1"/></extrude></part>)"),
        "<extrude symmetric=\"yes\">: write `true` or `false`"));
    EXPECT_TRUE(parse_body_str(
        R"(<part name="p"><extrude height="1" symmetric="false"><circle r="1"/></extrude></part>)").ok());
}

TEST(BodyChecks, NumbersWithAUnitACommaOrAnOperatorTheLanguageLacks) {
    const auto in_circle = [](const char* r) {
        return complaint(std::string(R"(<part name="p"><extrude height="1"><circle r=")")
                         + r + R"("/></extrude></part>)");
    };
    EXPECT_TRUE(has(in_circle("10mm"), "<circle r=\"10mm\">: "));
    EXPECT_TRUE(has(in_circle("10mm"), "mm"));
    EXPECT_TRUE(has(in_circle("1,5"), "1.5"));
    EXPECT_TRUE(has(in_circle("{2 ^ 3}"), "pow(a, b)"));
    EXPECT_TRUE(has(in_circle("{2 &gt; 1}"), "no comparisons"));

    const auto r = parse_body_str(
        R"(<part name="p"><extrude height="1"><circle r="10mm"/></extrude></part>)");
    ASSERT_EQ(r.errors.size(), 1u);
    EXPECT_EQ(r.errors[0].category, ParseError::Expression);

    // Blocks inside a transform or path data are checked too.
    EXPECT_TRUE(has(complaint(
        R"x(<part name="p"><group transform="translate({2 ^ 3}, 0, 0)"/></part>)x"),
        "pow(a, b)"));

    // An older file keeps what was read of the value then.
    const auto older = parse_older(
        R"(<part name="p"><extrude height="1"><circle r="10mm"/></extrude></part>)");
    ASSERT_EQ(older.warnings.size(), 1u);
    EXPECT_TRUE(has(older.warnings[0].message, "; read as `10`"));
    for (const auto& n : older.nodes) {
        if (n.type == NodeType::Circle) {
            EXPECT_EQ(std::get<CircleAttrs>(n.attrs).r_expr, "10");
        }
    }
}

TEST(BodyChecks, WhatIsReadButNotDrawn) {
    EXPECT_EQ(complaint(R"(<part name="p"/><extrude height="5"><rect width="3" height="3"/></extrude>)"),
              "<extrude> is outside every <part>, so it is not drawn; move it"
              " into one");
    EXPECT_TRUE(has(complaint(
        R"(<part name="p"><group><part name="q"/></group></part>)"),
        "<part> inside another element is not drawn"));
    // In an assembly an instance holds the instances mated to it.
    EXPECT_TRUE(parse_body_str(
        R"(<assembly name="a"><plate><bolt at="hole" port="head"/></plate></assembly>)").ok());
}

TEST(BodyChecks, APortHasThreeNumbersAndADirection) {
    const auto port = [](const std::string& position, const std::string& rest) {
        return "<part name=\"p\"><port name=\"top\" position=\"" + position +
               "\" " + rest + "/></part>";
    };
    const std::pair<std::string, const char*> wrong[] = {
        { port("0 0", "normal=\"+z\""),
          "<port name=\"top\" position=\"0 0\">: write three numbers" },
        { port("0 0 0 9 9", "normal=\"+z\""), "write three numbers" },
        { port("0 0 {a + b} 1", "normal=\"+z\""), "write three numbers" },
        { port("0 0 0", "normal=\"up\""), "or an axis such as `+z`" },
        { port("0 0 0", "normal=\"0 0 0\""), "it is not zero" },
        { port("0 0 0", "normal=\"+z\" up=\"1 0\""), "up=\"1 0\"" },
    };
    for (const auto& [body, why] : wrong) {
        EXPECT_TRUE(has(complaint(body), why)) << body << complaint(body);
    }
    for (const auto& body : { port("0 {a + b} -1", "normal=\"0 {n} 0\""),
                              port("{ 1 } 2 3", "normal=\"-x\" up=\"0 1 1\"") }) {
        EXPECT_TRUE(parse_body_str(body).ok()) << body;
    }
}

TEST(BodyChecks, AnElementStandsWhereItIsRead) {
    const std::string solid = R"(<extrude height="1"><circle r="1"/></extrude>)";
    const std::pair<std::string, const char*> wrong[] = {
        { R"(<part name="p"><circle r="1"/></part>)", "<circle> inside <part> is a 2D shape" },
        { "<part name=\"p\"><union>" + solid + R"(<rect width="1" height="1"/></union></part>)",
          "<rect> inside <union> is a 2D shape" },
        { "<def name=\"d\">" + solid + R"(<path d="M 0 0 L 1 0 L 1 1 Z"/></def>)",
          "<path> inside <def> is a 2D shape" },
        { "<part name=\"p\"><group><sketch><circle r=\"1\"/></sketch></group></part>",
          "<sketch> inside <group> draws nothing" },
        { R"(<part name="p"><extrude height="1"><circle r="1"/><port name="a" position="0 0 0" normal="+z"/></extrude></part>)",
          "<port> inside <extrude> is not read" },
        { R"(<part name="p"><extrude height="1"><rect width="1" height="1"><circle r="1"/></rect></extrude></part>)",
          "<circle> inside <rect> is not read: <rect> holds nothing" },
        { "<part name=\"p\"><group><param name=\"a\" value=\"1\"/>" + solid + "</group></part>",
          "<param> inside <group> is not read" },
        { "<def name=\"d\"><def name=\"e\">" + solid + "</def></def>",
          "<def> inside <def> has no place" },
        { "<part name=\"p\"><script>x = 1</script>" + solid + "</part>",
          "<script> inside <part> has no place" },
        { "<part name=\"p\"><connect a=\"b.c\" b=\"d.e\"/>" + solid + "</part>",
          "<connect> inside <part> is not read" },
    };
    for (const auto& [body, why] : wrong) {
        // Once, whatever the element holds.
        EXPECT_TRUE(has(complaint(body), why)) << body;
    }
    for (const std::string& body : {
            // 2D shapes alone in a def.
            std::string(R"(<def name="d"><group><circle r="1"/></group></def>)"),
            std::string("<part name=\"p\"><loft><for var=\"i\" from=\"0\" to=\"1\" steps=\"2\">"
            "<group transform=\"translate(0,0,{i})\"><sketch><circle r=\"1\"/>"
            "</sketch></group></for></loft></part>"),
            std::string(R"(<part name="p"><sweep><circle r="1"/><helix radius="5" pitch="2" turns="4"/></sweep></part>)") }) {
        const auto r = parse_body_str(body);
        EXPECT_TRUE(r.ok()) << body << "\n" << (r.ok() ? "" : r.errors[0].message);
    }
}

TEST(BodyChecks, AnUnknownElementNamesTheNearest) {
    const auto r = parse_body_str(R"(<part name="p"><Extrude height="1"/></part>)");
    ASSERT_EQ(r.errors.size(), 1u);
    EXPECT_EQ(r.errors[0].message,
              "unknown element <Extrude>; did you mean <extrude>?");
}

TEST(BodyChecks, AnAttributeWrittenTwiceOrARangeBesideValues) {
    EXPECT_EQ(complaint(R"(<part name="p"><blk len="10" len="20"/></part>)"),
              "<blk len> is written twice; the first value, `10`, is used");
    EXPECT_TRUE(has(complaint(
        R"(<part name="p"><for var="i" from="0" to="1" steps="2" values="5 6"/></part>)"),
        "<for> has both `values` and a range; `values` is used"));
}

TEST(BodyChecks, AValuePassedToAParamIsCheckedLikeAnyNumber) {
    const std::string body =
        R"(<part name="p"><bolt len="2cm"/></part>)";
    EXPECT_TRUE(has(complaint(body), "<bolt len=\"2cm\">: "));
    const auto older = parse_older(body);
    for (const auto& n : older.nodes) {
        if (n.type != NodeType::Instance) continue;
        EXPECT_EQ(std::get<InstanceAttrs>(n.attrs).param_overrides.at("len"), "2");
    }
    EXPECT_TRUE(parse_body_str(
        R"(<part name="p"><bolt id="b-1" len="{w * 2}"/></part>)").errors.empty());
}

TEST(BodyChecks, AHyphenatedNameThatIsNotDeclaredIsExplained) {
    BodyContext context;
    context.params = { "w" };
    const auto r = parse_body(
        R"(<part name="p"><param name="wall-t" value="2"/>)"
        R"(<extrude height="{w-2}"><circle r="{w - wall-t}"/></extrude></part>)",
        0, 1, context);
    ASSERT_EQ(r.errors.size(), 1u);
    EXPECT_TRUE(has(r.errors[0].message, "`w-2` is read as one name"));
    EXPECT_TRUE(has(r.errors[0].message, "`w - 2`"));
}

TEST(BodyChecks, NamesAreKebabCase) {
    EXPECT_TRUE(has(complaint(R"(<part name="My Part"/>)"),
                    "<part name=\"My Part\">: a name starts with a lowercase letter"));
    EXPECT_FALSE(complaint(R"(<def name="Hex_Bolt"/>)").empty());
    EXPECT_FALSE(complaint(R"(<part name="p"><port name="Top" position="0 0 0" normal="+z"/></part>)").empty());
    EXPECT_FALSE(complaint(R"(<part name="p"><group id="2nd"/></part>)").empty());
    EXPECT_FALSE(complaint(R"(<assembly name="a"><bolt id="B1"/></assembly>)").empty());
    // A loop may build an id.
    EXPECT_TRUE(parse_body_str(
        R"(<part name="p"><for var="i" from="0" to="1" steps="2"><group id="leg-{i}"/></for></part>)").ok());
}

TEST(BodyChecks, PortsAndParamsAreDeclaredOncePerParent) {
    EXPECT_TRUE(has(complaint(
        R"(<part name="p"><port name="top" position="0 0 0" normal="+z"/>)"
        R"(<port name="top" position="0 0 1" normal="+z"/></part>)"),
        "<port name=\"top\"> is declared twice here"));
    EXPECT_TRUE(has(complaint(
        R"(<def name="d"><param name="w" value="1"/><param name="w" value="2"/></def>)"),
        "<param name=\"w\"> is declared twice here"));
    // The same name in two parts is two ports.
    EXPECT_TRUE(parse_body_str(
        R"(<part name="a"><port name="top" position="0 0 0" normal="+z"/></part>)"
        R"(<part name="b"><port name="top" position="0 0 0" normal="+z"/></part>)").ok());
}

TEST(BodyChecks, ColoursAreHexOrAKnownName) {
    EXPECT_TRUE(has(complaint(R"(<part name="p" color="crimson"/>)"),
                    "<part color=\"crimson\">: a colour is `#rgb`, `#rrggbb` or one of aqua"));
    EXPECT_FALSE(complaint(R"(<part name="p"><group color="#12345"/></part>)").empty());
    EXPECT_TRUE(parse_body_str(R"(<part name="p" color="Orange"><group color="#abc"/></part>)").ok());
}

TEST(BodyChecks, LooseTextIsReported) {
    const auto msg = complaint("<part name=\"p\">\n  stray words\n</part>");
    EXPECT_TRUE(has(msg, "the text `stray words` is not inside an attribute"));

    // A frontmatter line below an XML comment was silently dropped.
    const auto r = parse_body_str(
        "<!-- sizes -->\nparam w = 4\n<part name=\"p\"/>", /*line_offset=*/3);
    ASSERT_EQ(r.errors.size(), 1u);
    EXPECT_TRUE(has(r.errors[0].message,
                    "`param w = 4` is below the first `<`"));
    EXPECT_TRUE(has(r.errors[0].message, "starts with `#`"));
    EXPECT_EQ(r.errors[0].source.line, 4u);
    EXPECT_EQ(r.errors[0].source.column, 1u);

    // A script is text, and so is a comment.
    EXPECT_TRUE(parse_body_str(
        "<script>function f() return 1 end</script><!-- note --><part name=\"p\"/>").ok());
}

TEST(BodyChecks, ControlCharactersNeverGetIntoTheDocument) {
    const std::string body =
        "<part name=\"p\" texture=\"a&#27;[31mb\"/><script>return '\x1b' -- &#7;</script>";
    const auto now = parse_body_str(body);
    ASSERT_EQ(now.errors.size(), 1u);
    EXPECT_TRUE(has(now.errors[0].message, "holds a control character"));
    EXPECT_FALSE(has_control_characters(now.errors[0].message));

    const auto older = parse_older(body);
    EXPECT_TRUE(older.ok());
    ASSERT_EQ(older.warnings.size(), 1u);
    EXPECT_EQ(std::get<PartAttrs>(older.nodes[0].attrs).texture.src, "a [31mb");
    EXPECT_FALSE(has_control_characters(
        std::get<ScriptAttrs>(older.nodes[1].attrs).source));
}

// ─── What only compiler output may say ──────────────────────────────

TEST(BodyCompiled, SrcIsBelievedOnlyInCompilerOutput) {
    const std::string body =
        R"(<sources><source id="0" path="a.cadml" hash="h"/></sources>)"
        R"(<part name="p" src="0:7:3"><group id="x#2" iteration="4" src="0:8:5"/></part>)";

    BodyContext compiled;
    compiled.compiled = true;
    const auto r = parse_body(body, 0, 1, compiled);
    ASSERT_TRUE(r.ok()) << r.errors[0].message;
    EXPECT_TRUE(r.warnings.empty());
    EXPECT_TRUE(r.compiled);
    EXPECT_EQ(r.nodes[2].source.line, 7u);
    EXPECT_EQ(r.nodes[2].source.column, 3u);
    EXPECT_EQ(r.nodes[3].iteration, 4u);

    // The compiler's own forms of a name pass; nothing else does, since
    // any file can say it is compiled.
    EXPECT_TRUE(parse_body(
        R"(<def name="lib.rail-2"><group id="lib.rail#12"/></def>)",
        0, 1, compiled).ok());
    for (const char* name : { "a\nerror: b", "A", "a..b", "a#", "a#x", ".a" }) {
        const auto forged = parse_body(
            "<part name=\"p\"><group id=\"" + std::string(name) + "\"/></part>",
            0, 1, compiled);
        ASSERT_EQ(forged.errors.size(), 1u) << name;
        EXPECT_TRUE(has(forged.errors[0].message, "a name starts with"));
    }

    // A hand-written file gets the position of what is written.
    const auto authored = parse_body_str(
        R"(<part name="p" src="0:7:3"><group iteration="4"/></part>)");
    EXPECT_FALSE(authored.compiled);
    ASSERT_EQ(authored.errors.size(), 2u);
    EXPECT_TRUE(has(authored.errors[0].message,
                    "<part>: `src` is written by the compiler"));
    EXPECT_TRUE(has(authored.errors[1].message,
                    "<group> has no attribute `iteration`"));
    EXPECT_EQ(authored.nodes[0].source.line, 1u);
    EXPECT_EQ(authored.nodes[1].iteration, UINT32_MAX);

    // Before 0.4 the table was the only mark of compiler output.
    const auto v03 = parse_older(body);
    EXPECT_TRUE(v03.ok());
    EXPECT_TRUE(v03.compiled);
    EXPECT_EQ(v03.nodes[2].source.line, 7u);
    const auto v03_authored =
        parse_older(R"(<part name="p" src="0:7:3"/>)");
    EXPECT_TRUE(v03_authored.ok());
    EXPECT_FALSE(v03_authored.compiled);
    EXPECT_EQ(v03_authored.warnings.size(), 1u);
    EXPECT_EQ(v03_authored.nodes[0].source.line, 1u);
}

TEST(BodyCompiled, SrcMustNameAListedSourceAndBeWellFormed) {
    BodyContext compiled;
    compiled.compiled = true;
    for (const char* bad : {"1:2:3", "99:1:1", "-1:0:0", "banana", "0", "0:1:2:3",
                            "0:4294967296:1", "0:1:"}) {
        const auto r = parse_body(
            std::string(R"(<sources><source id="0" path="a" hash="h"/></sources>)"
                        R"(<part name="p" src=")") + bad + R"("/>)",
            0, 1, compiled);
        ASSERT_EQ(r.errors.size(), 1u) << bad;
        EXPECT_TRUE(has(r.errors[0].message,
                        "`src` is `file:line:column`, with `file` one of the 1 listed"))
            << bad;
    }
    // Without a table there is nothing to point into.
    EXPECT_FALSE(parse_body(R"(<part name="p" src="0:1:1"/>)", 0, 1, compiled).ok());
    EXPECT_TRUE(parse_body(R"(<part name="p"/>)", 0, 1, compiled).ok());
}

TEST(BodyCompiled, StlSrcIsAFileToReadUnlessCompiled) {
    const auto authored = parse_body_str(
        R"(<part name="p"><stl src="0:1:1"/></part>)");
    ASSERT_TRUE(authored.ok());
    EXPECT_EQ(std::get<StlAttrs>(authored.nodes[1].attrs).src, "0:1:1");

    BodyContext compiled;
    compiled.compiled = true;
    const auto r = parse_body(
        R"(<sources><source id="0" path="a" hash="h"/></sources>)"
        R"(<part name="p"><stl data="AAAA" src="0:3:5"/></part>)", 0, 1, compiled);
    ASSERT_TRUE(r.ok());
    EXPECT_TRUE(std::get<StlAttrs>(r.nodes[3].attrs).src.empty());
    EXPECT_EQ(r.nodes[3].source.line, 3u);
}

TEST(BodyParser, AScriptInSeveralCdataSectionsIsReadWhole) {
    const auto r = parse_body_str(
        "<script><![CDATA[a = ']]]]><![CDATA[>' ]]>b = 1</script>");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(std::get<ScriptAttrs>(r.nodes[0].attrs).source, "a = ']]>' b = 1");
}
