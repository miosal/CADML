// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/compile/bundler.hpp>
#include <cadml/lua.hpp>

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
using namespace cadml::compile;

namespace {

struct TempProject {
    fs::path root;
    TempProject() {
        const auto base = fs::temp_directory_path() / "cadml_lua_test_";
        for (int i = 0; i < 100; ++i) {
            const auto candidate = base.string() + std::to_string(i);
            std::error_code ec;
            if (fs::create_directory(candidate, ec)) { root = candidate; return; }
        }
        throw std::runtime_error("could not create temp dir");
    }
    ~TempProject() {
        std::error_code ec; fs::remove_all(root, ec);
    }
    void write(const fs::path& rel, std::string_view contents) {
        const auto full = root / rel;
        fs::create_directories(full.parent_path());
        std::ofstream f(full, std::ios::binary);
        f << contents;
    }
};

// The number a script function returns, if it returns one.
std::optional<double> call_number(cadml::LuaRuntime& rt, std::string_view name,
                                   const std::vector<double>& args) {
    std::vector<cadml::LuaError> errs;
    const auto v = rt.call(name, args, {}, errs);
    if (!v || !std::holds_alternative<double>(*v)) return std::nullopt;
    return std::get<double>(*v);
}

}  // namespace

// ─── Free-form Lua module ──────────────────────────────────────────

TEST(LuaImports, FreeFormModule) {
    TempProject p;
    p.write("airfoils.lua",
        "function naca(c, t, n) return c * t * n end\n"
        "function clarky(c, n) return c + n end\n");
    p.write("wing.cadml",
        "version 0.1\n"
        "import \"airfoils.lua\"\n"
        "<part><circle r=\"5\"/></part>");
    auto r = compile_file(p.root / "wing.cadml");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    // A <script> element appears in the flat output containing the
    // alias-binding wrapper.
    EXPECT_NE(r.flat_text.find("<script"), std::string::npos);
    EXPECT_NE(r.flat_text.find("function naca"),  std::string::npos);
    EXPECT_NE(r.flat_text.find("airfoils"),       std::string::npos);
    EXPECT_NE(r.flat_text.find("cadml.module(\"airfoils\", [["),
              std::string::npos);
}

// ─── Module-pattern Lua module ─────────────────────────────────────

TEST(LuaImports, ModulePatternBindsReturnedTable) {
    TempProject p;
    p.write("math2.lua",
        "local M = {}\n"
        "function M.add(a, b) return a + b end\n"
        "function M.mul(a, b) return a * b end\n"
        "return M\n");
    p.write("calc.cadml",
        "version 0.1\n"
        "import \"math2.lua\"\n"
        "<part><circle r=\"5\"/></part>");
    auto r = compile_file(p.root / "calc.cadml");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    // Module-pattern wrapper signature.
    EXPECT_NE(r.flat_text.find("cadml.module(\"math2\", [["), std::string::npos);
}

// ─── Explicit alias ────────────────────────────────────────────────

TEST(LuaImports, ExplicitAliasUsedInWrapper) {
    TempProject p;
    p.write("airfoils.lua",
        "function naca() return 42 end\n");
    p.write("wing.cadml",
        "version 0.1\n"
        "import \"airfoils.lua\" as foils\n"
        "<part><circle r=\"5\"/></part>");
    auto r = compile_file(p.root / "wing.cadml");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    // The wrapper binds to the explicit alias, not the filename.
    EXPECT_NE(r.flat_text.find("cadml.module(\"foils\""), std::string::npos);
    EXPECT_EQ(r.flat_text.find("cadml.module(\"airfoils\""), std::string::npos);
}

// ─── Catalogue prefix ──────────────────────────────────────────────

