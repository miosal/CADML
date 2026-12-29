// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#pragma once

#include "namespaces.hpp"
#include "param_scopes.hpp"

#include <cadml/compile/bundler.hpp>
#include <cadml/lua.hpp>
#include <cadml/types.hpp>

#include <memory>
#include <unordered_map>
#include <vector>

namespace cadml::compile::detail {

// A call that could not be made. The version of the file it is written in
// decides whether that is an error.
struct CallFailure {
    CompileError error;
    bool         unknown = false;   // no such function in the file's scripts
};

// The scripts of a document, one runtime per file. Runtimes are kept, so a
// file's scripts load once however often its expressions are looked at, and
// all of them share one budget.
//
// Compiled output holds the result of every call; its scripts are kept to
// show where values came from and are not run again.
class Scripts {
public:
    Scripts(Document& doc, ParamsByFile& scopes, const Modules& modules);
    ~Scripts();

    // Load the scripts of every file not loaded yet, and write the result of
    // each param default that calls one in its place in `scopes`.
    void load(std::vector<CompileError>& errors,
              std::vector<CallFailure>& failures);

    // Replace every `{...}` in the document that calls a script function by
    // what it returns.
    void call(std::vector<CompileError>& errors,
              std::vector<CallFailure>& failures);

    // Load `file` again at its next use.
    void forget(SourceFileId file);

    // What files from before 0.4 rely on and is an error from there on,
    // such as a module's globals being everyone's.
    void warn(std::vector<CompileError>& warnings) const;

private:
    struct FileRuntime;
    FileRuntime& runtime_for(SourceFileId file,
                             std::vector<CompileError>& errors,
                             std::vector<CallFailure>& failures);

    Document&                  doc_;
    ParamsByFile&              scopes_;
    const Modules&             modules_;
    std::shared_ptr<LuaBudget> budget_;
    std::unordered_map<SourceFileId, std::unique_ptr<FileRuntime>> runtimes_;
};

}  // namespace cadml::compile::detail
