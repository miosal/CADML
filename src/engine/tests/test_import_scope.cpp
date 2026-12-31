// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org
//
// An imported file reads its own frontmatter params, never the importer's.

#include <cadml/compile/bundler.hpp>
#include <cadml/engine/flat_analysis.hpp>
#include <cadml/engine/flat_evaluator.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <string>

namespace {

using cadml::compile::CompileResult;

CompileResult compile_two(const std::string& part, const std::string& host_head,
                           const std::string& host_body) {
    return cadml::compile::compile_in_memory(
        { { "part.cadml", "version 0.3\n" + part },
          { "host.cadml", "version 0.3\nimport \"part.cadml\" as p\n" +
                              host_head + host_body } },
        "host.cadml");
}

struct Size { double x = 0, z = 0; };

Size size_of(const CompileResult& r) {
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    if (!r.ok()) return {};
    const auto er = cadml::engine::evaluate_flat(r.document);
    if (er.parts.empty()) { ADD_FAILURE() << "no parts"; return {}; }
    const auto& vs = er.parts[0].mesh.vertices;
    if (vs.empty()) { ADD_FAILURE() << "no geometry"; return {}; }
    auto lo = vs[0], hi = vs[0];
    for (const auto& v : vs) {
        lo.x = std::min(lo.x, v.x); hi.x = std::max(hi.x, v.x);
        lo.z = std::min(lo.z, v.z); hi.z = std::max(hi.z, v.z);
    }
    return { hi.x - lo.x, hi.z - lo.z };
}

std::string box(const std::string& h) {
    return "<extrude height=\"" + h + "\"><rect width=\"10\" height=\"10\"/></extrude>";
}

const std::string kHost = "<part name=\"s\"><p/></part>";
const std::string kPost = "param height = 5\n<def name=\"body\">" + box("{height}") +
                          "</def><part name=\"post\"><body/></part>";
const std::string kRail =
    "param n = 3\n<part name=\"rail\"><for var=\"i\" from=\"0\" to=\"{n - 1}\""
    " steps=\"{n}\"><group transform=\"translate({i * 20}, 0, 0)\">" + box("5") +
    "</group></for></part>";

}  // namespace

TEST(ImportScope, HelperDefIgnoresTheImportersParam) {
    EXPECT_NEAR(size_of(compile_two(kPost, "param height = 40\n", kHost)).z, 5, 1e-6);
}

TEST(ImportScope, HelperDefResolvesWhenTheImporterHasNoSuchParam) {
    EXPECT_NEAR(size_of(compile_two(kPost, "", kHost)).z, 5, 1e-6);
}

TEST(ImportScope, InstanceOverrideReachesHelperDefs) {
    EXPECT_NEAR(size_of(compile_two(kPost, "param height = 40\n",
        "<part name=\"s\"><p height=\"8\"/></part>")).z, 8, 1e-6);
}

TEST(ImportScope, BracketedArithmeticIgnoresTheImportersParam) {
    const auto part = "param w = 6\n<part name=\"b\">" + box("{(w + 2) / 2}") + "</part>";
    EXPECT_NEAR(size_of(compile_two(part, "param w = 40\n", kHost)).z, 4, 1e-6);
    EXPECT_NEAR(size_of(compile_two(part, "",
        "<part name=\"s\"><p w=\"10\"/></part>")).z, 6, 1e-6);
}

TEST(ImportScope, FunctionCallReadsTheFilesOwnParam) {
    const auto part = "param w = 5\n<part name=\"b\">" + box("{math.max(w, 3)}") + "</part>";
    EXPECT_NEAR(size_of(compile_two(part, "param w = 40\n", kHost)).z, 5, 1e-6);
    EXPECT_NEAR(size_of(compile_two(part, "", kHost)).z, 5, 1e-6);
    EXPECT_NEAR(size_of(compile_two(part, "",
        "<part name=\"s\"><p w=\"8\"/></part>")).z, 8, 1e-6);
}

TEST(ImportScope, RepeatCountReadsTheFilesOwnParam) {
    EXPECT_NEAR(size_of(compile_two(kRail, "", kHost)).x, 50, 1e-6);
    EXPECT_NEAR(size_of(compile_two(kRail, "param n = 5\n", kHost)).x, 50, 1e-6);
}