TEST(LuaImports, CtlPrefixForLuaModules) {
    TempProject p;
    p.write("ctl/aero/airfoils.lua",
        "function naca() return 42 end\n");
    p.write("wing.cadml",
        "version 0.1\n"
        "import \"ctl/aero/airfoils.lua\"\n"
        "<part><circle r=\"5\"/></part>");
    auto r = compile_file(p.root / "wing.cadml");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    EXPECT_NE(r.flat_text.find("function naca"), std::string::npos);
    // Default alias = filename without extension = "airfoils".
    EXPECT_NE(r.flat_text.find("cadml.module(\"airfoils\""), std::string::npos);
}

// ─── Multiple Lua imports ──────────────────────────────────────────

TEST(LuaImports, MultipleModulesCoexist) {
    TempProject p;
    p.write("airfoils.lua",
        "function naca() return 1 end\n");
    p.write("gears.lua",
        "function involute() return 2 end\n");
    p.write("rig.cadml",
        "version 0.1\n"
        "import \"airfoils.lua\"\n"
        "import \"gears.lua\"\n"
        "<part><circle r=\"5\"/></part>");
    auto r = compile_file(p.root / "rig.cadml");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    EXPECT_NE(r.flat_text.find("function naca"),     std::string::npos);
    EXPECT_NE(r.flat_text.find("function involute"), std::string::npos);
    EXPECT_NE(r.flat_text.find("cadml.module(\"airfoils\""),  std::string::npos);
    EXPECT_NE(r.flat_text.find("cadml.module(\"gears\""),     std::string::npos);
}

// ─── Mixed .cadml + .lua imports ───────────────────────────────────

TEST(LuaImports, MixedCadmlAndLuaImports) {
    TempProject p;
    p.write("airfoils.lua",
        "function naca(c, t, n) return c end\n");
    p.write("plate.cadml",
        "version 0.1\n<part><circle r=\"5\"/></part>");
    p.write("rig.cadml",
        "version 0.1\n"
        "import \"airfoils.lua\"\n"
        "import \"plate.cadml\"\n"
        "<part><plate/></part>");
    auto r = compile_file(p.root / "rig.cadml");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    // Both produce body content.
    EXPECT_NE(r.flat_text.find("function naca"), std::string::npos);
    EXPECT_NE(r.flat_text.find("<def name=\"plate\""), std::string::npos);
}

// ─── Realistic NACA usage ──────────────────────────────────────────

TEST(LuaImports, NACAModuleEndToEnd) {
    TempProject p;
    p.write("airfoils.lua",
        R"LUA(
local M = {}
function M.naca(c, t, n)
  local pts = {}
  for i = 0, n do
    local x = i / n
    local y = 5*t*(0.2969*math.sqrt(x) - 0.1260*x
                  - 0.3516*x^2 + 0.2843*x^3 - 0.1015*x^4)
    pts[#pts+1] = {x * c, y * c}
  end
  return cadml.path(pts)
end
return M
)LUA");
    p.write("wing.cadml",
        "version 0.1\n"
        "import \"airfoils.lua\"\n"
        "param chord = 100\n"
        "param thickness = 0.12\n"
        "<part>\n"
        "  <extrude height=\"50\">\n"
        "    <path d=\"{airfoils.naca(chord, thickness, 40)}\"/>\n"
        "  </extrude>\n"
        "</part>");
    auto r = compile_file(p.root / "wing.cadml");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    // The imported .lua module is preserved in the flat output as a
    // <script> block (source-map provenance).
    EXPECT_NE(r.flat_text.find("function M.naca"), std::string::npos);
    // Lua-call expressions are evaluated eagerly at bundle time per
    // spec §9.2: the {airfoils.naca(...)} body has been substituted
    // with the function's return value (an SVG path string starting
    // with "M ").
    EXPECT_EQ(r.flat_text.find("{airfoils.naca"), std::string::npos)
        << "Lua-call expressions must NOT survive symbolic per spec §9.2";
    // The path data should now appear as a literal d= attribute.
    // The NACA-4 series at chord=100 starts at (0,0) and walks along
    // the chord — easiest invariant: there's a `d="M 0,0` somewhere.
    EXPECT_NE(r.flat_text.find("d=\"M 0,0"), std::string::npos)
        << "the substituted path must start with M 0,0";
}

// ─── Behavioral: wrapper actually binds the alias at runtime ─────────
// These run the bundler's synthesized <script> through a real Lua
// runtime to verify the alias becomes callable, not just that the
// expected substrings appear in flat_text.

TEST(LuaImports, ModulePatternRuntimeBindsAlias) {
    TempProject p;
    p.write("math2.lua",
        "local M = {}\n"
        "function M.add(a, b) return a + b end\n"
        "function M.mul(a, b) return a * b end\n"
        "return M\n");
    p.write("calc.cadml",
        "version 0.1\n"
        "import \"math2.lua\"\n"
        "<part><circle r=\"5\"/></part>");
    auto r = compile_file(p.root / "calc.cadml");
    ASSERT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);

    cadml::LuaRuntime rt;
    auto load_errs = rt.load_inline_scripts(r.document);
    ASSERT_TRUE(load_errs.empty()) << load_errs[0].message;

    auto sum = call_number(rt, "math2.add", {3.0, 4.0});
    ASSERT_TRUE(sum.has_value()) << "math2.add not callable";
    EXPECT_DOUBLE_EQ(*sum, 7.0);

    auto prod = call_number(rt, "math2.mul", {6.0, 7.0});
    ASSERT_TRUE(prod.has_value());
    EXPECT_DOUBLE_EQ(*prod, 42.0);
}

