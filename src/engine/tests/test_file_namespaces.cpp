// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org
//
// Every .cadml file is a namespace: its defs, import aliases and scripts
// mean the same thing whichever file imports it.

#include <cadml/compile/bundler.hpp>
#include <cadml/engine/flat_evaluator.hpp>
#include <cadml/serializer.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace {

using cadml::compile::CompileResult;
using Files = std::map<std::string, std::string>;

std::string box(const std::string& h) {
    return "<extrude height=\"" + h + "\"><rect width=\"10\" height=\"10\"/></extrude>";
}
std::string at(int x, const std::string& body) {
    return "<group transform=\"translate(" + std::to_string(x) + ", 0, 0)\">" +
           body + "</group>";
}
std::string part(const std::string& name, const std::string& body) {
    return "<part name=\"" + name + "\">" + body + "</part>\n";
}
std::string def(const std::string& name, const std::string& body) {
    return "<def name=\"" + name + "\">" + body + "</def>\n";
}
std::string import(const std::string& file, const std::string& as) {
    return "import \"" + file + "\" as " + as + "\n";
}

// Compiles host.cadml. Every file declares `version`, unless it says
// otherwise itself.
CompileResult compile(const Files& files, const std::string& version = "0.4") {
    std::vector<cadml::compile::InMemoryFile> in;
    for (const auto& [name, body] : files) {
        const bool as_is = body.rfind("version ", 0) == 0 ||
            (name.size() > 4 && name.substr(name.size() - 4) == ".lua");
        in.push_back({ name, as_is ? body : "version " + version + "\n" + body });
    }
    return cadml::compile::compile_in_memory(in, "host.cadml");
}

std::vector<double> volumes_of(const cadml::Document& doc) {
    const auto er = cadml::engine::evaluate_flat(doc);
    std::vector<double> out;
    for (const auto& p : er.parts) {
        double six = 0;
        const auto& vs = p.mesh.vertices;
        const auto& ix = p.mesh.indices;
        for (std::size_t i = 0; i + 2 < ix.size(); i += 3) {
            const auto &a = vs[ix[i]], &b = vs[ix[i + 1]], &c = vs[ix[i + 2]];
            six += a.x * (b.y * c.z - b.z * c.y) - a.y * (b.x * c.z - b.z * c.x) +
                   a.z * (b.x * c.y - b.y * c.x);
        }
        out.push_back(six / 6);
    }
    return out;
}

// The volume of each part, checked again after a trip through .fcadml.
void expect_volumes(const Files& files, const std::vector<double>& want,
                    const std::string& version = "0.4") {
    const auto r = compile(files, version);
    ASSERT_TRUE(r.ok()) << r.errors[0].message;
    const auto got = volumes_of(r.document);
    ASSERT_EQ(got.size(), want.size());
    for (std::size_t i = 0; i < want.size(); ++i) EXPECT_NEAR(got[i], want[i], 1e-6);

    const auto again = cadml::compile::compile_string(cadml::serialize(r.document));
    ASSERT_TRUE(again.ok()) << again.errors[0].message;
    const auto reread = volumes_of(again.document);
    ASSERT_EQ(reread.size(), want.size());
    for (std::size_t i = 0; i < want.size(); ++i) EXPECT_NEAR(reread[i], want[i], 1e-6);
}

void expect_error(const Files& files, const std::string& text) {
    const auto r = compile(files);
    ASSERT_FALSE(r.ok()) << "expected: " << text;
    EXPECT_EQ(r.errors.size(), 1u);
    EXPECT_NE(r.errors[0].message.find(text), std::string::npos)
        << r.errors[0].message;
}

int warnings_with(const CompileResult& r, const std::string& text) {
    return static_cast<int>(std::count_if(
        r.warnings.begin(), r.warnings.end(), [&](const auto& w) {
            return w.message.find(text) != std::string::npos;
        }));
}

const std::string kTwo = part("left", box("3")) + part("right", box("6"));

}  // namespace