TEST(ImportScope, LoopVariableMayShareAnImportersParamName) {
    EXPECT_NEAR(size_of(compile_two(kRail, "param i = 9\n", kHost)).x, 50, 1e-6);
}

TEST(ImportScope, PatternReadsTheFilesOwnParams) {
    const auto part = "param n = 3\nparam pitch = 20\n<part name=\"b\"><pattern type=\"linear\""
        " count=\"{n}\" spacing=\"{pitch}\" axis=\"+x\">" + box("5") + "</pattern></part>";
    EXPECT_NEAR(size_of(compile_two(part, "", kHost)).x, 50, 1e-6);
}

TEST(ImportScope, InstanceSetsARepeatCount) {
    EXPECT_NEAR(size_of(compile_two(kRail, "",
        "<part name=\"s\"><p n=\"5\"/></part>")).x, 90, 1e-6);
    // Each value gets its own copy of the part; equal values share one.
    const auto r = compile_two(kRail, "param m = 5\n",
        "<part name=\"s\"><p/><p n=\"{m}\"/><p n=\"5\"/><p n=\"3\"/><p n=\"2\"/></part>");
    EXPECT_NEAR(size_of(r).x, 90, 1e-6);
    EXPECT_EQ(r.document.defs.size(), 3u);
}

TEST(ImportScope, RepeatCountSetOnAnInstanceReachesHelperDefs) {
    // The count is in a def the part draws, and passed through a second file.
    const std::string rail = "version 0.4\nparam n = 3\n<def name=\"row\">"
        "<for var=\"i\" from=\"0\" to=\"{n - 1}\" steps=\"{n}\">"
        "<group transform=\"translate({i * 20}, 0, 0)\">" + box("5") +
        "</group></for></def><part name=\"rail\"><row/></part>";
    const auto r = cadml::compile::compile_in_memory(
        { { "rail.cadml", rail },
          { "mid.cadml", "version 0.4\nimport \"rail.cadml\" as rail\nparam k = 2\n"
                "<part name=\"m\"><rail n=\"{k + 1}\"/></part>" },
          { "host.cadml", "version 0.4\nimport \"mid.cadml\" as m\n"
                "<part name=\"s\"><m k=\"5\"/></part>" } },
        "host.cadml");
    EXPECT_NEAR(size_of(r).x, 110, 1e-6);
}

TEST(ImportScope, RepeatCountFromADefsOwnParamOrALoopVariable) {
    const std::string row = "<def name=\"row\"><param name=\"n\" value=\"2\"/>"
        "<for var=\"i\" from=\"0\" to=\"{n - 1}\" steps=\"{n}\">"
        "<group transform=\"translate({i * 20}, 0, 0)\">" + box("5") +
        "</group></for></def>";
    auto width = [&](const std::string& body) {
        return size_of(cadml::compile::compile_in_memory({ { "host.cadml",
            "version 0.4\n" + row + "<part name=\"s\">" + body + "</part>" } },
            "host.cadml")).x;
    };
    EXPECT_NEAR(width("<row/>"), 30, 1e-6);
    EXPECT_NEAR(width("<row n=\"4\"/>"), 70, 1e-6);
    EXPECT_NEAR(width("<for var=\"k\" values=\"3 6\"><row n=\"{k}\"/></for>"),
                110, 1e-6);
    // Only a param the def declares can be set on it (spec §6.7).
    const auto r = cadml::compile::compile_in_memory({ { "host.cadml",
        "version 0.4\nparam m = 2\n<def name=\"d\"><for var=\"i\" from=\"1\""
        " to=\"2\" steps=\"{m}\">" + box("{i}") + "</for></def>"
        "<part name=\"s\"><d m=\"4\"/></part>" } }, "host.cadml");
    ASSERT_EQ(r.errors.size(), 1u);
    EXPECT_NE(r.errors[0].message.find("declares no such param"), std::string::npos);
}