TEST(LuaImports, FreeFormRuntimeBindsAlias) {
    TempProject p;
    // No `return` at the end: the file's globals are what it exports.
    p.write("airfoils.lua",
        "function naca(c, t, n) return c * t * n end\n"
        "function clarky(c, n) return naca(c, 1, n) end\n");
    p.write("wing.cadml",
        "version 0.1\n"
        "import \"airfoils.lua\"\n"
        "<part><circle r=\"5\"/></part>");
    auto r = compile_file(p.root / "wing.cadml");
    ASSERT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);

    cadml::LuaRuntime rt;
    auto load_errs = rt.load_inline_scripts(r.document);
    ASSERT_TRUE(load_errs.empty()) << load_errs[0].message;

    auto v = call_number(rt, "airfoils.naca", {2.0, 3.0, 4.0});
    ASSERT_TRUE(v.has_value()) << "airfoils.naca not callable";
    EXPECT_DOUBLE_EQ(*v, 24.0);
    // Its functions still reach each other.
    EXPECT_EQ(call_number(rt, "airfoils.clarky", {2.0, 4.0}), 8.0);
    // And are the module's own: nothing lands in the importer's globals.
    EXPECT_FALSE(call_number(rt, "naca", {2.0, 3.0, 4.0}).has_value());
}

TEST(LuaImports, ExplicitAliasUsedAtRuntime) {
    TempProject p;
    p.write("math2.lua",
        "local M = {}\n"
        "function M.id(x) return x end\n"
        "return M\n");
    p.write("calc.cadml",
        "version 0.1\n"
        "import \"math2.lua\" as mm\n"
        "<part><circle r=\"5\"/></part>");
    auto r = compile_file(p.root / "calc.cadml");
    ASSERT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);

    cadml::LuaRuntime rt;
    auto load_errs = rt.load_inline_scripts(r.document);
    ASSERT_TRUE(load_errs.empty()) << load_errs[0].message;

    auto v = call_number(rt, "mm.id", {123.0});
    ASSERT_TRUE(v.has_value());
    EXPECT_DOUBLE_EQ(*v, 123.0);

    // The filename-derived alias should NOT be bound.
    auto v2 = call_number(rt, "math2.id", {123.0});
    EXPECT_FALSE(v2.has_value());
}

// ─── Modules are sealed; older files are told ───────────────────────