TEST(FileNamespaces, FileSharedByTwoSubAssembliesReachesBoth) {
    expect_volumes({ { "nut.cadml", part("nut", box("2")) },
                     { "a.cadml", import("nut.cadml", "nut") + part("a", "<nut/>") },
                     { "b.cadml", import("nut.cadml", "nut") + part("b", "<nut/>") },
                     { "host.cadml", import("a.cadml", "a") + import("b.cadml", "b") +
                           part("s", "<a/>" + at(50, "<b/>")) } },
                   { 400 });
}

TEST(FileNamespaces, OneFileUnderTwoAliases) {
    expect_volumes({ { "nut.cadml", def("body", box("2")) + part("nut", "<body/>") },
                     { "host.cadml", import("nut.cadml", "a") + import("nut.cadml", "b") +
                           part("s", "<a/>" + at(50, "<b/>")) } },
                   { 400 });
}

TEST(FileNamespaces, OneAliasForDifferentFilesInDifferentFiles) {
    expect_volumes({ { "m3.cadml", part("m3", box("3")) },
                     { "m6.cadml", part("m6", box("6")) },
                     { "a.cadml", import("m3.cadml", "bolt") + part("a", "<bolt/>") },
                     { "b.cadml", import("m6.cadml", "bolt") + part("b", "<bolt/>") },
                     { "host.cadml", import("a.cadml", "a") + import("b.cadml", "b") +
                           part("sa", "<a/>") + part("sb", "<b/>") } },
                   { 300, 600 });
}

TEST(FileNamespaces, HelperDefTwoImportsDeep) {
    expect_volumes({ { "c.cadml", def("body", box("7")) + part("c", "<body/>") },
                     { "b.cadml", import("c.cadml", "c") + def("body", box("1")) +
                           part("b", "<c/>" + at(20, "<body/>")) },
                     { "host.cadml", import("b.cadml", "b") + def("body", box("9")) +
                           part("s", "<b/>") } },
                   { 800 });
}

TEST(FileNamespaces, GeneratedNameStepsAsideForAnAuthoredOne) {
    // `b.c` is both an exported part of b and the file b imports as c.
    const Files files{ { "c.cadml", part("c", box("7")) },
                       { "b.cadml", import("c.cadml", "c") + part("x", "<c/>") +
                             "<part name=\"c\">" + box("2") + "</part>" },
                       { "host.cadml", import("b.cadml", "b") +
                             part("s", "<b.x/>") + part("t", "<b.c/>") } };
    expect_volumes(files, { 700, 200 });
    EXPECT_TRUE(compile(files).document.defs.count("b.c-2"));
}

TEST(FileNamespaces, PartsOfAMultiPartFile) {
    expect_volumes({ { "two.cadml", kTwo },
                     { "host.cadml", import("two.cadml", "two") +
                           part("l", "<two.left/>") + part("r", "<two.right/>") } },
                   { 300, 600 });
}

TEST(FileNamespaces, MultiPartFileKeepsParamsOnEveryPart) {
    expect_volumes({ { "two.cadml", "param h = 4\n" + part("left", box("{h}")) +
                           part("right", box("{h * 2}")) },
                     { "host.cadml", import("two.cadml", "two") +
                           part("l", "<two.left/>") + part("r", "<two.right h=\"5\"/>") } },
                   { 400, 1000 });
}

TEST(FileNamespaces, ScriptModulesWithOneAlias) {
    expect_volumes({ { "a.lua", "return { h = function(n) return n * 2 end }" },
                     { "b.lua", "return { h = function(n) return n * 3 end }" },
                     { "a.cadml", import("a.lua", "lib") + part("a", box("{lib.h(2)}")) },
                     { "b.cadml", import("b.lua", "lib") + part("b", box("{lib.h(2)}")) },
                     { "host.cadml", import("a.cadml", "a") + import("b.cadml", "b") +
                           part("sa", "<a/>") + part("sb", "<b/>") } },
                   { 400, 600 });
}

TEST(FileNamespaces, OneScriptModuleSharedByTwoFiles) {
    expect_volumes({ { "a.lua", "return { h = function(n) return n * 2 end }" },
                     { "a.cadml", import("a.lua", "lib") + part("a", box("{lib.h(2)}")) },
                     { "host.cadml", import("a.cadml", "a") + import("a.lua", "own") +
                           part("sa", "<a/>") + part("sb", box("{own.h(3)}")) } },
                   { 400, 600 });
}

