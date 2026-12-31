// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org
//
// What an instance passes must reach everything that reads it: loops,
// helper defs of an imported file, and params derived from it.

#include <cadml/compile/bundler.hpp>

#include <gtest/gtest.h>

#include <string>
#include <vector>

using namespace cadml::compile;

namespace {

bool contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

std::size_t count(const std::string& text, const std::string& needle) {
    std::size_t n = 0;
    for (auto at = text.find(needle); at != std::string::npos;
         at = text.find(needle, at + 1)) ++n;
    return n;
}

std::string first_message(const CompileResult& r) {
    return r.errors.empty() ? std::string() : r.errors[0].message;
}

// The text of `<def name="NAME"` up to its end tag.
std::string def_text(const std::string& flat, const std::string& name) {
    const auto begin = flat.find("<def name=\"" + name + "\"");
    if (begin == std::string::npos) return {};
    return flat.substr(begin, flat.find("</def>", begin) - begin);
}

}  // namespace

TEST(ValuesPassed, LoopBoundReadsANameAfterANumber) {
    // `5-n` is five minus n, not a name.
    const std::vector<InMemoryFile> files = {
        { "leaf.cadml",
          "version 0.4\nparam n = 3\n<part name=\"leaf\">"
          "<for var=\"i\" from=\"1\" to=\"{5-n}\" steps=\"{6-n}\">"
          "<group transform=\"translate({i * 20}, 0, 0)\">"
          "<extrude height=\"10\"><rect width=\"10\" height=\"10\"/></extrude>"
          "</group></for></part>" },
        { "top.cadml",
          "version 0.4\nimport \"leaf.cadml\"\n"
          "<part name=\"top\"><leaf n=\"1\"/></part>" },
    };
    const auto r = compile_in_memory(files, "top.cadml");
    ASSERT_TRUE(r.ok()) << first_message(r);
    EXPECT_EQ(count(def_text(r.flat_text, "leaf-2"), "<extrude"), 5u);
}

TEST(ValuesPassed, CountAndSizeBothReachAHelperDef) {
    const std::vector<InMemoryFile> files = {
        { "rail.cadml",
          "version 0.4\nparam w = 10\nparam n = 2\n"
          "<def name=\"row\">"
          "<for var=\"i\" from=\"0\" to=\"{n - 1}\" steps=\"{n}\">"
          "<group transform=\"translate({i * w * 2}, 0, 0)\">"
          "<extrude height=\"1\"><rect width=\"{w}\" height=\"{w}\"/></extrude>"
          "</group></for></def>"
          "<part name=\"rail\"><row/></part>" },
        { "top.cadml",
          "version 0.4\nimport \"rail.cadml\"\n"
          "<part name=\"top\"><rail w=\"4\" n=\"3\"/></part>" },
    };
    const auto r = compile_in_memory(files, "top.cadml");
    ASSERT_TRUE(r.ok()) << first_message(r);
    // The copy of the part hands both on to the copy of its helper.
    EXPECT_TRUE(contains(def_text(r.flat_text, "rail-2"),
                         "<rail.row-2 n=\"{n}\" w=\"{w}\""));
    EXPECT_EQ(count(def_text(r.flat_text, "rail.row-2"), "<extrude"), 3u);
}

TEST(ValuesPassed, DefParamNamedLikeAFileParamHidesIt) {
    // `t` is the file's: 6, whatever the def's own `r` is given.
    const auto r = compile_string(
        "version 0.4\nparam r = 3\nparam t = {r * 2}\n"
        "<def name=\"disc\"><param name=\"r\" value=\"1\"/>"
        "<extrude height=\"{t}\"><rect width=\"{r}\" height=\"{r}\"/></extrude>"
        "</def>"
        "<part name=\"a\"><disc r=\"{t}\"/></part>");
    ASSERT_TRUE(r.ok()) << first_message(r);
    EXPECT_TRUE(r.warnings.empty());
    const auto disc = def_text(r.flat_text, "disc");
    EXPECT_TRUE(contains(disc, "name=\"t\" value=\"6\""));
    EXPECT_TRUE(contains(disc, "name=\"r\" value=\"1\""));
    EXPECT_EQ(count(disc, "name=\"r\""), 1u);

    // The compiled text reads back to the same.
    const auto again = compile_string(r.flat_text);
    ASSERT_TRUE(again.ok()) << first_message(again);
    EXPECT_EQ(again.flat_text, r.flat_text);
}