namespace {

std::string all_messages(const std::vector<CompileError>& list) {
    std::string out;
    for (const auto& e : list) out += e.message + "\n";
    return out;
}

// A part whose height is `expr`, importing a free-form module that
// defines dbl().
CompileResult compile_with_module(TempProject& p, const std::string& version,
                                  const std::string& expr) {
    p.write("m.lua", "function dbl(x) return x * 2 end\n");
    p.write("a.cadml",
        "version " + version + "\n"
        "import \"m.lua\"\n"
        "<part name=\"p\"><extrude height=\"" + expr + "\">"
        "<circle r=\"1\"/></extrude></part>");
    return compile_file(p.root / "a.cadml");
}

}  // namespace

TEST(LuaImports, AModulesFunctionNeedsItsAliasFrom04) {
    TempProject p;
    auto r = compile_with_module(p, "0.4", "{dbl(4)}");
    ASSERT_FALSE(r.ok());
    EXPECT_NE(all_messages(r.errors).find("`dbl` is not a function this file"),
              std::string::npos);

    auto ok = compile_with_module(p, "0.4", "{m.dbl(4)}");
    ASSERT_TRUE(ok.ok()) << all_messages(ok.errors);
    EXPECT_NE(ok.flat_text.find("height=\"8\""), std::string::npos);
    EXPECT_TRUE(ok.warnings.empty()) << all_messages(ok.warnings);
}

TEST(LuaImports, AnOlderFileKeepsCompilingAndIsToldWhatToWrite) {
    TempProject p;
    auto r = compile_with_module(p, "0.3", "{dbl(4)}");
    ASSERT_TRUE(r.ok()) << all_messages(r.errors);
    EXPECT_NE(r.flat_text.find("height=\"8\""), std::string::npos);
    EXPECT_NE(all_messages(r.warnings).find("write `m.dbl`"), std::string::npos);
}

// ─── Lua calls in param defaults ────────────────────────────────────

TEST(LuaImports, AParamDefaultMayCallAScriptWithEarlierParams) {
    TempProject p;
    p.write("m.lua", "function dbl(x) return x * 2 end\n"
                     "function third() return 1 / 3 end\n");
    p.write("a.cadml",
        "version 0.4\n"
        "import \"m.lua\"\n"
        "param a = 2\n"
        "param b = m.dbl(a)\n"
        "param c = {m.dbl(b) + 1}\n"
        "param d = c * 2\n"
        "param e = inline(d)\n"
        "param f = m.third()\n"
        "<script>function inline(x) return x + cadml.param('b') end</script>\n"
        "<part name=\"p\"><extrude height=\"{d}\"><circle r=\"{e}\"/></extrude>"
        "</part>");
    auto r = compile_file(p.root / "a.cadml");
    ASSERT_TRUE(r.ok()) << all_messages(r.errors);
    EXPECT_NE(r.flat_text.find("<param name=\"b\" value=\"4\""), std::string::npos);
    EXPECT_NE(r.flat_text.find("<param name=\"c\" value=\"9\""), std::string::npos);
    // No script is involved, so it stays an expression.
    EXPECT_NE(r.flat_text.find("<param name=\"d\" value=\"c * 2\""),
              std::string::npos);
    EXPECT_NE(r.flat_text.find("<param name=\"e\" value=\"22\""), std::string::npos);
    // All 17 digits, so the engine reads back the number the script gave.
    EXPECT_NE(r.flat_text.find("value=\"0.33333333333333331\""),
              std::string::npos);
}

