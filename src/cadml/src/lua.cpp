// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/lua.hpp>

#include <cadml/text.hpp>

#include <lua.hpp>

extern "C" {
#include <metered_lua.h>
}

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>

namespace cadml {

namespace {

// ─── Limits ───────────────────────────────────────────────────────────
//
// A script is stopped by counting, never by a clock: VM instructions, the
// loops one of them can start (see metered_lua.c), and bytes allocated.

constexpr const char* kRanTooLong =
    "scripts ran too long (the instruction limit for one compile)";
constexpr const char* kTooMuchMemory =
    "scripts used too much memory at once";
constexpr const char* kTooMuchAllocation =
    "scripts allocated too much memory in total";

constexpr int kHookInterval = 250;

void* allocate(void* ud, void* ptr, std::size_t osize, std::size_t nsize) {
    auto& budget = *static_cast<LuaBudget*>(ud);
    if (ptr == nullptr) osize = 0;        // Lua passes a type tag here
    if (nsize == 0) {
        std::free(ptr);
        budget.live -= osize;
        return nullptr;
    }
    if (nsize > osize) {
        const std::size_t grow = nsize - osize;
        if (!budget.exhausted) {
            if (grow > budget.allocation) {
                budget.exhausted = kTooMuchAllocation;
            } else if (budget.live > budget.live_limit ||
                       grow > budget.live_limit - budget.live) {
                budget.exhausted = kTooMuchMemory;
            }
        }
        // Lua raises an error for this. No script recovers from it, since
        // every later request is refused too.
        if (budget.exhausted) return nullptr;
        budget.allocation -= grow;
    }
    void* moved = std::realloc(ptr, nsize);
    if (moved) budget.live = budget.live - osize + nsize;
    return moved;
}

LuaBudget& budget_of(lua_State* L) {
    void* ud = nullptr;
    lua_getallocf(L, &ud);
    return *static_cast<LuaBudget*>(ud);
}

void on_count(lua_State* L, lua_Debug*) {
    auto& budget = budget_of(L);
    if (!budget.exhausted && (budget.instructions -= kHookInterval) <= 0) {
        budget.exhausted = kRanTooLong;
    }
    if (!budget.exhausted) return;
    // From here every instruction raises, so that neither pcall nor a
    // retry loop keeps the script alive.
    lua_sethook(L, on_count, LUA_MASKCOUNT, 1);
    luaL_error(L, "%s", budget.exhausted);
}

// ─── The same output on every run ─────────────────────────────────────
//
// Lua seeds its string hashes from a constant here (see the build), so a
// table of numbers and text is always walked in the same order. What is
// left is the address of a table or function: it must not be printed, and
// it must not decide an order.

bool has_address(lua_State* L, int index) {
    switch (lua_type(L, index)) {
        case LUA_TTABLE: case LUA_TFUNCTION: case LUA_TUSERDATA:
        case LUA_TTHREAD: case LUA_TLIGHTUSERDATA:
            return true;
        default:
            return false;
    }
}

// next(table [, key]). Upvalue: the library's next.
int ordered_next(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_settop(L, 2);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_pushvalue(L, 1);
    lua_pushvalue(L, 2);
    lua_call(L, 2, 2);                          // key at 3, value at 4
    if (has_address(L, 3)) {
        return luaL_error(L, "a key of this table is a %s, and the order of"
                             " such keys differs from run to run; keep them"
                             " in a list, or use numbers or text as keys",
                          luaL_typename(L, 3));
    }
    return 2;
}

// pairs(table). Upvalues: the library's pairs, ordered_next.
int ordered_pairs(lua_State* L) {
    luaL_checkany(L, 1);
    if (luaL_getmetafield(L, 1, "__pairs") != LUA_TNIL) {
        lua_settop(L, 1);
        lua_pushvalue(L, lua_upvalueindex(1));
        lua_insert(L, 1);
        lua_call(L, 1, 3);
        return 3;
    }
    lua_pushvalue(L, lua_upvalueindex(2));
    lua_pushvalue(L, 1);
    lua_pushnil(L);
    return 3;
}

// tostring(value). Upvalue: the library's tostring.
int plain_tostring(lua_State* L) {
    luaL_checkany(L, 1);
    if (has_address(L, 1) && luaL_getmetafield(L, 1, "__tostring") == LUA_TNIL) {
        lua_pushstring(L, luaL_typename(L, 1));
        return 1;
    }
    lua_settop(L, 1);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, 1, 1);
    return 1;
}

// string.format(format, ...). Upvalue: the library's format.
int plain_format(lua_State* L) {
    std::size_t size = 0;
    const char* format = luaL_checklstring(L, 1, &size);
    for (std::size_t i = 0; i + 1 < size; ++i) {
        if (format[i] != '%') continue;
        std::size_t spec = i + 1;
        while (spec < size && std::strchr("-+ #0123456789.", format[spec])) ++spec;
        if (spec < size && format[spec] == 'p') {
            return luaL_error(L, "string.format: `%%p` prints an address,"
                                 " which differs from run to run");
        }
        i = spec;
    }
    for (int arg = 2; arg <= lua_gettop(L); ++arg) {
        if (!has_address(L, arg)) continue;
        if (luaL_getmetafield(L, arg, "__tostring") == LUA_TNIL) {
            return luaL_error(L, "string.format: argument %d is a %s; format"
                                 " numbers and text", arg - 1,
                              luaL_typename(L, arg));
        }
        lua_pop(L, 1);
    }
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
    return lua_gettop(L);
}

// ─── Replaced base functions ──────────────────────────────────────────

int do_nothing(lua_State*) { return 0; }

// A message handler runs where the instruction count cannot stop it.
int no_xpcall(lua_State* L) {
    return luaL_error(L, "xpcall is not available to scripts; use pcall");
}

// Upvalue: the library's setmetatable. Finalizers, too, run where the
// instruction count cannot stop them.
int set_metatable(lua_State* L) {
    if (lua_istable(L, 2)) {
        lua_pushliteral(L, "__gc");
        lua_rawget(L, 2);
        if (!lua_isnil(L, -1)) {
            return luaL_error(L, "setmetatable: `__gc` is not available to"
                                 " scripts");
        }
        lua_pop(L, 1);
    }
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
    return lua_gettop(L);
}

// ─── The runtime ──────────────────────────────────────────────────────

std::string kebab_to_snake(std::string_view in) {
    std::string out(in);
    std::replace(out.begin(), out.end(), '-', '_');
    return out;
}

struct ChunkJob {
    std::string_view source;
    std::string_view alias;      // empty: an inline script
};

struct Runtime {
    std::shared_ptr<LuaBudget> budget;      // outlives the state it meters
    bool       sealed = true;
    lua_State* L = nullptr;