TEST(ValuesPassed, HiddenFileParamKeepsOlderFilesQuiet) {
    const auto r = compile_string(
        "version 0.3\nparam w = 3\nparam h = w*2\n"
        "<def name=\"dd\"><param name=\"w\" value=\"2\"/>"
        "<extrude height=\"{w+1}\"><circle r=\"1\"/></extrude></def>"
        "<part name=\"p\"><dd w=\"3\"/>"
        "<extrude height=\"{h}\"><circle r=\"1\"/></extrude></part>");
    ASSERT_TRUE(r.ok()) << first_message(r);
    EXPECT_TRUE(r.warnings.empty());
    EXPECT_TRUE(compile_string(r.flat_text).ok());
}

TEST(ValuesPassed, LoopVariableReachesCircleSegments) {
    const auto r = compile_string(
        "version 0.4\n<part name=\"a\">"
        "<for var=\"i\" values=\"3 8\"><extrude height=\"1\">"
        "<circle r=\"5\" segments=\"{i}\"/></extrude></for></part>");
    ASSERT_TRUE(r.ok()) << first_message(r);
    EXPECT_TRUE(contains(r.flat_text, "segments=\"3\""));
    EXPECT_TRUE(contains(r.flat_text, "segments=\"8\""));
}

// ─── Files of different versions in one document ─────────────────────

namespace {

const std::vector<InMemoryFile> kOlderInside = {
    { "pin.cadml",
      "version 0.3\nunits in\n<part name=\"pin\"><extrude height=\"1\">"
      "<rect width=\"1\" height=\"1\"/></extrude></part>" },
    { "leaf.cadml",
      "version 0.3\nparam e = 1\nparam pitch = {e * 2}\n"
      "<part name=\"leaf\"><extrude height=\"{pitch}\">"
      "<rect width=\"1\" height=\"1\"/></extrude></part>" },
    { "sub.cadml",
      "version 0.3\nunits mm\nimport \"pin.cadml\"\nimport \"leaf.cadml\"\n"
      "<part name=\"sub\"><pin/><leaf e=\"6\"/></part>" },
    { "top.cadml",
      "version 0.4\nimport \"sub.cadml\"\n<part name=\"top\"><sub/></part>" },
};

}  // namespace

TEST(MixedVersions, AnOlderFileIsToldWhatA04EntryChangesInIt) {
    const auto r = compile_in_memory(kOlderInside, "top.cadml");
    ASSERT_TRUE(r.ok()) << first_message(r);
    ASSERT_EQ(r.warnings.size(), 2u);
    // Units follow the entry file, so the inch part is now scaled.
    EXPECT_TRUE(contains(r.flat_text, "scale(25.4, 25.4, 25.4)"));
    EXPECT_TRUE(contains(r.warnings[1].message,
                         "25.4 times what version 0.3 drew"));
    EXPECT_EQ(r.warnings[1].source.file, 1u);
    // And a derived param follows what the older file passes.
    EXPECT_TRUE(contains(r.warnings[0].message,
                         "`pitch` is derived from a param this instance sets"));
}

TEST(MixedVersions, AnOlderPartDrawnDirectlyByA04FileIsToldToo) {
    auto files = kOlderInside;
    files[3].contents = "version 0.4\nunits mm\nimport \"pin.cadml\"\n"
                       "<part name=\"top\"><pin/><pin/></part>";
    const auto r = compile_in_memory(files, "top.cadml");
    ASSERT_TRUE(r.ok()) << first_message(r);
    ASSERT_EQ(r.warnings.size(), 1u);
    EXPECT_TRUE(contains(r.warnings[0].message,
                         "25.4 times what version 0.3 drew"));

    // Between files of 0.4 nothing changed.
    files[0].contents.replace(files[0].contents.find("0.3"), 3, "0.4");
    EXPECT_TRUE(compile_in_memory(files, "top.cadml").warnings.empty());
}

TEST(MixedVersions, CompiledTextKeepsTheVersionOfEachFile) {
    const auto r = compile_in_memory(kOlderInside, "top.cadml");
    ASSERT_TRUE(r.ok()) << first_message(r);
    ASSERT_EQ(r.document.source_files.size(), 4u);
    EXPECT_EQ(r.document.source_files[0].version, "0.4.0");
    EXPECT_EQ(r.document.source_files[1].version, "0.3.0");
    // Written only where it is not the document's.
    EXPECT_EQ(count(r.flat_text, " version=\"0.3.0\"/>"), 3u);
    EXPECT_FALSE(contains(r.flat_text, " version=\"0.4.0\"/>"));

    const auto again = compile_string(r.flat_text);
    ASSERT_TRUE(again.ok()) << first_message(again);
    EXPECT_EQ(again.document.source_files[1].version, "0.3.0");
    EXPECT_EQ(again.flat_text, r.flat_text);
}

// ─── Checks made with the values an instance is really given ─────────