TEST(FileNamespaces, InlineScriptsWithOneFunctionName) {
    const std::string two = "<script lang=\"lua\">function h() return 2 end</script>\n";
    const std::string five = "<script lang=\"lua\">function h() return 5 end</script>\n";
    expect_volumes({ { "a.cadml", two + part("a", box("{h()}")) },
                     { "host.cadml", import("a.cadml", "a") + five +
                           part("sa", "<a/>") + part("sb", box("{h()}")) } },
                   { 200, 500 });
}

TEST(FileNamespaces, AssemblyIdsFollowTheNameAsWritten) {
    // `b` is the same def as `a`, so it is stored under a's name; mates
    // still refer to it as `b`.
    const std::string nut = part("nut", box("2") +
        "<port name=\"top\" position=\"0 0 2\" normal=\"0 0 1\" up=\"1 0 0\"/>"
        "<port name=\"under\" position=\"0 0 0\" normal=\"0 0 -1\" up=\"1 0 0\"/>");
    expect_volumes({ { "nut.cadml", nut },
                     { "host.cadml", import("nut.cadml", "a") + import("nut.cadml", "b") +
                           "<assembly name=\"s\"><a/><b/>"
                           "<connect a=\"a.top\" b=\"b.under\"/></assembly>" } },
                   { 400 });
}

TEST(FileNamespaces, TwoImportsWithOneAliasIsAnError) {
    expect_error({ { "a.cadml", part("a", box("1")) }, { "b.cadml", part("b", box("2")) },
                   { "host.cadml", import("a.cadml", "x") + import("b.cadml", "x") +
                         part("s", "<x/>") } },
                 "import name `x` is already used by the import on line 2");
}

TEST(FileNamespaces, DefNamedLikeAnImportIsAnError) {
    expect_error({ { "a.cadml", part("a", box("1")) },
                   { "host.cadml", import("a.cadml", "a") + def("a", box("2")) +
                         part("s", "<a/>") } },
                 "has the same name as the import on line 2");
}

TEST(FileNamespaces, ImportedFileCannotUseTheHostsDef) {
    expect_error({ { "a.cadml", part("a", "<head/>") },
                   { "host.cadml", import("a.cadml", "a") + def("head", box("2")) +
                         part("s", "<a/><head/>") } },
                 "`<head/>` is not defined in this file");
}

TEST(FileNamespaces, UnknownPartOfAnImportIsAnError) {
    expect_error({ { "two.cadml", kTwo },
                   { "host.cadml", import("two.cadml", "two") + part("s", "<two.mid/>") } },
                 "has no part named `mid`");
}

TEST(FileNamespaces, BareAliasOfAMultiPartFileListsTheChoices) {
    expect_error({ { "two.cadml", kTwo },
                   { "host.cadml", import("two.cadml", "two") + part("s", "<two/>") } },
                 "Pick one: `<two.left/>` `<two.right/>`");
}

TEST(FileNamespaces, UndefinedParamIsAnErrorNamingTheFile) {
    expect_error({ { "host.cadml", part("s", box("{tall}")) } },
                 "`tall` is not defined in this file");
    expect_error({ { "a.cadml", part("a", box("{tall}")) },
                   { "host.cadml", import("a.cadml", "a") + "param tall = 3\n" +
                         part("s", "<a/>") } },
                 "`tall` is not defined in a.cadml");
}

TEST(FileNamespaces, MissingImportIsReportedOnce) {
    const auto r = compile({ { "host.cadml",
        import("gone.cadml", "gone") + part("s", "<gone/>") } });
    EXPECT_EQ(r.errors.size(), 1u);
}

TEST(FileNamespaces, ReachingAPrivateDefIsAnError) {
    expect_error({ { "a.cadml", def("head", box("3")) + part("a", "<head/>") },
                   { "host.cadml", import("a.cadml", "a") + part("s", "<a.head/>") } },
                 "private to the imported file");
}

