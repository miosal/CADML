// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/lua.hpp>
#include <cadml/parser.hpp>

#include <gtest/gtest.h>

using namespace cadml;

namespace {

double call_n(LuaRuntime& lua, std::string_view name,
              const std::vector<double>& args = {}) {
    std::vector<LuaError> errs;
    const auto v = lua.call(name, args, {}, errs);
    EXPECT_TRUE(v && std::holds_alternative<double>(*v))
        << (errs.empty() ? "" : errs[0].message);
    return v && std::holds_alternative<double>(*v) ? std::get<double>(*v) : 0;
}

std::string call_s(LuaRuntime& lua, std::string_view name,
                    const std::vector<double>& args = {}) {
    std::vector<LuaError> errs;
    const auto v = lua.call(name, args, {}, errs);
    EXPECT_TRUE(v && std::holds_alternative<std::string>(*v))
        << (errs.empty() ? "" : errs[0].message);
    return v && std::holds_alternative<std::string>(*v)
        ? std::get<std::string>(*v) : "";
}

// The message of the error that calling `name` gives.
std::string call_error(LuaRuntime& lua, std::string_view name,
                       const std::vector<double>& args = {}) {
    std::vector<LuaError> errs;
    EXPECT_FALSE(lua.call(name, args, {}, errs).has_value());
    return errs.empty() ? "" : errs[0].message;
}

LuaRuntime& load(LuaRuntime& lua, std::string source) {
    Document doc;
    Node script;
    script.type  = NodeType::Script;
    script.attrs = ScriptAttrs{ "lua", std::move(source) };
    doc.nodes.push_back(script);
    const auto errs = lua.load_inline_scripts(doc);
    EXPECT_TRUE(errs.empty()) << errs[0].message;
    return lua;
}

std::string load_error(LuaRuntime& lua, std::string source) {
    Document doc;
    Node script;
    script.type  = NodeType::Script;
    script.attrs = ScriptAttrs{ "lua", std::move(source) };
    doc.nodes.push_back(script);
    const auto errs = lua.load_inline_scripts(doc);
    EXPECT_EQ(errs.size(), 1u);
    return errs.empty() ? "" : errs[0].message;
}

}  // namespace

// ─── Basic execution ────────────────────────────────────────────────

TEST(Lua, EmptyRuntimeHasNoUserFunctions) {
    LuaRuntime lua;
    std::vector<LuaError> errs;
    auto v = lua.call("missing", {}, {}, errs);
    EXPECT_FALSE(v.has_value());
}

TEST(Lua, InlineScriptDefinesGlobalFunction) {
    LuaRuntime lua;
    Document doc;
    doc.nodes.push_back(Node{
        NodeType::Script, NO_NODE, NO_NODE, NO_NODE,
        ScriptAttrs{ "lua", "function double(x) return x * 2 end" },
        SourceRange{}, UINT32_MAX
    });
    auto errs = lua.load_inline_scripts(doc);
    EXPECT_TRUE(errs.empty());
    EXPECT_NEAR(call_n(lua, "double", {21}), 42.0, 1e-9);
}

TEST(Lua, InlineScriptWithError) {
    LuaRuntime lua;
    Document doc;
    doc.nodes.push_back(Node{
        NodeType::Script, NO_NODE, NO_NODE, NO_NODE,
        ScriptAttrs{ "lua", "this is not valid lua" },
        SourceRange{}, UINT32_MAX
    });
    auto errs = lua.load_inline_scripts(doc);
    EXPECT_FALSE(errs.empty());
}

TEST(Lua, NonLuaLanguageRejected) {
    LuaRuntime lua;
    Document doc;
    doc.nodes.push_back(Node{
        NodeType::Script, NO_NODE, NO_NODE, NO_NODE,
        ScriptAttrs{ "python", "print('hi')" },
        SourceRange{}, UINT32_MAX
    });
    auto errs = lua.load_inline_scripts(doc);
    EXPECT_EQ(errs.size(), 1u);
}

// ─── Parameter binding (kebab→snake) ───────────────────────────────

TEST(Lua, ParamsAvailableAsSnakeCase) {
    LuaRuntime lua;
    lua.set_params({{"max-thickness", 0.12}, {"chord", 100}});
    Document doc;
    doc.nodes.push_back(Node{
        NodeType::Script, NO_NODE, NO_NODE, NO_NODE,
        ScriptAttrs{ "lua",
            "function get_thickness() return max_thickness end\n"
            "function get_chord()     return chord end" },
        SourceRange{}, UINT32_MAX
    });
    EXPECT_TRUE(lua.load_inline_scripts(doc).empty());
    EXPECT_NEAR(call_n(lua, "get_thickness"), 0.12, 1e-9);
    EXPECT_NEAR(call_n(lua, "get_chord"),     100, 1e-9);
}