TEST(ImportScope, InstanceSetsAPatternCount) {
    const auto part = "param n = 3\n<part name=\"b\"><pattern type=\"linear\""
        " count=\"{n}\" spacing=\"20\" axis=\"+x\">" + box("5") + "</pattern></part>";
    EXPECT_NEAR(size_of(compile_two(part, "",
        "<part name=\"s\"><p n=\"6\"/></part>")).x, 110, 1e-6);
}

TEST(ImportScope, RepeatCountMustBeKnownWhenCompiling) {
    const auto r = compile_two(kRail, "", "<part name=\"s\"><p n=\"{nowhere}\"/></part>");
    ASSERT_FALSE(r.ok());
    EXPECT_NE(r.errors[0].message.find("depends on `n`, so its value must be a"
                                       " number known when compiling"),
              std::string::npos) << r.errors[0].message;
}

TEST(ImportScope, AProfileFromAScriptInALongLoop) {
    const auto r = cadml::compile::compile_string("version 0.4\n"
        "<script>function side(w) return cadml.path({{0,0}, {w,0}, {w,1}})"
        " end</script>\n"
        "<def name=\"d\"><param name=\"w\" value=\"5\"/>"
        "<extrude height=\"1\"><path d=\"{side(w)}\"/></extrude></def>"
        "<part name=\"s\"><for var=\"i\" from=\"1\" to=\"2000\" steps=\"2000\">"
        "<group transform=\"translate(0, 0, {i})\"><d w=\"{5 + i / 10}\"/></group>"
        "</for></part>");
    EXPECT_TRUE(r.ok());
}

TEST(ImportScope, NumberOfCopiesIsBounded) {
    std::string body = "<part name=\"s\">";
    for (int i = 1; i <= 5000; ++i) body += "<p n=\"" + std::to_string(i) + "\"/>";
    const auto r = compile_two("param n = 1000\n<part name=\"b\"><pattern type=\"linear\""
        " count=\"{1 + n % 2}\" spacing=\"20\" axis=\"+x\">" + box("5") + "</pattern></part>",
        "", body + "</part>");
    ASSERT_EQ(r.errors.size(), 1u);
    EXPECT_NE(r.errors[0].message.find("too many variants"), std::string::npos);
}

// A gear in one file, cut by a script from its tooth count.
const std::string kGear = "param teeth = 12\n"
    "<script lang=\"lua\">function side() return teeth end\n"
    "function twice(x) return 2 * x end</script>\n"
    "<part name=\"gear\"><extrude height=\"{twice(teeth)}\">"
    "<rect width=\"{side()}\" height=\"1\"/></extrude></part>";

TEST(ImportScope, GearUsedTwiceWithDifferentToothCounts) {
    const auto r = compile_two(kGear, "",
        "<part name=\"s\"><p teeth=\"12\"/><group transform=\"translate(100, 0, 0)\">"
        "<p teeth=\"40\"/></group></part>");
    EXPECT_NEAR(size_of(r).x, 140, 1e-6);
    EXPECT_NEAR(size_of(r).z, 80, 1e-6);
}

TEST(ImportScope, ToothCountFromAParamOfTheHost) {
    const auto r = compile_two(kGear, "param n = 40\n",
        "<part name=\"s\"><p teeth=\"{n}\"/></part>");
    EXPECT_NEAR(size_of(r).x, 40, 1e-6);
    EXPECT_NEAR(size_of(r).z, 80, 1e-6);
}

TEST(ImportScope, ToothCountPassedThroughTwoImports) {
    const auto r = cadml::compile::compile_in_memory(
        { { "gear.cadml", "version 0.4\n" + kGear },
          { "pair.cadml", "version 0.4\nimport \"gear.cadml\" as gear\nparam n = 20\n"
                "<part name=\"pair\"><gear teeth=\"{n}\"/>"
                "<group transform=\"translate(100, 0, 0)\"><gear teeth=\"{n * 2}\"/>"
                "</group></part>" },
          { "host.cadml", "version 0.4\nimport \"pair.cadml\" as pair\n"
                "<part name=\"s\"><pair n=\"30\"/></part>" } },
        "host.cadml");
    EXPECT_NEAR(size_of(r).x, 160, 1e-6);
    EXPECT_NEAR(size_of(r).z, 120, 1e-6);
}