    // Registry references. Inline scripts share one environment; each
    // module has its own, kept in load order in the array `module_envs`.
    int inline_env  = LUA_NOREF;
    int module_envs = LUA_NOREF;
    std::vector<std::string> module_aliases;    // parallel to module_envs

    std::unordered_map<std::string, double>      params;
    std::unordered_map<std::string, std::string> snake_to_param;
    std::unordered_set<std::string>              params_read;
    std::map<std::string, std::string>           borrowed;
    std::vector<LuaError>                        warnings;
    std::string                                  odd_return;  // of a module

    Runtime(std::shared_ptr<LuaBudget> shared, bool sealed_modules);
    ~Runtime() { if (L) lua_close(L); }

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    const double* read(const std::string& name) {
        const auto it = params.find(name);
        if (it == params.end()) return nullptr;
        params_read.insert(name);
        return &it->second;
    }

    // A param by its CADML name or its Lua spelling.
    const double* param(std::string_view name) {
        if (const double* v = read(std::string(name))) return v;
        std::string kebab(name);
        std::replace(kebab.begin(), kebab.end(), '_', '-');
        return read(kebab);
    }

    const double* param_by_snake_name(std::string_view name) {
        const auto it = snake_to_param.find(std::string(name));
        return it == snake_to_param.end() ? nullptr : read(it->second);
    }