namespace {

const InMemoryFile kRanged = { "p.cadml",
    "version 0.4\nparam w = 10 (min=2, max=50)\n"
    "<part name=\"p\"><extrude height=\"1\">"
    "<rect width=\"{w}\" height=\"{w}\"/></extrude></part>" };

CompileResult through_a_def(const char* def_default, const char* passed) {
    return compile_in_memory({ kRanged, { "t.cadml",
        std::string("version 0.4\nimport \"p.cadml\"\n"
        "<def name=\"d\"><param name=\"k\" value=\"") + def_default + "\"/>"
        "<p w=\"{k}\"/></def>"
        "<part name=\"t\"><d k=\"" + passed + "\"/></part>" } }, "t.cadml");
}

}  // namespace

TEST(ValuesPassed, RangeIsCheckedOnWhatADefPassesOn) {
    const auto r = through_a_def("3", "60");
    ASSERT_EQ(r.errors.size(), 1u);
    EXPECT_EQ(r.errors[0].message,
              "instance `p`: override `w=60` is above declared max 50");
    // A default that nothing draws is not a value.
    EXPECT_TRUE(through_a_def("1", "6").ok());
    // Through a file in between.
    const auto far = compile_in_memory({ kRanged,
        { "mid.cadml", "version 0.4\nimport \"p.cadml\"\nparam k = 3\n"
                       "<part name=\"mid\"><p w=\"{k}\"/></part>" },
        { "t.cadml", "version 0.4\nimport \"mid.cadml\"\n"
                     "<part name=\"t\"><mid k=\"60\"/></part>" } }, "t.cadml");
    ASSERT_EQ(far.errors.size(), 1u);
    EXPECT_TRUE(contains(far.errors[0].message, "`w=60` is above"));
}

TEST(ValuesPassed, RangeIsCheckedOnWhatAParamComesTo) {
    const auto file = [](const std::string& version) {
        return "version " + version + "\nunits mm\nparam a = 3\n"
               "param b = {a*2} (min=1, max=10)\n"
               "<def name=\"d\"><param name=\"c\" value=\"{b * 2}\" max=\"15\"/>"
               "<extrude height=\"{c}\"><rect width=\"1\" height=\"1\"/></extrude></def>"
               "<part name=\"t\"><d/></part>\n";
    };
    const auto with = [&](const std::string& version, const std::string& a) {
        CompileOptions options;
        options.params = { { "a", a } };
        return compile_string(file(version), {}, options);
    };
    EXPECT_TRUE(with("0.4", "3").ok());
    // The file's param, once, and a <param> derived from it.
    const auto both = with("0.4", "6");
    ASSERT_EQ(both.errors.size(), 2u);
    EXPECT_EQ(both.errors[0].message, "param `b` comes to 12, which is above max=10");
    EXPECT_EQ(both.errors[0].source.line, 4u);
    EXPECT_EQ(both.errors[1].message, "param `c` comes to 24, which is above max=15");
    ASSERT_EQ(with("0.4", "4").errors.size(), 1u);
    ASSERT_EQ(with("0.4", "0.25").errors.size(), 1u);
    const auto older = with("0.3", "6");
    EXPECT_TRUE(older.ok());
    EXPECT_EQ(older.warnings.size(), 2u);

    // By an instance of another file.
    const auto imported = [&](const std::string& use) {
        return compile_in_memory({ { "m.cadml", file("0.4") },
            { "t.cadml", "version 0.4\nunits mm\nimport \"m.cadml\" as m\n"
                         "<part name=\"u\">" + use + "</part>" } }, "t.cadml");
    };
    EXPECT_TRUE(imported("<m a=\"2\"/><m/>").ok());
    EXPECT_TRUE(contains(first_message(imported("<m a=\"2\"/><m a=\"6\"/>")),
                         "param `b` comes to 12"));

    // A default that is worked out, or stands in a <param>.
    for (const char* body : {
            "param n = 3+3 (min=1, max=5)\n<part name=\"p\">",
            "param n = math.max(6, 2) (min=1, max=5)\n<part name=\"p\">",
            "param n = twice(3) (min=1, max=5)\n"
            "<script>function twice(x) return 2 * x end</script><part name=\"p\">",
            "<part name=\"p\"><param name=\"n\" value=\"6\" max=\"5\"/>" }) {
        const auto r = compile_string("version 0.4\n" + std::string(body) +
            "<extrude height=\"{n}\"><circle r=\"1\"/></extrude></part>");
        ASSERT_EQ(r.errors.size(), 1u) << body;
        EXPECT_TRUE(contains(first_message(r), "param `n` comes to 6"));
    }
}