TEST(ImportScope, PortPositionUsesTheAssemblysValueForAnOverride) {
    // `{d}` is the assembly's 30, not the part's own 5.
    const auto part = "param d = 5\nparam h = 1\n<part name=\"b\">" + box("{h}") +
        "<port name=\"top\" position=\"0 0 {h}\" normal=\"+z\" up=\"+x\"/>"
        "<port name=\"bot\" position=\"0 0 0\" normal=\"-z\" up=\"+x\"/></part>";
    EXPECT_NEAR(size_of(compile_two(part, "param d = 30\n",
        "<assembly name=\"s\"><p id=\"x\" h=\"{d}\"/><p id=\"y\" h=\"2\"/>"
        "<connect a=\"x.top\" b=\"y.bot\"/></assembly>")).z, 32, 1e-6);
}

TEST(ImportScope, OverrideReachesTheArgumentsOfNativeFunctions) {
    // A nut sized across its flats: only Lua calls are worked out once.
    const auto nut = "param af = 10\n<part name=\"b\">" +
        box("{max(af, 3) * cos(60)}") + "</part>";
    EXPECT_NEAR(size_of(compile_two(nut, "param af = 40\n", kHost)).z, 5, 1e-6);
    EXPECT_NEAR(size_of(compile_two(nut, "",
        "<part name=\"s\"><p af=\"13\"/></part>")).z, 6.5, 1e-6);
}

TEST(ImportScope, InstanceSetsAParamAScriptReads) {
    for (const std::string read : { "cadml.param(\"wall-t\")", "wall_t" }) {
        const auto part = "param wall-t = 3\nparam other = 1\n"
            "<script lang=\"lua\">function h() return " + read + " * 2 end</script>"
            "<part name=\"b\">" + box("{h()}") + "</part>";
        EXPECT_NEAR(size_of(compile_two(part, "param wall-t = 40\n", kHost)).z, 6, 1e-6);
        EXPECT_NEAR(size_of(compile_two(part, "",
            "<part name=\"s\"><p wall-t=\"5\"/></part>")).z, 10, 1e-6) << read;
        EXPECT_NEAR(size_of(compile_two(part, "",
            "<part name=\"s\"><p other=\"2\"/></part>")).z, 6, 1e-6);
    }
}

TEST(ImportScope, OverrideReachesDerivedParams) {
    const auto part = "param outer = 10\nparam wall = 2\nparam inner = {outer - wall}\n"
        "<part name=\"b\">" + box("{inner}") +
        "<port name=\"top\" position=\"0 0 {inner}\" normal=\"+z\" up=\"+x\"/>"
        "<port name=\"bot\" position=\"0 0 0\" normal=\"-z\" up=\"+x\"/></part>";
    EXPECT_NEAR(size_of(compile_two(part, "", kHost)).z, 8, 1e-6);
    EXPECT_NEAR(size_of(compile_two(part, "",
        "<part name=\"s\"><p outer=\"20\"/></part>")).z, 18, 1e-6);
    // A derived param that is passed itself keeps the passed value.
    EXPECT_NEAR(size_of(compile_two(part, "",
        "<part name=\"s\"><p outer=\"20\" inner=\"5\"/></part>")).z, 5, 1e-6);
    // Connection points move with it: 18 + 8.
    EXPECT_NEAR(size_of(compile_two(part, "",
        "<assembly name=\"s\"><p id=\"x\" outer=\"20\"/><p id=\"y\"/>"
        "<connect a=\"x.top\" b=\"y.bot\"/></assembly>")).z, 26, 1e-6);
}

TEST(ImportScope, OverrideReachesALocalDefsDerivedParams) {
    const auto r = cadml::compile::compile_in_memory({ { "host.cadml",
        "version 0.3\n<def name=\"d\"><param name=\"a\" value=\"1\"/>"
        "<param name=\"b\" value=\"{a * 2}\"/>" + box("{b}") +
        "</def><part name=\"s\"><d a=\"3\"/></part>" } }, "host.cadml");
    EXPECT_NEAR(size_of(r).z, 6, 1e-6);
}

// ─── Assemblies ──────────────────────────────────────────────────────