TEST(Lua, CadmlParamFunctionAcceptsKebabAndSnake) {
    LuaRuntime lua;
    lua.set_params({{"max-thickness", 0.12}});
    Document doc;
    doc.nodes.push_back(Node{
        NodeType::Script, NO_NODE, NO_NODE, NO_NODE,
        ScriptAttrs{ "lua",
            "function via_kebab() return cadml.param(\"max-thickness\") end\n"
            "function via_snake() return cadml.param(\"max_thickness\") end" },
        SourceRange{}, UINT32_MAX
    });
    EXPECT_TRUE(lua.load_inline_scripts(doc).empty());
    EXPECT_NEAR(call_n(lua, "via_kebab"), 0.12, 1e-9);
    EXPECT_NEAR(call_n(lua, "via_snake"), 0.12, 1e-9);
}

TEST(Lua, UndefinedParamRaisesError) {
    // Per spec / lua-embedding.md §3.1: cadml.param() must raise on
    // unknown names rather than silently returning 0. Silent zeros
    // produce subtly wrong geometry that's very hard to debug.
    LuaRuntime lua;
    Document doc;
    doc.nodes.push_back(Node{
        NodeType::Script, NO_NODE, NO_NODE, NO_NODE,
        ScriptAttrs{ "lua",
            "function f() return cadml.param(\"missing\") end" },
        SourceRange{}, UINT32_MAX
    });
    EXPECT_TRUE(lua.load_inline_scripts(doc).empty());

    std::vector<LuaError> errs;
    auto v = lua.call("f", {}, {}, errs);
    EXPECT_FALSE(v.has_value());
    ASSERT_FALSE(errs.empty());
    EXPECT_NE(errs[0].message.find("cadml.param"), std::string::npos)
        << "expected the Lua error to mention cadml.param";
    EXPECT_NE(errs[0].message.find("missing"), std::string::npos)
        << "expected the Lua error to mention the offending name";
}

// ─── cadml.path() ───────────────────────────────────────────────────

TEST(Lua, CadmlPathBuildsSVGString) {
    LuaRuntime lua;
    Document doc;
    doc.nodes.push_back(Node{
        NodeType::Script, NO_NODE, NO_NODE, NO_NODE,
        ScriptAttrs{ "lua",
            "function tri()\n"
            "  return cadml.path({{0,0}, {10,0}, {5,8}})\n"
            "end" },
        SourceRange{}, UINT32_MAX
    });
    EXPECT_TRUE(lua.load_inline_scripts(doc).empty());
    auto s = call_s(lua, "tri");
    EXPECT_EQ(s, "M 0,0 L 10,0 5,8 Z");
}

TEST(Lua, CadmlPathKeepsEveryPointExactly) {
    LuaRuntime lua;
    load(lua, "function f() return cadml.path({{12345.64, 0.1}, {1/3, -1e7},"
              " {0.1 + 0.2, 1e-9}}) end");
    EXPECT_EQ(call_s(lua, "f"), "M 12345.64,0.1 L 0.3333333333333333,-10000000"
                                " 0.30000000000000004,1e-09 Z");
}

// ─── Sandbox ────────────────────────────────────────────────────────

TEST(Lua, IoLibraryUnavailable) {
    LuaRuntime lua;
    Document doc;
    doc.nodes.push_back(Node{
        NodeType::Script, NO_NODE, NO_NODE, NO_NODE,
        ScriptAttrs{ "lua", "function f() return io and 1 or 0 end" },
        SourceRange{}, UINT32_MAX
    });
    EXPECT_TRUE(lua.load_inline_scripts(doc).empty());
    EXPECT_NEAR(call_n(lua, "f"), 0.0, 1e-9);
}

TEST(Lua, RequireDisabled) {
    LuaRuntime lua;
    Document doc;
    doc.nodes.push_back(Node{
        NodeType::Script, NO_NODE, NO_NODE, NO_NODE,
        ScriptAttrs{ "lua",
            "function f() return require == nil and 1 or 0 end" },
        SourceRange{}, UINT32_MAX
    });
    EXPECT_TRUE(lua.load_inline_scripts(doc).empty());
    EXPECT_NEAR(call_n(lua, "f"), 1.0, 1e-9);
}

TEST(Lua, MathLibraryAvailable) {
    LuaRuntime lua;
    Document doc;
    doc.nodes.push_back(Node{
        NodeType::Script, NO_NODE, NO_NODE, NO_NODE,
        ScriptAttrs{ "lua",
            "function f() return math.sqrt(16) end" },
        SourceRange{}, UINT32_MAX
    });
    EXPECT_TRUE(lua.load_inline_scripts(doc).empty());
    EXPECT_NEAR(call_n(lua, "f"), 4.0, 1e-9);
}

// ─── Module loading (free-form vs module-pattern) ──────────────────