TEST(FileNamespaces, ImportedFileCannotCallTheHostsScript) {
    const std::string twice =
        "<script lang=\"lua\">function twice(x) return x * 2 end</script>\n";
    expect_error({ { "a.cadml", part("a", box("{twice(2)}")) },
                   { "host.cadml", import("a.cadml", "a") + twice + part("s", "<a/>") } },
                 "`twice` is not a function this file defines or imports");
    expect_volumes({ { "a.cadml", twice + part("a", box("{twice(2)}")) },
                     { "host.cadml", import("a.cadml", "a") + part("s", "<a/>") } },
                   { 400 });
}

TEST(FileNamespaces, FailingScriptFunctionReportsItsOwnError) {
    expect_error({ { "host.cadml",
                     "<script lang=\"lua\">function f() error(\"no such size\") end</script>\n" +
                         part("s", box("{f()}")) } },
                 "no such size");
}

TEST(FileNamespaces, ForwardReferenceSaysTheParamIsDeclaredLater) {
    const Files files{ { "host.cadml",
        "param a = {b * 2}\nparam b = 3\n" + part("s", box("{a}")) } };
    expect_error(files, "param `b` is used here but declared later, on line 3");
    EXPECT_EQ(warnings_with(compile(files, "0.3"), "declared later"), 1);
    // The same without the braces.
    expect_error({ { "host.cadml",
        "param a = b + 1\nparam b = 3\n" + part("s", box("{a}")) } },
        "param `b` is used here but declared later, on line 3");
}

// ─── Files written before 0.4 keep what 0.3 did, with a warning ──────

const std::string kFrom04 = "this is an error from version 0.4";

// Compiles as 0.3, expects the volumes and exactly one warning, which says
// `text` and that 0.4 refuses it.
void expect_kept(const Files& files, const std::vector<double>& want,
                 const std::string& text) {
    expect_volumes(files, want, "0.3");
    const auto r = compile(files, "0.3");
    ASSERT_EQ(r.warnings.size(), 1u);
    const auto& m = r.warnings[0].message;
    EXPECT_NE(m.find(text), std::string::npos) << m;
    ASSERT_GE(m.size(), kFrom04.size());
    EXPECT_EQ(m.substr(m.size() - kFrom04.size()), kFrom04) << m;
}

TEST(Before04, LastOfTwoImportsWithOneAliasWins) {
    expect_kept({ { "a.cadml", part("a", box("1")) }, { "b.cadml", part("b", box("2")) },
                  { "host.cadml", import("a.cadml", "x") + import("b.cadml", "x") +
                        part("s", "<x/>") } },
                { 200 }, "import name `x` is already used");
}

TEST(Before04, ImportWinsOverADefOfTheSameName) {
    expect_kept({ { "a.cadml", part("a", box("1")) },
                  { "host.cadml", import("a.cadml", "a") + def("a", box("2")) +
                        part("s", "<a/>") } },
                { 100 }, "has the same name as the import");
}

TEST(Before04, BareAliasOfAMultiPartFileIsItsLastPart) {
    expect_kept({ { "two.cadml", kTwo },
                  { "host.cadml", import("two.cadml", "two") + part("s", "<two/>") } },
                { 600 }, "(the last is used)");
}

TEST(Before04, ImportedFileMayUseTheEntryFilesDef) {
    expect_kept({ { "a.cadml", part("a", "<head/>") },
                  { "host.cadml", import("a.cadml", "a") + def("head", box("2")) +
                        part("s", "<a/>") } },
                { 200 }, "`<head/>` is defined by the entry file");
}