// A block `h` tall with a port on its top and one on its bottom.
const std::string kBlock = "param h = 1\n<part name=\"b\">" + box("{h}") +
    "<port name=\"top\" position=\"0 0 {h}\" normal=\"+z\" up=\"+x\"/>"
    "<port name=\"bot\" position=\"0 0 0\" normal=\"-z\" up=\"+x\"/></part>";

// Two blocks, 3 + 2 tall by default, mated inside an imported assembly.
const std::string kStack = "import \"block.cadml\" as p\nparam n = 3\n"
    "<assembly name=\"stack\"><p id=\"x\" h=\"{n}\">"
    "<p id=\"y\" at=\"top\" port=\"bot\" h=\"2\"/></p></assembly>";

cadml::compile::CompileResult compile_stack(const std::string& host,
                                             const std::string& version = "0.4") {
    const auto v = "version " + version + "\n";
    return cadml::compile::compile_in_memory(
        { { "block.cadml", v + kBlock }, { "stack.cadml", v + kStack },
          { "host.cadml", v + "import \"block.cadml\" as p\n"
                              "import \"stack.cadml\" as st\n" + host } },
        "host.cadml");
}

TEST(Assemblies, ImportedAssemblyKeepsItsMates) {
    EXPECT_NEAR(size_of(compile_stack("<part name=\"s\"><st/></part>")).z, 5, 1e-6);
    EXPECT_NEAR(size_of(compile_stack("<assembly name=\"s\"><st/></assembly>")).z, 5, 1e-6);
}

TEST(Assemblies, PortOfAnInstanceInsideAnImportedAssembly) {
    // Nested under it, as a sibling naming it, and by <connect>.
    for (const std::string body : {
             "<st><p at=\"y.top\" port=\"bot\" h=\"4\"/></st>",
             "<st id=\"a\"/><p at=\"a.y.top\" port=\"bot\" h=\"4\"/>",
             "<st id=\"a\"/><p id=\"z\" h=\"4\"/><connect a=\"z.bot\" b=\"a.y.top\"/>" }) {
        EXPECT_NEAR(size_of(compile_stack(
            "<assembly name=\"s\">" + body + "</assembly>")).z, 9, 1e-6) << body;
    }
}

TEST(Assemblies, ImportedAssemblyIsSolvedAgainForAPassedValue) {
    EXPECT_NEAR(size_of(compile_stack(
        "<assembly name=\"s\"><st id=\"a\" n=\"10\"/><st id=\"b\"/>"
        "<p at=\"a.y.top\" port=\"bot\" h=\"4\"/></assembly>")).z, 16, 1e-6);
}

TEST(Assemblies, TopLevelMateNamesTheInstanceItMatesTo) {
    EXPECT_NEAR(size_of(compile_stack(
        "<assembly name=\"s\"><p id=\"m\" h=\"3\"/>"
        "<p at=\"m.top\" port=\"bot\" h=\"4\"/></assembly>")).z, 7, 1e-6);
    const auto r = compile_stack(
        "<assembly name=\"s\"><p id=\"m\"/><p at=\"top\" port=\"bot\"/></assembly>");
    ASSERT_EQ(r.errors.size(), 1u);
    EXPECT_NE(r.errors[0].message.find("must say which instance it mates to"),
              std::string::npos) << r.errors[0].message;
}

TEST(Assemblies, PortWithoutUpGetsTheSketchRule) {
    auto stacked = [](const std::string& up_a, const std::string& up_b) {
        const std::string v = "version 0.4\n";
        // A 10 x 4 x 1 slab; mated flat face to flat face.
        const std::string slab = "<part name=\"b\"><extrude height=\"1\">"
            "<rect width=\"10\" height=\"4\"/></extrude>"
            "<port name=\"top\" position=\"0 0 1\" normal=\"+z\"" + up_a + "/>"
            "<port name=\"side\" position=\"10 0 0\" normal=\"+x\"" + up_b + "/></part>";
        return size_of(cadml::compile::compile_in_memory(
            { { "slab.cadml", v + slab },
              { "host.cadml", v + "import \"slab.cadml\" as p\n<assembly name=\"s\">"
                    "<p id=\"m\"><p at=\"top\" port=\"side\"/></p></assembly>" } },
            "host.cadml"));
    };
    const auto written = stacked(" up=\"+y\"", " up=\"+z\"");
    const auto derived = stacked("", "");
    EXPECT_NEAR(derived.x, written.x, 1e-6);
    EXPECT_NEAR(derived.z, written.z, 1e-6);
    EXPECT_NEAR(derived.z, 11, 1e-6);
}