TEST(LuaImports, TextIsUsedOnlyWhereTextCanStand) {
    const auto file = [](const std::string& version, const std::string& shape) {
        return "version " + version + "\n<script>"
            "function text() return '4' end\n"
            "function big(x) return x > 3 end\n"
            "function outline() return 'M 0 0 L 1 0 L 1 1 Z' end\n"
            "</script>\n"
            "<part name=\"p\">\n" + shape + "</part>";
    };
    const auto high = [](const std::string& height) {
        return "<extrude height=\"" + height + "\"><circle r=\"1\"/></extrude>";
    };
    EXPECT_TRUE(compile_string(file("0.4",
        "<extrude height=\"1\"><path d=\"{outline()}\"/></extrude>")).ok());
    const std::pair<std::string, const char*> wrong[] = {
        { high("{text()}"), "`text` returned text where a number is needed" },
        { "<group transform=\"translate({text()}, 0, 0)\">" + high("1") + "</group>",
          "`text` returned text where a number is needed" },
        { high("{10 + big(5)}"), "`big` returned true; return a number" },
    };
    for (const auto& [shape, says] : wrong) {
        const auto now = compile_string(file("0.4", shape));
        ASSERT_EQ(now.errors.size(), 1u) << shape << all_messages(now.errors);
        EXPECT_EQ(now.errors[0].category, CompileError::Lua);
        EXPECT_NE(now.errors[0].message.find(says), std::string::npos);
        EXPECT_EQ(now.errors[0].source.line, 7u);
        const auto older = compile_string(file("0.3", shape));
        ASSERT_TRUE(older.ok()) << shape << all_messages(older.errors);
        ASSERT_EQ(older.warnings.size(), 1u) << shape;
        EXPECT_NE(older.warnings[0].message.find(says), std::string::npos);
        EXPECT_NE(older.warnings[0].message.find("error from version 0.4"),
                  std::string::npos);
        EXPECT_EQ(older.warnings[0].source.line, 7u);
    }
    EXPECT_NE(compile_string(file("0.3", high("{text()}"))).flat_text
                  .find("height=\"4\""), std::string::npos);
}

TEST(LuaImports, AParamDefaultThatCannotBeWorkedOutSaysWhy) {
    struct Case { const char* value; const char* says; };
    for (const auto& c : {
            Case{ "nothing()",   "param `x`: Lua function `nothing` returned nothing" },
            Case{ "a_table()",   "param `x`: Lua function `a_table` returned a table" },
            Case{ "text()",      "param `x`: `text` returned text where a number is needed" },
            Case{ "nan()",       "param `x`: Lua function `nan` returned nan" },
            Case{ "fails()",     "param `x`: Lua call `fails`: script:5: no" },
            Case{ "missing(1)",  "param `x`: `missing` is not a function this file" },
            Case{ "max(1, 2, 3)", "param `x`: `max` takes 2 arguments, not 3" } }) {
        const std::string source =
            "version 0.4\n"
            "param x = " + std::string(c.value) + "\n"
            "<script>function nothing() end\n"
            "function a_table() return {} end\n"
            "function text() return 'abc' end\n"
            "function nan() return 0/0 end\n"
            "function fails() error('no') end</script>\n"
            "<part name=\"p\"><extrude height=\"{x}\"><circle r=\"1\"/></extrude>"
            "</part>";
        auto r = compile_string(source);
        EXPECT_FALSE(r.ok()) << c.value;
        EXPECT_NE(all_messages(r.errors).find(c.says), std::string::npos)
            << c.value << "\n" << all_messages(r.errors);
    }
}

TEST(LuaImports, AParamMayCallLuasOwnLibraryInAFileWithoutScripts) {
    const auto r = compile_in_memory({ { "main.cadml",
        "version 0.4\nparam h = {math.max(1, 2, 3)}\n"
        "<part name=\"p\"><extrude height=\"{h}\"><circle r=\"1\"/></extrude></part>\n" } },
        "main.cadml");
    ASSERT_TRUE(r.ok()) << r.errors[0].message;
    EXPECT_NE(r.flat_text.find("value=\"3\""), std::string::npos) << r.flat_text;
}

