// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#pragma once

#include <cadml/constants.hpp>
#include <cadml/types.hpp>

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

namespace cadml {

// Diagnostic from Lua loading or execution.
struct LuaError {
    std::string message;
    SourceRange source;   // the script, the import or the call it is about
};

// What scripts may still use. Every runtime of one compile is given the
// same budget, so more files or more calls do not buy more of anything.
struct LuaBudget {
    // VM instructions, plus the turns of loops inside Lua's own code
    // (pattern matching, table.sort, comparing long texts, ...).
    std::int64_t  instructions = kLuaMaxInstructions;
    // Bytes that may still be allocated, counting freed ones: this is what
    // stops library calls that only copy memory.
    std::uint64_t allocation   = kLuaMaxAllocatedBytes;
    std::size_t   live_limit   = kLuaMaxLiveBytes;
    std::size_t   live         = 0;

    // Why scripts were stopped. Once set, nothing runs again.
    const char*   exhausted    = nullptr;
};

// What a script function gave back: a number, or text such as path data.
using LuaValue = std::variant<double, std::string>;

// One file's scripts: its inline <script> elements share one set of
// globals, and each imported module has its own. Sandboxed and metered.
class LuaRuntime {
public:
    // `sealed` is the rule from 0.4. Without it a name that is not found
    // falls back to the inline scripts and then to each module, as files
    // written for earlier versions expect; see names_borrowed().
    explicit LuaRuntime(std::shared_ptr<LuaBudget> budget = nullptr,
                        bool sealed = true);
    ~LuaRuntime();

    LuaRuntime(const LuaRuntime&) = delete;
    LuaRuntime& operator=(const LuaRuntime&) = delete;

    // Bind CADML params into Lua scope. Names are auto-translated from
    // kebab-case to snake_case at the boundary. A script global or library
    // of the same name wins; cadml.param() always reads the param.
    void set_params(const std::unordered_map<std::string, double>& params);

    // Names of the params that scripts have read so far, by bare name or
    // through cadml.param(), while loading or in a call.
    const std::unordered_set<std::string>& params_read() const;

    // Without `sealed`: each name that was found outside the scope that
    // used it, with where it was found (a module's alias, or "" for the
    // inline scripts).
    const std::map<std::string, std::string>& names_borrowed() const;

    // Without `sealed`: what was accepted so far and is an error with it.
    const std::vector<LuaError>& warnings() const;

    // Run the <script lang="lua"> elements of `doc`, in order, in the
    // scope inline scripts share. Their top-level functions can then be
    // called by bare name.
    std::vector<LuaError> load_inline_scripts(const Document& doc);

    // Run a Lua file in a scope of its own and bind `alias` to the table it
    // returns, or to its globals if it returns nothing.
    std::vector<LuaError> load_module(std::string_view source,
                                       std::string_view alias,
                                       SourceRange source_range);

    // Call a function by name: one from an inline script ("naca"), a
    // module's ("airfoils.naca") or a library's ("math.max").
    //
    // `source` is where the call stands. Without `sealed`, true and false
    // are read as 1 and 0.
    //
    // Returns nullopt with nothing added to `errors_out` if there is no
    // such function, and with an error if the call failed or returned
    // something other than a finite number or text.
    std::optional<LuaValue> call(
        std::string_view name,
        const std::vector<double>& args,
        SourceRange source,
        std::vector<LuaError>& errors_out);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace cadml