TEST(Before04, ImportedFileBorrowsTheEntryFilesParam) {
    const std::string host = import("a.cadml", "a") + "param base = 3\n"
        "param tall = {base * 2}\n" + part("s", "<a/>");
    expect_kept({ { "a.cadml", part("a", box("{tall}")) }, { "host.cadml", host } },
                { 600 }, "`tall` is a param of the entry file");
    // Also where the compiler needs the number, and two imports deep.
    expect_kept({ { "a.cadml", part("a", "<for var=\"i\" from=\"0\" to=\"1\""
                        " steps=\"{base}\">" + box("{i + 1}") + "</for>") },
                  { "mid.cadml", import("a.cadml", "a") + part("m", "<a/>") },
                  { "host.cadml", import("mid.cadml", "m") + "param base = 3\n" +
                        part("s", "<m/>") } },
                { 200 }, "`base` is a param of the entry file");
    // Text outside braces names no param: `h 4` is a path command.
    expect_volumes({ { "a.cadml", part("a", "<extrude height=\"1\">"
                           "<path d=\"M 0 0 h 4 v 5 h -4 Z\"/></extrude>") },
                     { "host.cadml", import("a.cadml", "a") + "param h = 3\n" +
                           part("s", "<a/>") } }, { 20 }, "0.3");
    EXPECT_TRUE(compile({ { "a.cadml", part("a", "<extrude height=\"1\">"
                                "<path d=\"M 0 0 h 4 v 5 h -4 Z\"/></extrude>") },
                          { "host.cadml", import("a.cadml", "a") + "param h = 3\n" +
                                part("s", "<a/>") } }, "0.3").warnings.empty());
    // Its own param of that name, or a loop variable, is not borrowed.
    expect_volumes({ { "a.cadml", "param tall = 1\n" + part("a",
                           "<for var=\"base\" values=\"1\">" + box("{tall}") + "</for>") },
                     { "host.cadml", host } }, { 100 }, "0.3");
}

TEST(Before04, NameDefinedNowhereDrawsNothing) {
    expect_kept({ { "host.cadml", part("s", box("2") + "<nothing/>") } },
                { 200 }, "`<nothing/>` is not defined in this file");
    const auto r = compile({ { "host.cadml", part("s", box("{tall}")) } }, "0.3");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(warnings_with(r, "`tall` is not defined in this file"), 1);
    EXPECT_EQ(warnings_with(r, kFrom04), 1);
}

TEST(Before04, UnknownOrFailingScriptFunctionWarns) {
    for (const std::string call : { "nofn(1)", "f()" }) {
        const auto r = compile({ { "host.cadml",
            "<script lang=\"lua\">function f() error(\"no such size\") end</script>\n" +
                part("s", box("{" + call + "}")) } }, "0.3");
        EXPECT_TRUE(r.ok()) << call;
        EXPECT_EQ(warnings_with(r, kFrom04), 1) << call;
    }
}

TEST(Before04, ImportedFileMayCallAnotherFilesScript) {
    const std::string twice =
        "<script lang=\"lua\">function twice(x) return x * 2 end</script>\n";
    expect_kept({ { "a.cadml", part("a", box("{twice(2)}")) },
                  { "host.cadml", import("a.cadml", "a") + twice + part("s", "<a/>") } },
                { 400 }, "another file's script was called instead");
    // Its own function of that name still comes first.
    const std::string thrice =
        "<script lang=\"lua\">function twice(x) return x * 3 end</script>\n";
    expect_kept({ { "a.cadml", thrice + part("a", box("{twice(2) + other()}")) },
                  { "host.cadml", import("a.cadml", "a") + twice +
                        "<script lang=\"lua\">function other() return 1 end</script>\n" +
                        part("s", "<a/>") } },
                { 700 }, "another file's script was called instead");
}

TEST(Before04, ReachingAPrivateDefWorks) {
    expect_kept({ { "a.cadml", def("head", box("3")) + part("a", "<head/>") },
                  { "host.cadml", import("a.cadml", "a") + part("s", "<a.head/>") } },
                { 300 }, "private to the imported file");
}

TEST(Before04, TheFileThatWritesTheNameDecides) {
    // An old file imported by a 0.4 one keeps its rules...
    const std::string old = "version 0.3\n" + part("a", "<head/>");
    const auto r = compile({ { "a.cadml", old },
                             { "host.cadml", import("a.cadml", "a") +
                                   def("head", box("2")) + part("s", "<a/>") } });
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(warnings_with(r, kFrom04), 1);
    // ...and does not lend them to the file that imports it.
    expect_error({ { "a.cadml", old + part("b", box("1")) },
                   { "host.cadml", import("a.cadml", "a") + def("head", box("2")) +
                         part("s", "<a/>") } },
                 "`<a/>` is ambiguous");
}

// ─── The one thing 0.3 files do not keep: whose params a file reads ──