TEST(MixedVersions, DerivedParamNoticeSeesWhatADefPassesOn) {
    // The def's default equals the part's, so only the real call differs.
    const auto r = compile_in_memory({ kOlderInside[1], { "top.cadml",
        "version 0.3\nimport \"leaf.cadml\"\nparam d = 3\n"
        "<def name=\"pair\"><param name=\"e\" value=\"1\"/><leaf e=\"{e}\"/></def>"
        "<part name=\"top\"><pair e=\"{d * 2}\"/></part>" } }, "top.cadml");
    ASSERT_TRUE(r.ok()) << first_message(r);
    ASSERT_EQ(r.warnings.size(), 1u);
    EXPECT_TRUE(contains(r.warnings[0].message,
        "now follows it: 12, where version 0.3 kept 2"));
}

TEST(ValuesPassed, DefaultsNoInstanceUsesAreNotWorkedOut) {
    // `wrap` as written asks for a loop of no steps; nothing draws that.
    const std::string rail =
        "version 0.4\nunits mm\nparam n = 2\n<part name=\"rail\">"
        "<for var=\"i\" from=\"0\" to=\"{n - 1}\" steps=\"{n}\">"
        "<group transform=\"translate({i * 20}, 0, 0)\">"
        "<extrude height=\"1\"><circle r=\"1\"/></extrude></group></for></part>";
    const auto with = [&](const std::string& use) {
        return compile_in_memory(
            { { "rail.cadml", rail },
              { "main.cadml",
                "version 0.4\nunits mm\nimport \"rail.cadml\"\n"
                "<def name=\"wrap\"><param name=\"k\" value=\"0\"/>"
                "<rail n=\"{k}\"/></def>\n<part name=\"top\">" + use +
                "</part>" } },
            "main.cadml");
    };
    const auto used = with("<wrap k=\"3\"/>");
    ASSERT_TRUE(used.ok()) << first_message(used);
    EXPECT_EQ(count(used.flat_text, "<circle"), 3u);

    // Used as written, or not used at all, the mistake is reported.
    for (const char* use : { "<wrap/>", "<wrap k=\"3\"/><wrap/>", "" }) {
        const auto r = with(use);
        ASSERT_FALSE(r.errors.empty()) << use;
        EXPECT_TRUE(contains(r.errors.back().message, "<for steps> is `0`")) << use;
    }
}

TEST(ValuesPassed, ADefTakenUpLateHasItsLoopsUnrolledFirst) {
    // `mod` is first met through a copy and then as written; the instance
    // in its loop must not be looked at while it still reads `{k}`.
    const std::vector<InMemoryFile> files = {
        { "leaf.cadml",
          "version 0.4\nunits mm\nparam count = 2\n<part name=\"leaf\">"
          "<for var=\"i\" from=\"0\" to=\"{count - 1}\" steps=\"{count}\">"
          "<group transform=\"translate({i * 3}, 0, 0)\">"
          "<extrude height=\"1\"><circle r=\"1\"/></extrude></group></for></part>" },
        { "mod.cadml",
          "version 0.4\nunits mm\nimport \"leaf.cadml\"\nparam n = 1\n"
          "<def name=\"wrap\"><param name=\"p\" value=\"1\"/>"
          "<leaf count=\"{p}\"/></def>\n<part name=\"mod\">"
          "<for var=\"k\" values=\"1 2\">"
          "<group transform=\"translate(0, {n * 5}, {k * 4})\">"
          "<wrap p=\"{k}\"/></group></for>"
          "<for var=\"j\" from=\"1\" to=\"{n}\" steps=\"{n}\">"
          "<group transform=\"translate(0, 0, {j * 40})\">"
          "<extrude height=\"1\"><rect width=\"1\" height=\"1\"/></extrude>"
          "</group></for></part>" },
        { "main.cadml",
          "version 0.4\nunits mm\nimport \"mod.cadml\"\n<part name=\"top\">"
          "<mod n=\"2\"/><group transform=\"translate(0, 50, 0)\"><mod/></group>"
          "</part>" },
    };
    const auto r = compile_in_memory(files, "main.cadml");
    ASSERT_TRUE(r.ok()) << first_message(r);
}

TEST(Messages, AMissingSpaceBeforeAMinusIsToldOnce) {
    const auto r = compile_string("version 0.3\nparam t = 4\n<part name=\"p\">"
        "<extrude height=\"{t-t}\"><circle r=\"1\"/></extrude></part>");
    ASSERT_EQ(r.warnings.size(), 1u);
    EXPECT_TRUE(contains(r.warnings[0].message, "put spaces around the minus"));
}

TEST(Messages, AnOpenShellNamesItsEnds) {
    const auto r = compile_string("version 0.4\n<part name=\"p\">"
        "<shell thickness=\"1\" open=\"top\"><extrude height=\"9\">"
        "<rect width=\"9\" height=\"9\"/></extrude></shell></part>");
    ASSERT_EQ(r.errors.size(), 1u);
    EXPECT_TRUE(contains(r.errors[0].message, "write `start`, `end`"));
}