TEST(Assemblies, InstanceIdsAreUnique) {
    // A generated id steps past one the author wrote.
    const auto r = compile_stack(
        "<assembly name=\"s\"><p/><p/><p id=\"p\"/></assembly>");
    ASSERT_TRUE(r.ok());
    const auto flat = r.flat_text;
    for (const std::string id : { "p#2", "p#3", "p" }) {
        EXPECT_NE(flat.find("<group id=\"" + id + "\""), std::string::npos) << id;
    }
    // The same id written twice: an error from 0.4, a warning before.
    const std::string twice = "<assembly name=\"s\"><p id=\"k\"/><p id=\"k\"/></assembly>";
    const auto now = compile_stack(twice);
    ASSERT_EQ(now.errors.size(), 1u);
    EXPECT_NE(now.errors[0].message.find("instance id `k` is used twice"),
              std::string::npos);
    const auto before = compile_stack(twice, "0.3");
    EXPECT_TRUE(before.ok());
    EXPECT_NE(before.warnings.at(0).message.find("this is an error from version 0.4"),
              std::string::npos);
}

// ─── Units ───────────────────────────────────────────────────────────

cadml::compile::CompileResult compile_units(const std::string& host_units,
                                             const std::string& body,
                                             const std::string& version = "0.4") {
    const auto v = "version " + version + "\n";
    return cadml::compile::compile_in_memory(
        { { "block.cadml", v + "units mm\n" + kBlock },
          { "host.cadml", v + "units " + host_units +
                "\nimport \"block.cadml\" as p\n" + body } },
        "host.cadml");
}

TEST(Units, ImportedPartIsScaledIntoTheImportingFilesUnits) {
    // 10 mm wide and 5 mm tall is 1 cm by 0.5 cm.
    const auto size = size_of(compile_units("cm", "<part name=\"s\"><p h=\"5\"/></part>"));
    EXPECT_NEAR(size.x, 1, 1e-9);
    EXPECT_NEAR(size.z, 0.5, 1e-9);
    EXPECT_NEAR(size_of(compile_units("mm", "<part name=\"s\"><p h=\"5\"/></part>")).z,
                5, 1e-9);
}

TEST(Units, MatesUseTheScaledPorts) {
    EXPECT_NEAR(size_of(compile_units("cm",
        "<assembly name=\"s\"><p h=\"5\"><p at=\"top\" port=\"bot\" h=\"20\"/></p>"
        "</assembly>")).z, 2.5, 1e-9);
}

TEST(Units, AnOlderImportIsToldAgainstTheEntryFile) {
    const auto r = cadml::compile::compile_in_memory(
        { { "block.cadml", "version 0.3\nunits cm\n" + kBlock },
          { "host.cadml", "version 0.4\nunits mm\nimport \"block.cadml\" as p\n"
                          "<part name=\"s\"><p/></part>" } }, "host.cadml");
    ASSERT_EQ(r.warnings.size(), 1u);
    EXPECT_NE(r.warnings[0].message.find("other units than the entry file, which"),
              std::string::npos) << r.warnings[0].message;
}

TEST(Units, OlderEntryFilesStayUnscaledWithAWarning) {
    const auto r = compile_units("cm", "<part name=\"s\"><p h=\"5\"/><p/></part>", "0.3");
    EXPECT_NEAR(size_of(r).z, 5, 1e-9);
    ASSERT_EQ(r.warnings.size(), 1u);
    EXPECT_NE(r.warnings[0].message.find("drawn unscaled: 10 times its real size"),
              std::string::npos) << r.warnings[0].message;
    EXPECT_TRUE(compile_units("mm", "<part name=\"s\"><p/></part>", "0.3").warnings.empty());
}