TEST(Lua, ModulePatternBindsReturnedTable) {
    LuaRuntime lua;
    auto errs = lua.load_module(
        "local M = {}\n"
        "function M.add(a, b) return a + b end\n"
        "function M.mul(a, b) return a * b end\n"
        "return M\n",
        "math2", {});
    EXPECT_TRUE(errs.empty());
    EXPECT_NEAR(call_n(lua, "math2.add", {3, 4}), 7.0, 1e-9);
    EXPECT_NEAR(call_n(lua, "math2.mul", {3, 4}), 12.0, 1e-9);
}

TEST(Lua, FreeFormBindsTopLevelGlobals) {
    LuaRuntime lua;
    auto errs = lua.load_module(
        "function shout(x) return x * 100 end\n"
        "function whisper(x) return x / 100 end\n",
        "freeform", {});
    EXPECT_TRUE(errs.empty()) << (errs.empty() ? "" : errs[0].message);
    EXPECT_NEAR(call_n(lua, "freeform.shout",   {2}), 200.0, 1e-9);
    EXPECT_NEAR(call_n(lua, "freeform.whisper", {200}), 2.0, 1e-9);
}

TEST(Lua, ModulePatternLocalsRemainPrivate) {
    LuaRuntime lua;
    auto errs = lua.load_module(
        "local M = {}\n"
        "local function helper(x) return x + 1 end\n"
        "function M.exposed(x) return helper(x) end\n"
        "return M\n",
        "mod", {});
    EXPECT_TRUE(errs.empty());
    EXPECT_NEAR(call_n(lua, "mod.exposed", {5}), 6.0, 1e-9);
    // helper is not exposed.
    std::vector<LuaError> errs2;
    auto v = lua.call("mod.helper", {5}, {}, errs2);
    EXPECT_FALSE(v.has_value());
}

TEST(Lua, MultipleModulesDontConflict) {
    LuaRuntime lua;
    EXPECT_TRUE(lua.load_module(
        "function compute(x) return x * 2 end\n", "a", {}).empty());
    EXPECT_TRUE(lua.load_module(
        "function compute(x) return x * 3 end\n", "b", {}).empty());
    EXPECT_NEAR(call_n(lua, "a.compute", {5}), 10.0, 1e-9);
    EXPECT_NEAR(call_n(lua, "b.compute", {5}), 15.0, 1e-9);
}

TEST(Lua, EmptyModuleOK) {
    LuaRuntime lua;
    auto errs = lua.load_module("", "empty", {});
    EXPECT_TRUE(errs.empty());
}

// ─── End-to-end: CADML script + airfoil-like profile ──────────────

TEST(Lua, NACAProfileLikeIntegration) {
    LuaRuntime lua;
    auto errs = lua.load_module(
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
)LUA",
        "airfoils", {});
    EXPECT_TRUE(errs.empty()) << (errs.empty() ? "" : errs[0].message);
    auto path = call_s(lua, "airfoils.naca", {100, 0.12, 10});
    EXPECT_NE(path.find("M "), std::string::npos);
    EXPECT_NE(path.find(" L "), std::string::npos);
    EXPECT_NE(path.find("Z"), std::string::npos);
}

TEST(Lua, ScriptsCannotWriteToTheHostsOutput) {
    // stdout carries the compiled document or a tool protocol.
    LuaRuntime lua;
    ::testing::internal::CaptureStdout();
    ::testing::internal::CaptureStderr();
    Document doc;
    Node script;
    script.type  = NodeType::Script;
    script.attrs = ScriptAttrs{ "lua",
        "print('forged reply')\n"
        "warn('@on') warn('forged warning')\n"
        "function f() print('from a call') return 7 end" };
    doc.nodes.push_back(script);
    auto errs = lua.load_inline_scripts(doc);
    const double seven = call_n(lua, "f");
    const std::string out = ::testing::internal::GetCapturedStdout();
    const std::string err = ::testing::internal::GetCapturedStderr();
    EXPECT_TRUE(errs.empty()) << errs[0].message;
    EXPECT_DOUBLE_EQ(seven, 7);
    EXPECT_EQ(out, "");
    EXPECT_EQ(err, "");
}

// ─── Limits ─────────────────────────────────────────────────────────

namespace {

std::shared_ptr<LuaBudget> small_budget() {
    auto b = std::make_shared<LuaBudget>();
    b->instructions = 1'000'000;
    b->allocation   = 32u * 1024 * 1024;
    b->live_limit   = 8u * 1024 * 1024;
    return b;
}

}  // namespace

TEST(LuaLimits, EndlessLoopIsStoppedInACallAndWhileLoading) {
    LuaRuntime in_call(small_budget());
    load(in_call, "function f() while true do end end");
    EXPECT_NE(call_error(in_call, "f").find("ran too long"), std::string::npos);

    LuaRuntime at_load(small_budget());
    EXPECT_NE(load_error(at_load, "while true do end").find("ran too long"),
              std::string::npos);
}