TEST(Before04, WarnsWhereAnImportedFileNowReadsItsOwnParam) {
    auto warned = [](const std::string& host_value, const std::string& use,
                     const std::string& expr = "{(h + 1) / 2}",
                     const std::string& version = "0.3") {
        return warnings_with(
            compile({ { "a.cadml", "param h = 5\n" + part("a", box(expr)) },
                      { "host.cadml", import("a.cadml", "a") + "param h = " + host_value +
                            "\n" + part("s", use) } }, version),
            "Version 0.3 used the entry file's value");
    };
    EXPECT_EQ(warned("40", "<a/>" + at(50, "<a/>")), 1);
    EXPECT_EQ(warned("40", "<a h=\"{h}\"/>"), 0);
    EXPECT_EQ(warned("5", "<a/>"), 0);
    // 0.3 worked this out with 40 whatever the instance said.
    EXPECT_EQ(warned("40", "<a h=\"7\"/>"), 1);
    // A plain `{h}` always read the file's own value: nothing changed.
    EXPECT_EQ(warned("40", "<a/>", "{h}"), 0);
    // 0.3 never compiled a document whose entry file says 0.4.
    EXPECT_EQ(warned("40", "<a/>", "{(h + 1) / 2}", "0.4"), 0);
}

TEST(Before04, WarnsTwoImportsDeepAndForParamsScriptsRead) {
    const std::string text = "Version 0.3 used the entry file's value";
    const std::string mid = import("a.cadml", "a") + part("m", "<a/>");
    const std::string host = import("mid.cadml", "m") + "param h = 40\n" + part("s", "<m/>");
    EXPECT_EQ(warnings_with(compile({
        { "a.cadml", "param h = 5\n" + def("d", box("{h}")) + part("a", "<d/>") },
        { "mid.cadml", mid }, { "host.cadml", host } }, "0.3"), text), 1);
    for (const std::string read : { "cadml.param(\"h\")", "h" }) {
        EXPECT_EQ(warnings_with(compile({
            { "a.cadml", "param h = 5\n<script lang=\"lua\">function f() return " +
                  read + " end</script>\n" + part("a", box("{f()}")) },
            { "mid.cadml", mid }, { "host.cadml", host } }, "0.3"), text), 1) << read;
    }
    // A script that does not read it changes nothing.
    EXPECT_EQ(warnings_with(compile({
        { "a.cadml", "param h = 5\n<script lang=\"lua\">function f() return 2 end"
              "</script>\n" + part("a", box("{f()}") + at(50, box("{h}"))) },
        { "mid.cadml", mid }, { "host.cadml", host } }, "0.3"), text), 0);
}

TEST(Before04, WarnsWhereADerivedParamNowFollowsAPassedValue) {
    auto warned = [](const std::string& use, const std::string& version = "0.3") {
        return warnings_with(compile({ { "host.cadml",
            def("rod", "<param name=\"len\" value=\"10\"/>"
                       "<param name=\"half\" value=\"{len / 2}\"/>"
                       "<param name=\"spare\" value=\"{len * 3}\"/>" + box("{half}")) +
                part("s", use) } }, version),
            "where version 0.3 kept 5");
    };
    EXPECT_EQ(warned("<rod len=\"40\"/>" + at(50, "<rod len=\"30\"/>")), 1);
    EXPECT_EQ(warned("<rod len=\"10\"/>"), 0);
    EXPECT_EQ(warned("<rod len=\"40\" half=\"5\"/>"), 0);
    EXPECT_EQ(warned("<rod len=\"40\"/>", "0.4"), 0);
}

TEST(FileNamespaces, ScriptFunctionReadsADefsOwnParam) {
    // As an argument, and by name inside the function.
    for (const std::string call : { "f(t)", "g()" }) {
        expect_volumes({ { "host.cadml",
            "param t = 9\n<script lang=\"lua\">function f(x) return x end\n"
            "function g() return t end</script>\n" +
                def("d", "<param name=\"t\" value=\"2\"/>" + box("{" + call + "}")) +
                part("s", "<d/>") } }, { 200 });
    }
}

TEST(FileNamespaces, ScriptResultPassedOnAnInstance) {
    expect_volumes({ { "host.cadml",
        "<script lang=\"lua\">function wob(a, b) return a + b end</script>\n" +
            def("peg", "<param name=\"h\" value=\"1\"/>" + box("{h}")) +
            part("s", "<peg h=\"{wob(1, 2)}\"/>") } }, { 300 });
}