TEST(LuaImports, AScriptedDefaultFollowsTheValuePassedToThePart) {
    TempProject p;
    p.write("gear.cadml",
        "version 0.4\n"
        "param teeth = 12\n"
        "param tip = radius(teeth)\n"
        "<script>function radius(n) return n / 2 end</script>\n"
        "<part name=\"gear\"><extrude height=\"1\"><circle r=\"{tip}\"/>"
        "</extrude></part>");
    p.write("a.cadml",
        "version 0.4\n"
        "import \"gear.cadml\"\n"
        "<part name=\"p\"><gear teeth=\"20\"/></part>");
    auto r = compile_file(p.root / "a.cadml");
    ASSERT_TRUE(r.ok()) << all_messages(r.errors);
    EXPECT_NE(r.flat_text.find("name=\"tip\" value=\"10\""), std::string::npos)
        << r.flat_text;
}

// ─── Limits ─────────────────────────────────────────────────────────

TEST(LuaImports, AScriptThatNeverEndsIsOneError) {
    auto r = compile_string(
        "version 0.4\n"
        "<script>function f() while true do end end</script>\n"
        "<part name=\"p\"><extrude height=\"{f()}\"><circle r=\"{f()}\"/>"
        "<circle r=\"{f()}\"/></extrude></part>");
    ASSERT_EQ(r.errors.size(), 1u) << all_messages(r.errors);
    EXPECT_EQ(r.errors[0].category, CompileError::Lua);
    EXPECT_NE(r.errors[0].message.find("ran too long"), std::string::npos);
}

TEST(LuaImports, MoreFilesDoNotBuyMoreInstructions) {
    // Each file alone stays under the limit; the compile as a whole doesn't.
    TempProject p;
    const std::string busy =
        "<script>function busy() for i = 1, 6e7 do end return 1 end</script>\n";
    p.write("b.cadml",
        "version 0.4\n" + busy +
        "<part name=\"b\"><extrude height=\"{busy()}\"><circle r=\"1\"/>"
        "</extrude></part>");
    p.write("a.cadml",
        "version 0.4\n"
        "import \"b.cadml\"\n" + busy +
        "<part name=\"p\"><extrude height=\"{busy()}\"><circle r=\"1\"/>"
        "</extrude><b/></part>");
    auto alone = compile_file(p.root / "b.cadml");
    EXPECT_TRUE(alone.ok()) << all_messages(alone.errors);
    auto r = compile_file(p.root / "a.cadml");
    ASSERT_EQ(r.errors.size(), 1u) << all_messages(r.errors);
    EXPECT_NE(r.errors[0].message.find("ran too long"), std::string::npos);
}

// A scripted param has no value while loops are unrolled; say so rather
// than call it undefined.
TEST(LuaImports, AScriptedParamCountsALoopAndFollowsTheImporter) {
    for (const char* loop : {
            "<for var=\"i\" from=\"0\" to=\"1\" steps=\"{n}\">"
            "<extrude height=\"1\"><circle r=\"1\"/></extrude></for>",
            "<pattern type=\"linear\" count=\"{n}\" spacing=\"2\">"
            "<extrude height=\"1\"><circle r=\"1\"/></extrude></pattern>" }) {
        TempProject p;
        p.write("row.cadml",
            std::string("version 0.4\nparam k = 3\nparam n = {cnt(k)}\n"
                        "<script>function cnt(k) return k + 1 end</script>\n"
                        "<part name=\"row\">") + loop + "</part>\n");
        p.write("a.cadml", "version 0.4\nimport \"row.cadml\"\n"
                           "<part name=\"p\"><row k=\"5\"/></part>\n");
        const auto circles = [&](const char* file) {
            const auto r = compile_file(p.root / file);
            EXPECT_TRUE(r.ok()) << loop << "\n" << all_messages(r.errors);
            std::size_t n = 0;
            for (auto at = r.flat_text.find("<circle"); at != std::string::npos;
                 at = r.flat_text.find("<circle", at + 1)) ++n;
            return n;
        };
        EXPECT_EQ(circles("row.cadml"), 4u) << loop;
        // Every use has a copy, so the export with its own value is not
        // worked out.
        EXPECT_EQ(circles("a.cadml"), 6u) << loop;
    }
}