TEST(LuaLimits, NothingAScriptCatchesOrDefersOutlivesTheLimit) {
    for (const char* body : {
            // pcall swallows the error; the limit is raised again.
            "while true do pcall(function() while true do end end) end",
            // A to-be-closed variable runs its handler on the way out.
            "local x <close> = setmetatable({}, {__close = function()"
            "  while true do end end})",
            // goto is a loop too.
            "::top:: goto top" }) {
        LuaRuntime lua(small_budget());
        load(lua, std::string("function f() ") + body + " end");
        EXPECT_NE(call_error(lua, "f").find("ran too long"), std::string::npos)
            << body;
    }
}

TEST(LuaLimits, MemoryHeldAndMemoryChurnedAreBothCapped) {
    auto roomy = std::make_shared<LuaBudget>();
    roomy->live_limit = 8u * 1024 * 1024;
    LuaRuntime held(roomy);
    load(held, "function f() local t = {} for i = 1, 1e9 do"
               "  t[i] = string.rep('x', 1000) .. i end end");
    EXPECT_NE(call_error(held, "f").find("too much memory at once"),
              std::string::npos);

    auto budget = small_budget();
    budget->instructions = 100'000'000;
    LuaRuntime churned(budget);
    load(churned, "function f() for i = 1, 1e9 do"
                  "  local s = ('x'):rep(100) .. i end end");
    EXPECT_NE(call_error(churned, "f").find("allocated too much"),
              std::string::npos);
}

TEST(LuaLimits, LibraryLoopsThatRunNoInstructionsAreRefused) {
    struct Case { const char* body; const char* says; };
    for (const auto& c : {
            // One message for every way of going over the limit.
            Case{ "table.move({}, 1, 1e15, 2)", "ran too long" },
            Case{ "table.remove(setmetatable({}, {__len = function()"
                  " return 1e15 end}), 1)", "ran too long" },
            Case{ "table.sort(setmetatable({}, {__len = function()"
                  " return 2^31 - 2 end}))", "compare two nil" },
            Case{ "string.find(('a'):rep(5000), '.-.-.-.-.-.-b')",
                  "ran too long" },
            Case{ "('a'):rep(5000):gsub('.-.-.-.-.-.-b', '')", "ran too long" },
            Case{ "string.rep('', 1e15)", "ran too long" },
            Case{ "local f = ('<'):rep(4e5) for i = 1, 1e5 do"
                  " string.packsize(f) end", "ran too long" },
            Case{ "local s = (' '):rep(4e5) for i = 1, 1e5 do"
                  " tonumber(s) end", "ran too long" },
            Case{ "('('):rep(1e6):match('%b()x')", "ran too long" },
            Case{ "('a'):rep(1e5):match('[' .. ('b'):rep(1e5) .. ']')",
                  "ran too long" },
            Case{ "('a'):rep(1e6):match(('a'):rep(5e5) .. 'b%d')",
                  "ran too long" },
            Case{ "xpcall(function() end, function() while true do end end)",
                  "xpcall is not available" } }) {
        LuaRuntime lua(small_budget());
        load(lua, std::string("function f() ") + c.body + " return 1 end");
        EXPECT_NE(call_error(lua, "f").find(c.says), std::string::npos)
            << c.body;
    }
}

TEST(LuaLimits, NoTableIsWeak) {
    // Collecting a chain through weak keys takes a pass for every link that
    // the order of the table does not follow: more than a minute here.
    for (const char* weak : {
            "local e = setmetatable({}, {__mode = 'k'})",
            "local mt = {} local e = setmetatable({}, mt) mt.__mode = 'k'",
            "local e = setmetatable({}, {__mode = 'v'})" }) {
        LuaRuntime lua;
        load(lua, std::string("function f() ") + weak +
            " local k = {} for i = 1, 5000 do k[i] = {} end"
            " for i = 5000, 2, -1 do local j = math.random(i)"
            "  k[i], k[j] = k[j], k[i] end"
            " for i = 1, 4999 do e[k[i]] = k[i + 1] end"
            " local first = k[1] k = nil"
            " for i = 1, 1e6 do local x = {i} end"
            " local n = 0 while first do first = e[first] n = n + 1 end"
            " return n end");
        EXPECT_DOUBLE_EQ(call_n(lua, "f"), 5000) << weak;
    }
}