    bool run(lua_CFunction fn, void* job, int results, std::string& error);
    bool load(ChunkJob& job, SourceRange source, std::string& error);
};

Runtime& runtime_of(lua_State* L) {
    return **static_cast<Runtime**>(lua_getextraspace(L));
}

// `__index` of the shared globals: params, by their Lua spelling.
int param_by_name(lua_State* L) {
    if (lua_type(L, 2) != LUA_TSTRING) return 0;
    std::size_t size = 0;
    const char* key = lua_tolstring(L, 2, &size);
    const double* value = runtime_of(L).param_by_snake_name({ key, size });
    if (!value) return 0;
    lua_pushnumber(L, *value);
    return 1;
}

int cadml_param(lua_State* L) {
    std::size_t size = 0;
    const char* name = luaL_checklstring(L, 1, &size);
    const double* value = runtime_of(L).param({ name, size });
    // Never a silent zero: that gives wrong geometry that is hard to find.
    if (!value) return luaL_error(L, "cadml.param: unknown param `%s`", name);
    lua_pushnumber(L, *value);
    return 1;
}

int push_text(lua_State* L) {
    const auto& text = *static_cast<const std::string*>(lua_touserdata(L, 1));
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

// The shortest text that reads back as `value`.
std::string exact_text(double value) {
    std::string text;
    for (int digits = 15; digits <= 17; ++digits) {
        text = format_double_canonical(value, digits);
        if (parse_double_strict(text) == value) break;
    }
    return text;
}

// SVG path data through the points of the table at 1. Returns the index of
// the first entry that is not a pair of finite numbers, or 0. Reads with
// raw access only, so that nothing here can raise while `out` is alive.
lua_Integer path_through(lua_State* L, std::string& out) {
    const auto count = static_cast<lua_Integer>(lua_rawlen(L, 1));
    for (lua_Integer i = 1; i <= count; ++i) {
        double xy[2] = { 0, 0 };
        bool ok = lua_rawgeti(L, 1, i) == LUA_TTABLE;
        for (int k = 0; ok && k < 2; ++k) {
            ok = lua_rawgeti(L, -1, k + 1) == LUA_TNUMBER;
            xy[k] = lua_tonumber(L, -1);
            ok = ok && std::isfinite(xy[k]);
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
        if (!ok) return i;
        out += i == 1 ? "M " : i == 2 ? " L " : " ";
        out += exact_text(xy[0]);
        out += ',';
        out += exact_text(xy[1]);
    }
    out += " Z";
    return 0;
}

int cadml_path(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_Integer bad = 0;
    int status = LUA_OK;
    {
        std::string text;
        bad = path_through(L, text);
        if (!bad) {
            lua_pushcfunction(L, push_text);
            lua_pushlightuserdata(L, &text);
            status = lua_pcall(L, 1, 1, 0);
        }
    }
    if (bad) {
        return luaL_error(L, "cadml.path: point %I is not a pair of numbers"
                             " {x, y}", static_cast<LUAI_UACINT>(bad));
    }
    return status == LUA_OK ? 1 : lua_error(L);
}

// `__index` of every environment of a runtime that is not sealed: the
// shared globals, then the inline scripts, then each module in load order.
int find_anywhere(lua_State* L) {
    auto& rt = runtime_of(L);
    lua_pushglobaltable(L);
    lua_pushvalue(L, 2);
    lua_gettable(L, -2);
    if (!lua_isnil(L, -1)) return 1;

    // The table on top is one more place to look.
    const auto found_in = [&](std::string_view alias) {
        if (lua_rawequal(L, 1, -1)) return false;   // where the search began
        lua_pushvalue(L, 2);
        if (lua_rawget(L, -2) == LUA_TNIL) return false;
        if (lua_type(L, 2) == LUA_TSTRING) {
            rt.borrowed.emplace(lua_tostring(L, 2), alias);
        }
        return true;
    };
    lua_settop(L, 2);
    lua_rawgeti(L, LUA_REGISTRYINDEX, rt.inline_env);
    if (found_in("")) return 1;
    lua_settop(L, 2);
    lua_rawgeti(L, LUA_REGISTRYINDEX, rt.module_envs);
    for (std::size_t i = 0; i < rt.module_aliases.size(); ++i) {
        lua_rawgeti(L, 3, static_cast<lua_Integer>(i + 1));
        if (found_in(rt.module_aliases[i])) return 1;
        lua_settop(L, 3);
    }
    return 0;
}

constexpr const char* kLibraries[] = { "math", "string", "table", "cadml" };

// Push a new environment: globals of its own and its own copy of each
// library, so that nothing a script assigns is seen outside it. Names it
// does not define are read from the shared globals.
void push_environment(lua_State* L, const Runtime& rt) {
    lua_newtable(L);
    const int env = lua_gettop(L);
    for (const char* library : kLibraries) {
        lua_getglobal(L, library);
        lua_newtable(L);
        lua_pushnil(L);
        while (lua_next(L, -3)) {
            lua_pushvalue(L, -2);
            lua_insert(L, -2);
            lua_rawset(L, -4);
        }
        lua_setfield(L, env, library);
        lua_pop(L, 1);
    }
    lua_pushvalue(L, env);
    lua_setfield(L, env, "_G");

    lua_createtable(L, 0, 2);
    if (rt.sealed) lua_pushglobaltable(L);
    else           lua_pushcfunction(L, find_anywhere);
    lua_setfield(L, -2, "__index");
    lua_pushboolean(L, 0);      // scripts can neither read nor replace it
    lua_setfield(L, -2, "__metatable");
    lua_setmetatable(L, env);
}

// Run `source` as the module named by the string at stack index `alias`,
// and bind that name, for the inline scripts, to what the module exports.
void run_module(lua_State* L, int alias, const char* source, std::size_t size) {
    auto& rt = runtime_of(L);
    lua_pushfstring(L, "=%s", lua_tostring(L, alias));
    if (luaL_loadbufferx(L, source, size, lua_tostring(L, -1), "t") != LUA_OK) {
        lua_error(L);
    }
    push_environment(L, rt);
    const int env = lua_gettop(L);
    lua_pushvalue(L, env);
    if (!lua_setupvalue(L, env - 1, 1)) lua_pop(L, 1);
    lua_pushvalue(L, env - 1);
    lua_call(L, 0, 1);
    if (!lua_istable(L, -1)) {
        if (!lua_isnil(L, -1)) {
            constexpr const char* kProblem =
                "a module returns a table or nothing, not a ";
            if (rt.sealed) {
                luaL_error(L, "%s%s", kProblem, luaL_typename(L, -1));
            }
            rt.odd_return = std::string(kProblem) + luaL_typename(L, -1);
        }
        lua_pop(L, 1);
        lua_pushvalue(L, env);          // no table returned: its globals
    }
    lua_rawgeti(L, LUA_REGISTRYINDEX, rt.inline_env);
    lua_pushvalue(L, alias);
    lua_pushvalue(L, -3);
    lua_rawset(L, -3);

    lua_rawgeti(L, LUA_REGISTRYINDEX, rt.module_envs);
    lua_pushvalue(L, env);
    lua_rawseti(L, -2, static_cast<lua_Integer>(rt.module_aliases.size() + 1));
    rt.module_aliases.emplace_back(lua_tostring(L, alias));
}

// Runs once, protected, on a new state.
int set_up(lua_State* L) {
    auto& rt = runtime_of(L);
    luaL_requiref(L, LUA_GNAME, luaopen_base, 1);
    luaL_requiref(L, LUA_MATHLIBNAME, luaopen_math, 1);
    luaL_requiref(L, LUA_STRLIBNAME, luaopen_string, 1);
    luaL_requiref(L, LUA_TABLIBNAME, luaopen_table, 1);
    lua_settop(L, 0);

    // No way to load code, and nothing that reaches outside the state. The
    // raw accessors would get around the tracking of param reads.
    for (const char* name : { "dofile", "loadfile", "load", "require",
                              "collectgarbage", "rawget", "rawset",
                              "rawequal" }) {
        lua_pushnil(L);
        lua_setglobal(L, name);
    }
    // `print` and `warn` write to the host's stdout and stderr, which
    // carry the compiled document or a tool protocol. They stay callable,
    // so existing scripts load, but do nothing.
    lua_pushcfunction(L, do_nothing);
    lua_setglobal(L, "print");
    lua_pushcfunction(L, do_nothing);
    lua_setglobal(L, "warn");
    lua_pushcfunction(L, no_xpcall);
    lua_setglobal(L, "xpcall");
    lua_getglobal(L, "setmetatable");
    lua_pushcclosure(L, set_metatable, 1);
    lua_setglobal(L, "setmetatable");

    // See "The same output on every run".
    lua_getglobal(L, "next");
    lua_pushcclosure(L, ordered_next, 1);
    lua_pushvalue(L, -1);
    lua_setglobal(L, "next");
    lua_getglobal(L, "pairs");
    lua_insert(L, -2);
    lua_pushcclosure(L, ordered_pairs, 2);
    lua_setglobal(L, "pairs");
    lua_getglobal(L, "tostring");
    lua_pushcclosure(L, plain_tostring, 1);
    lua_setglobal(L, "tostring");
    lua_getglobal(L, "string");
    lua_getfield(L, -1, "format");
    lua_pushcclosure(L, plain_format, 1);
    lua_setfield(L, -2, "format");
    lua_pop(L, 1);

    // Bytecode is of no use without `load`; removed so that it stays so.
    lua_getglobal(L, "string");
    lua_pushnil(L);
    lua_setfield(L, -2, "dump");
    // ("x"):rep() reaches the string library through this metatable.
    lua_pushliteral(L, "");
    lua_getmetatable(L, -1);
    lua_pushboolean(L, 0);
    lua_setfield(L, -2, "__metatable");
    lua_settop(L, 0);

    // A fixed seed keeps compiles reproducible. Changing it changes the
    // output of every file that uses math.random().
    lua_getglobal(L, "math");
    lua_getfield(L, -1, "randomseed");
    lua_pushinteger(L, 0x12345678);
    lua_pushinteger(L, 0xCADD1E12);
    lua_call(L, 2, 0);
    lua_settop(L, 0);

    lua_createtable(L, 0, 2);
    lua_pushcfunction(L, cadml_param);
    lua_setfield(L, -2, "param");
    lua_pushcfunction(L, cadml_path);
    lua_setfield(L, -2, "path");
    lua_setglobal(L, "cadml");

    // Params are read through here rather than stored as globals, so that
    // reads can be tracked.
    lua_pushglobaltable(L);
    lua_createtable(L, 0, 2);
    lua_pushcfunction(L, param_by_name);
    lua_setfield(L, -2, "__index");
    lua_pushboolean(L, 0);
    lua_setfield(L, -2, "__metatable");
    lua_setmetatable(L, -2);
    lua_settop(L, 0);

    lua_newtable(L);
    rt.module_envs = luaL_ref(L, LUA_REGISTRYINDEX);
    push_environment(L, rt);
    rt.inline_env = luaL_ref(L, LUA_REGISTRYINDEX);

    lua_sethook(L, on_count, LUA_MASKCOUNT, kHookInterval);
    return 0;
}

Runtime::Runtime(std::shared_ptr<LuaBudget> shared, bool sealed_modules)
    : budget(shared ? std::move(shared) : std::make_shared<LuaBudget>()),
      sealed(sealed_modules) {
    L = lua_newstate(allocate, budget.get());
    if (L) {
        *static_cast<Runtime**>(lua_getextraspace(L)) = this;
        lua_pushcfunction(L, set_up);
        if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
            lua_close(L);
            L = nullptr;
        }
    }
    // Only other runtimes' use of a shared budget leaves no room for this.
    if (!L && !budget->exhausted) budget->exhausted = kTooMuchMemory;
}

// Run `fn(job)` protected, leaving `results` values on an otherwise empty
// stack. Returns false, with the reason in `error`, if it raised.
bool Runtime::run(lua_CFunction fn, void* job, int results, std::string& error) {
    if (budget->exhausted) {
        error = budget->exhausted;
        return false;
    }
    lua_settop(L, 0);
    lua_pushcfunction(L, fn);
    lua_pushlightuserdata(L, job);
    cadml_lua_meter(L, &budget->instructions);
    const int status = lua_pcall(L, 1, results, 0);
    cadml_lua_meter(nullptr, nullptr);
    if (budget->instructions <= 0 && !budget->exhausted) {
        budget->exhausted = kRanTooLong;
    }
    if (status == LUA_OK && !budget->exhausted) return true;
    // An error value can be anything, and turning one into text could run
    // the script again (`__tostring`).
    if (budget->exhausted) {
        error = budget->exhausted;
    } else if (lua_type(L, -1) == LUA_TSTRING) {
        std::size_t size = 0;
        const char* text = lua_tolstring(L, -1, &size);
        // A script chooses this text; show it as one short, plain line.
        constexpr std::size_t kMost = 400;
        error = printable(std::string_view(text, std::min(size, kMost)));
        if (size > kMost) error += "...";
    } else {
        error = std::string("the error value is a ") + luaL_typename(L, -1) +
                ", not a message";
    }
    lua_settop(L, 0);
    return false;
}

int run_chunk(lua_State* L) {
    const auto& job = *static_cast<const ChunkJob*>(lua_touserdata(L, 1));
    if (!job.alias.empty()) {
        lua_pushlstring(L, job.alias.data(), job.alias.size());
        run_module(L, 2, job.source.data(), job.source.size());
        return 0;
    }
    if (luaL_loadbufferx(L, job.source.data(), job.source.size(), "=script",
                         "t") != LUA_OK) {
        return lua_error(L);
    }
    lua_rawgeti(L, LUA_REGISTRYINDEX, runtime_of(L).inline_env);
    if (!lua_setupvalue(L, -2, 1)) lua_pop(L, 1);
    lua_call(L, 0, 0);
    return 0;
}

bool Runtime::load(ChunkJob& job, SourceRange source, std::string& error) {
    odd_return.clear();
    if (!run(run_chunk, &job, 0, error)) return false;
    if (!odd_return.empty()) {
        warnings.push_back({ "Lua module `" + std::string(job.alias) + "`: " +
                             odd_return + "; its globals are used", source });
    }
    return true;
}

// Push the function `name` ("f", "module.f", "math.max"), or return false.
bool push_function(lua_State* L, std::string_view name) {
    lua_rawgeti(L, LUA_REGISTRYINDEX, runtime_of(L).inline_env);
    for (bool first = true;; first = false) {
        const auto dot  = name.find('.');
        const auto part = name.substr(0, dot);
        lua_pushlstring(L, part.data(), part.size());
        // Past the first name, only what that table itself holds.
        if (first) lua_gettable(L, -2);
        else       lua_rawget(L, -2);
        lua_remove(L, -2);
        if (dot == std::string_view::npos) break;
        if (!lua_istable(L, -1)) return false;
        name.remove_prefix(dot + 1);
    }
    return lua_isfunction(L, -1);
}

struct CallJob {
    std::string_view           name;
    const std::vector<double>* args;
    bool                       found = false;
};

int run_call(lua_State* L) {
    auto& job = *static_cast<CallJob*>(lua_touserdata(L, 1));
    if (!push_function(L, job.name)) return 0;
    job.found = true;
    const auto count = static_cast<int>(job.args->size());
    luaL_checkstack(L, count, "too many arguments");
    for (const double arg : *job.args) lua_pushnumber(L, arg);
    lua_call(L, count, 1);
    return 1;
}

}  // namespace

struct LuaRuntime::Impl {
    Runtime rt;
    Impl(std::shared_ptr<LuaBudget> budget, bool sealed)
        : rt(std::move(budget), sealed) {}
};

LuaRuntime::LuaRuntime(std::shared_ptr<LuaBudget> budget, bool sealed)
    : impl_(std::make_unique<Impl>(std::move(budget), sealed)) {}
LuaRuntime::~LuaRuntime() = default;

void LuaRuntime::set_params(
    const std::unordered_map<std::string, double>& params)
{
    auto& rt = impl_->rt;
    rt.params = params;
    rt.snake_to_param.clear();
    for (const auto& [name, value] : params) {
        rt.snake_to_param.emplace(kebab_to_snake(name), name);
    }
}

const std::unordered_set<std::string>& LuaRuntime::params_read() const {
    return impl_->rt.params_read;
}

const std::map<std::string, std::string>& LuaRuntime::names_borrowed() const {
    return impl_->rt.borrowed;
}

const std::vector<LuaError>& LuaRuntime::warnings() const {
    return impl_->rt.warnings;
}

std::vector<LuaError> LuaRuntime::load_inline_scripts(const Document& doc) {
    std::vector<LuaError> errors;
    for (const auto& node : doc.nodes) {
        if (node.type != NodeType::Script) continue;
        const auto& attrs = std::get<ScriptAttrs>(node.attrs);
        if (attrs.lang != "lua") {
            errors.push_back({
                "unsupported script language: " + attrs.lang, node.source });
            continue;
        }
        ChunkJob job{ attrs.source, attrs.module };
        std::string error;
        if (impl_->rt.load(job, node.source, error)) continue;
        errors.push_back({ "Lua error: " + error, node.source });
        if (impl_->rt.budget->exhausted) break;
    }
    return errors;
}

std::vector<LuaError> LuaRuntime::load_module(
    std::string_view source,
    std::string_view alias,
    SourceRange source_range)
{
    ChunkJob job{ source, alias };
    std::string error;
    if (alias.empty()) {
        error = "a module needs a name";
    } else if (impl_->rt.load(job, source_range, error)) {
        return {};
    }
    return { { "Lua module `" + std::string(alias) + "`: " + error,
               source_range } };
}

std::optional<LuaValue> LuaRuntime::call(
    std::string_view name,
    const std::vector<double>& args,
    SourceRange source,
    std::vector<LuaError>& errors_out)
{
    auto& rt = impl_->rt;
    CallJob job{ name, &args };
    std::string error;
    if (!rt.run(run_call, &job, 1, error)) {
        errors_out.push_back({
            "Lua call `" + std::string(name) + "`: " + error, source });
        return std::nullopt;
    }
    if (!job.found) return std::nullopt;

    const auto problem = [&](const std::string& what) {
        return LuaError{ "Lua function `" + std::string(name) + "` returned " +
                         what, source };
    };
    const auto returned = [&](const std::string& what) {
        errors_out.push_back(problem(what));
        return std::nullopt;
    };
    lua_State* L = rt.L;
    switch (lua_type(L, -1)) {
        case LUA_TNUMBER: {
            const double value = lua_tonumber(L, -1);
            if (std::isnan(value)) {
                return returned("nan, as 0/0 or math.sqrt(-1) do; check what"
                                " it is given");
            }
            if (std::isinf(value)) {
                return returned("infinity, as 1/0 or an overflow do; check"
                                " what it is given");
            }
            return value;
        }
        case LUA_TBOOLEAN: {
            const bool value = lua_toboolean(L, -1);
            const std::string what = std::string(value ? "true" : "false") +
                "; return a number, as in `x > 3 and 1 or 0`";
            if (rt.sealed) return returned(what);
            rt.warnings.push_back(problem(what));
            return value ? 1.0 : 0.0;
        }
        case LUA_TSTRING: {
            std::size_t size = 0;
            const char* text = lua_tolstring(L, -1, &size);
            return without_control_characters(std::string_view(text, size));
        }
        case LUA_TNIL:
            return returned("nothing; end it with `return` and a number or"
                            " text");
        case LUA_TTABLE:
            return returned("a table; return one number, or the text of a"
                            " path made with cadml.path(points)");
        default:
            return returned(std::string("a ") + luaL_typename(L, -1) +
                            "; return a number or text");
    }
}

}  // namespace cadml