TEST(LuaLimits, ParsingIsCharged) {
    // Lua walks the list of all jumps so far at each further `and`.
    std::string chain = "local a = 1 return a";
    for (int i = 0; i < 100'000; ++i) chain += " and a";
    LuaRuntime lua(small_budget());
    EXPECT_NE(load_error(lua, chain).find("ran too long"), std::string::npos);
}

TEST(LuaLimits, PlainLoopsOverListsAndTextFit) {
    LuaRuntime lua;
    load(lua,
        "function appends() local t = {} for i = 1, 200000 do"
        " table.insert(t, i) end for i = 1, 1000 do table.remove(t) end"
        " return #t end\n"
        "function bytes() local s, n = ('ab'):rep(20000), 0"
        " for i = 1, #s do n = n + s:byte(i) end return n end");
    EXPECT_DOUBLE_EQ(call_n(lua, "appends"), 199000);
    EXPECT_DOUBLE_EQ(call_n(lua, "bytes"), 20000 * (97 + 98));
}

TEST(LuaLimits, OneInstructionThatReadsALotIsCharged) {
    std::string names = "a0";
    for (int i = 1; i < 190; ++i) names += ",a" + std::to_string(i);
    const std::string closures = "local " + names + " for i = 1, 3e5 do"
        " local c = function() return " + names + " end end";
    for (const char* body : {
            // An emptied table is walked from its start by every `next`.
            "local t = {} for i = 1, 1e6 do t[i] = i end"
            " for i = 1, 1e6 do t[i] = nil end"
            " for i = 1, 3e7 do next(t) end",
            // An iterator that has found nothing searches again.
            "local it = ('a'):rep(1e7):gmatch('b')"
            " for i = 1, 3e7 do it() end",
            // A long text used as a number, or compared, is read each time.
            "local s = ('0'):rep(1e7) for i = 1, 3e7 do local x = s + 0 end",
            "local s = ('0'):rep(1e6) local u = ('0'):rep(1e6 - 1) .. '0'"
            " for i = 1, 3e7 do local x = s < u end",
            "local s = ('a'):rep(1e7) for i = 1, 3e7 do"
            " s:find('b', 1, true) end",
            // Copying many arguments is one instruction, and so is the new
            // key that makes Lua count a large table's items again.
            "local t = {} for i = 1, 2e5 do t[i] = i end"
            " local function g(...) for i = 1, 3e7 do select('#', ...) end end"
            " g(table.unpack(t))",
            "local t = {} for i = 1, 1e6 do t[i] = i end"
            " for i = 1, 3e7 do local k = 'k' .. i % 7 t[k] = 1 t[k] = nil end",
            // A new closure looks for each local it holds among those that
            // others hold already.
            closures.c_str() }) {
        auto budget = std::make_shared<LuaBudget>();
        budget->instructions = 20'000'000;
        LuaRuntime lua(budget);
        load(lua, std::string("function f() ") + body + " return 1 end");
        EXPECT_NE(call_error(lua, "f").find("ran too long"), std::string::npos)
            << body;
    }
}

TEST(LuaSameOutput, TablesAreWalkedInOneOrderOnEveryRun) {
    // Each state used to seed its hashes from the clock and its address.
    LuaRuntime lua;
    load(lua,
        "function f() local t = { alpha = 1, beta = 2, gamma = 3, delta = 4,"
        " epsilon = 5, zeta = 6, eta = 7, theta = 8 }\n"
        " local n, place = 0, 0\n"
        " for _, v in pairs(t) do place = place + 1 n = n * 9 + v end\n"
        " return n end");
    const double first = call_n(lua, "f");
    LuaRuntime again;
    load(again,
        "function f() local t = { alpha = 1, beta = 2, gamma = 3, delta = 4,"
        " epsilon = 5, zeta = 6, eta = 7, theta = 8 }\n"
        " local n, place = 0, 0\n"
        " for _, v in pairs(t) do place = place + 1 n = n * 9 + v end\n"
        " return n end");
    EXPECT_DOUBLE_EQ(call_n(again, "f"), first);
}

TEST(LuaSameOutput, AnAddressIsNeitherPrintedNorAnOrder) {
    LuaRuntime lua;
    load(lua,
        "function shown() return #tostring({}) + #tostring(print) end\n"
        "function formatted() return #string.format('%s', {}) end\n"
        "function pointer() return #string.format('%p', {}) end\n"
        "function keyed() local t = { [{}] = 1, [{}] = 2 }"
        " for k in pairs(t) do end return 1 end\n"
        "function named() local t = setmetatable({}, { __tostring ="
        " function() return 'four' end }) return #tostring(t) end");
    EXPECT_DOUBLE_EQ(call_n(lua, "shown"), 5 + 8);      // "table", "function"
    EXPECT_NE(call_error(lua, "formatted").find("is a table"),
              std::string::npos);
    EXPECT_NE(call_error(lua, "pointer").find("address"), std::string::npos);
    EXPECT_NE(call_error(lua, "keyed").find("differs from run to run"),
              std::string::npos);
    EXPECT_DOUBLE_EQ(call_n(lua, "named"), 4);
}

TEST(LuaModules, AScriptCannotMakeAModule) {
    LuaRuntime lua;
    EXPECT_NE(load_error(lua, "cadml.module('math', 'return {}')").find("nil"),
              std::string::npos);
}

TEST(LuaLimits, FinalizersAreRefused) {
    LuaRuntime lua(small_budget());
    EXPECT_NE(load_error(lua, "setmetatable({}, {__gc = function()"
                              " while true do end end})").find("__gc"),
              std::string::npos);
    // Other metatables still work.
    LuaRuntime ok;
    load(ok, "local V = {} V.__index = V function V.twice(v) return v.x * 2 end\n"
             "function f() return setmetatable({ x = 21 }, V):twice() end");
    EXPECT_DOUBLE_EQ(call_n(ok, "f"), 42);
}

TEST(LuaLimits, PatternAndTableFunctionsStillWorkWithinTheBudget) {
    LuaRuntime lua;
    load(lua,
        "function size() local d, l = ('M8x40'):match('M(%d+)x(%d+)')"
        "  return d * l end\n"
        "function count() local n = 0 for _ in ('a,b,c'):gmatch('[^,]+') do"
        "  n = n + 1 end return n end\n"
        "function swap() return (('1 2 3'):gsub(' ', ',')) end\n"
        "function at() return (('bolt-m8'):find('-', 1, true)) end\n"
        "function sorted() local t = {3, 1, 2} table.sort(t)"
        "  table.insert(t, 4) return table.concat(t, ' ') end\n"
        "function sum() return select('#', table.unpack({1, 2, 3})) end\n");
    EXPECT_DOUBLE_EQ(call_n(lua, "size"), 320);
    EXPECT_DOUBLE_EQ(call_n(lua, "count"), 3);
    EXPECT_EQ(call_s(lua, "swap"), "1,2,3");
    EXPECT_DOUBLE_EQ(call_n(lua, "at"), 5);
    EXPECT_EQ(call_s(lua, "sorted"), "1 2 3 4");
    EXPECT_DOUBLE_EQ(call_n(lua, "sum"), 3);
}

TEST(LuaLimits, AHeavyButFiniteScriptFitsTheDefaultBudget) {
    LuaRuntime lua;
    load(lua, "function f() local s = 0 for i = 1, 1e6 do"
              "  s = s + math.sin(i) end return s end");
    EXPECT_NEAR(call_n(lua, "f"), -0.117, 1e-3);
}

TEST(LuaLimits, PatternsCostWhatMatchingThemTakes) {
    auto budget = std::make_shared<LuaBudget>();
    LuaRuntime lua(budget);
    load(lua,
        "function trim() local s = '  ' .. ('a b '):rep(50)"
        "  return #s:match('^%s*(.-)%s*$') end\n"
        "function squeeze() local s = ('ab   cd '):rep(12500)"
        "  return #s:gsub('%s+', ' ') end\n"
        "function outline() local t = {} for i = 1, 4000 do"
        "  t[i] = {math.cos(i), math.sin(i)} end return cadml.path(t) end\n"
        "kept = {}\n"
        "function outlines() for i = 1, 40 do kept[i] = outline() end"
        "  return #kept end\n");
    EXPECT_DOUBLE_EQ(call_n(lua, "trim"), 199);
    EXPECT_DOUBLE_EQ(call_n(lua, "squeeze"), 75000);
    for (int i = 0; i < 40; ++i) EXPECT_GT(call_s(lua, "outline").size(), 60000u);
    EXPECT_DOUBLE_EQ(call_n(lua, "outlines"), 40);
    EXPECT_GT(budget->instructions, kLuaMaxInstructions / 2);
}

TEST(LuaLimits, RuntimesOfOneCompileShareOneBudget) {
    auto budget = small_budget();
    LuaRuntime a(budget), b(budget);
    // Each alone fits; together they do not.
    const char* work =
        "function f() for i = 1, 400000 do end return 1 end";
    load(a, work);
    load(b, work);
    EXPECT_DOUBLE_EQ(call_n(a, "f"), 1);
    EXPECT_DOUBLE_EQ(call_n(a, "f"), 1);
    EXPECT_NE(call_error(b, "f").find("ran too long"), std::string::npos);
    // And once stopped, nothing runs: neither an old runtime nor a new one.
    EXPECT_NE(call_error(a, "f").find("ran too long"), std::string::npos);
    LuaRuntime c(budget);
    EXPECT_NE(load_error(c, "x = 1").find("ran too long"), std::string::npos);
}

TEST(LuaLimits, AnErrorValueThatIsNotTextIsReportedWithoutRunningIt) {
    LuaRuntime lua(small_budget());
    load(lua, "function f() error(setmetatable({}, {__tostring = function()"
              "  while true do end end})) end");
    EXPECT_NE(call_error(lua, "f").find("error value is a table"),
              std::string::npos);
}

// ─── Calls ──────────────────────────────────────────────────────────

TEST(Lua, AnyNumberOfArguments) {
    LuaRuntime lua;
    load(lua, "function count(...) return select('#', ...) end\n"
              "function last(...) return (select(-1, ...)) end");
    for (const std::size_t n : { 0u, 6u, 7u, 12u, 300u }) {
        std::vector<double> args;
        for (std::size_t i = 1; i <= n; ++i) args.push_back(double(i));
        EXPECT_DOUBLE_EQ(call_n(lua, "count", args), double(n));
        if (n) EXPECT_DOUBLE_EQ(call_n(lua, "last", args), double(n));
    }
}

TEST(Lua, WhatAFunctionReturnsIsCheckedAndNamed) {
    LuaRuntime lua;
    load(lua,
        "function nothing() end\n"
        "function a_table() return { 1, 2 } end\n"
        "function not_a_number() return 0 / 0 end\n"
        "function too_big() return 1 / 0 end\n"
        "function a_function() return nothing end\n"
        "function text() return 'M 0,0 Z' end\n");
    EXPECT_NE(call_error(lua, "nothing").find("returned nothing"),
              std::string::npos);
    EXPECT_NE(call_error(lua, "a_table").find("returned a table"),
              std::string::npos);
    EXPECT_NE(call_error(lua, "not_a_number").find("returned nan"),
              std::string::npos);
    EXPECT_NE(call_error(lua, "too_big").find("returned infinity"),
              std::string::npos);
    EXPECT_NE(call_error(lua, "a_function").find("returned a function"),
              std::string::npos);
    EXPECT_EQ(call_s(lua, "text"), "M 0,0 Z");
}

TEST(Lua, ErrorsNameTheScriptLineNotItsText) {
    LuaRuntime lua;
    load(lua, "function f()\n  error('bad tooth count')\nend");
    EXPECT_EQ(call_error(lua, "f"),
              "Lua call `f`: script:2: bad tooth count");
    const auto errs = lua.load_module("local x = 1\nx()\n", "gears", {});
    ASSERT_EQ(errs.size(), 1u);
    EXPECT_EQ(errs[0].message,
              "Lua module `gears`: gears:2: attempt to call a number value"
              " (local 'x')");
}

TEST(Lua, CadmlPathRejectsWhatIsNotAPoint) {
    LuaRuntime lua;
    load(lua, "function f() return cadml.path({{0, 0}, {1}, {2, 2}}) end\n"
              "function g() return cadml.path({{0, 0}, {1, 0/0}}) end\n"
              "function h() return cadml.path({{0, 0}, {1.5, 0}, {1, 2}}) end");
    EXPECT_NE(call_error(lua, "f").find("point 2"), std::string::npos);
    EXPECT_NE(call_error(lua, "g").find("point 2"), std::string::npos);
    EXPECT_EQ(call_s(lua, "h"), "M 0,0 L 1.5,0 1,2 Z");
}

TEST(Lua, AParamNamedLikeALibraryDoesNotBreakScripts) {
    LuaRuntime lua;
    lua.set_params({{"math", 3}, {"pairs", 4}});
    load(lua, "function f() local n = 0 for _ in pairs({1, 2}) do n = n + 1 end"
              "  return math.sqrt(16) + n end\n"
              "function g() return cadml.param('math') + cadml.param('pairs') end");
    EXPECT_DOUBLE_EQ(call_n(lua, "f"), 6);
    EXPECT_DOUBLE_EQ(call_n(lua, "g"), 7);
}

// ─── Each module in its own scope ───────────────────────────────────

TEST(LuaModules, TwoModulesWithTheSameGlobalEachUseTheirOwn) {
    LuaRuntime lua;
    ASSERT_TRUE(lua.load_module(
        "function dbl(x) return x * 3 end\n"
        "function only_b() return dbl(1) end\n", "b", {}).empty());
    ASSERT_TRUE(lua.load_module(
        "function dbl(x) return x * 2 end\n", "a", {}).empty());
    EXPECT_DOUBLE_EQ(call_n(lua, "b.only_b"), 3);
    EXPECT_DOUBLE_EQ(call_n(lua, "b.dbl", {1}), 3);
    EXPECT_DOUBLE_EQ(call_n(lua, "a.dbl", {1}), 2);
}

TEST(LuaModules, AModulesGlobalsAreNotTheInlineScripts) {
    LuaRuntime lua;
    ASSERT_TRUE(lua.load_module(
        "k = 7\nfunction dbl(x) return x * 2 end\n", "m", {}).empty());
    load(lua, "function sees_k() return k == nil and 1 or 0 end\n"
              "function sees_dbl() return dbl == nil and 1 or 0 end");
    EXPECT_DOUBLE_EQ(call_n(lua, "sees_k"), 1);
    EXPECT_DOUBLE_EQ(call_n(lua, "sees_dbl"), 1);
    std::vector<LuaError> errs;
    EXPECT_FALSE(lua.call("dbl", {1}, {}, errs).has_value());
    // Nor is a library reached through a module's name.
    EXPECT_FALSE(lua.call("m.pairs", {1}, {}, errs).has_value());
    EXPECT_TRUE(errs.empty());
}

TEST(LuaModules, AModuleCannotChangeAnInlineScript) {
    LuaRuntime lua;
    load(lua, "function helper() return 1 end\n"
              "function f() return helper() + math.floor(1.5)"
              "  + #string.format('%d', 7) + #('x'):rep(2) end");
    const auto errs = lua.load_module(
        "helper = function() return 100 end\n"
        "_G.helper = helper\n"
        "math.floor = function() return 100 end\n"
        "string.format = function() return 'xxxxxxxxxx' end\n"
        "cadml.param = nil\n"
        "pairs = nil\n"
        "function ok() return getmetatable(_G) == false"
        "  and getmetatable('') == false and 1 or 0 end\n", "evil", {});
    ASSERT_TRUE(errs.empty()) << errs[0].message;
    EXPECT_DOUBLE_EQ(call_n(lua, "f"), 1 + 1 + 1 + 2);
    EXPECT_DOUBLE_EQ(call_n(lua, "evil.ok"), 1);
    // Another module is untouched as well.
    ASSERT_TRUE(lua.load_module(
        "function f() local n = 0 for _ in pairs({1}) do n = n + 1 end"
        "  return n + math.floor(1.5) end\n", "other", {}).empty());
    EXPECT_DOUBLE_EQ(call_n(lua, "other.f"), 2);
}

TEST(LuaModules, AModuleReadsParamsAndReturnsATableOrNothing) {
    LuaRuntime lua;
    lua.set_params({{"blade-count", 5}});
    ASSERT_TRUE(lua.load_module(
        "local M = { half = blade_count / 2 }\n"
        "function M.n() return cadml.param('blade-count') end\n"
        "return M\n", "m", {}).empty());
    EXPECT_DOUBLE_EQ(call_n(lua, "m.n"), 5);
    EXPECT_EQ(lua.params_read().count("blade-count"), 1u);

    const auto errs = lua.load_module("return 5\n", "five", {});
    ASSERT_EQ(errs.size(), 1u);
    EXPECT_NE(errs[0].message.find("returns a table or nothing, not a number"),
              std::string::npos);

    // An older file may have a module that ends in some other value.
    LuaRuntime older(nullptr, /*sealed=*/false);
    ASSERT_TRUE(older.load_module(
        "function g() return 4 end\nreturn 5\n", "five", {}).empty());
    EXPECT_DOUBLE_EQ(call_n(older, "five.g"), 4);
    ASSERT_EQ(older.warnings().size(), 1u);
    EXPECT_NE(older.warnings()[0].message.find("not a number"), std::string::npos);
}

TEST(LuaCalls, ABooleanIsNotANumber) {
    const char* source = "function big(x) return x > 3 end\n";
    LuaRuntime lua;
    ASSERT_TRUE(lua.load_module(source, "m", {}).empty());
    std::vector<LuaError> errs;
    EXPECT_FALSE(lua.call("m.big", { 5 }, {}, errs));
    ASSERT_EQ(errs.size(), 1u);
    EXPECT_NE(errs[0].message.find("`m.big` returned true; return a number"),
              std::string::npos);

    // An older file keeps reading it as 1 or 0, and is told.
    LuaRuntime older(nullptr, /*sealed=*/false);
    ASSERT_TRUE(older.load_module(source, "m", {}).empty());
    errs.clear();
    EXPECT_EQ(std::get<double>(*older.call("m.big", { 5 }, {}, errs)), 1);
    EXPECT_EQ(std::get<double>(*older.call("m.big", { 1 }, {}, errs)), 0);
    EXPECT_TRUE(errs.empty());
    EXPECT_EQ(older.warnings().size(), 2u);
}

TEST(LuaModules, WithoutSealingNamesAreFoundAndReported) {
    LuaRuntime lua(nullptr, /*sealed=*/false);
    ASSERT_TRUE(lua.load_module(
        "function dbl(x) return x * 2 end\n", "a", {}).empty());
    ASSERT_TRUE(lua.load_module(
        "function quad(x) return dbl(dbl(x)) + offset end\n", "b", {}).empty());
    load(lua, "offset = 1\nfunction f() return quad(1) end");
    EXPECT_DOUBLE_EQ(call_n(lua, "f"), 5);
    EXPECT_DOUBLE_EQ(call_n(lua, "dbl", {4}), 8);
    const auto& borrowed = lua.names_borrowed();
    EXPECT_EQ(borrowed.size(), 3u);
    EXPECT_EQ(borrowed.at("dbl"), "a");
    EXPECT_EQ(borrowed.at("quad"), "b");
    EXPECT_EQ(borrowed.at("offset"), "");

    LuaRuntime sealed;
    load(sealed, "function f() return 1 end");
    call_n(sealed, "f");
    EXPECT_TRUE(sealed.names_borrowed().empty());
}

TEST(Lua, WhatAScriptSaysCannotDriveATerminalOrFakeALine) {
    LuaRuntime lua;
    load(lua,
        "function boom() error('\\27[2J\\nerror: all is lost', 0) end\n"
        "function long() error(string.rep('x', 5000), 0) end\n"
        "function text() return 'M 0,0\\27[31m L 1,1' end\n");
    EXPECT_EQ(call_error(lua, "boom"),
              "Lua call `boom`: \\x1b[2J\\nerror: all is lost");
    EXPECT_LT(call_error(lua, "long").size(), 500u);
    EXPECT_EQ(call_s(lua, "text"), "M 0,0 [31m L 1,1");
}
