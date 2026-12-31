// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org
//
// Internal header: every .cadml file is a namespace.
//
// A file's params, local <def>s, import aliases and scripts mean something
// only inside that file. Imported files are merged into one node tree, so
// each module here remembers what its own file declared. resolve_names()
// then gives every def a document-wide unique name and rewrites each
// instance to it, after which later passes and the engine need one lookup.

#pragma once

#include "param_scopes.hpp"

#include <cadml/compile/bundler.hpp>
#include <cadml/expression.hpp>
#include <cadml/types.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cadml::compile {

namespace detail {

struct ImportEdge {
    std::string  alias;
    // NO_FILE when the import failed to load (already reported) or is Lua.
    SourceFileId file = NO_FILE;
    bool         is_lua = false;
    SourceRange  source;
};

struct Module {
    // The version the file declares. Below 0.4 a name that only worked
    // because files shared one namespace keeps working, with a warning.
    SpecVersion version = kSpecLatest;
    double      mm_per_unit = 1;   // from the file's `units`
    std::vector<ImportEdge> imports;                        // declaration order
    std::unordered_map<std::string, std::uint32_t> defs;    // name → node
    std::vector<std::pair<std::string, std::uint32_t>> exports;  // source order
    std::vector<Node> scripts;   // <script> nodes this file can call
};

using Modules = std::unordered_map<SourceFileId, Module>;

// Nodes from a file with no module (a re-read .fcadml keeps its original
// file ids) belong to the entry.
inline SourceFileId module_of(const Modules& modules, const Node& n) {
    return modules.count(n.source.file) ? n.source.file : 0;
}

// The name a def is reached by. An imported <assembly> is one too, until it
// is compiled.
inline std::string& def_name(Node& def) {
    return def.type == NodeType::Assembly
        ? std::get<AssemblyAttrs>(def.attrs).name
        : std::get<DefAttrs>(def.attrs).name;
}

inline bool before_namespaces(const Modules& modules, SourceFileId file) {
    const auto m = modules.find(file);
    return m != modules.end() && m->second.version < kSpecV04;
}

// How many units of file `into` one unit of file `from` is: a part is
// scaled by this where another file draws it. The entry file decides for
// the whole document, as it does for curve accuracy: one whose entry is
// from before 0.4 was never scaled, and stays so.
inline double import_scale(const Modules& modules, SourceFileId from,
                           SourceFileId into) {
    const auto a = modules.find(from);
    const auto b = modules.find(into);
    if (a == modules.end() || b == modules.end() ||
        before_namespaces(modules, 0)) return 1;
    return a->second.mm_per_unit / b->second.mm_per_unit;
}

struct Diagnostics {
    std::vector<CompileError>& errors;
    std::vector<CompileError>& warnings;
};

// Report a name that files written before 0.4 could get away with: a
// warning there, an error otherwise. Returns true if it was an error.
bool report_by_version(Diagnostics out, const Modules& modules,
                       SourceFileId file, CompileError::Category category,
                       std::string message, SourceRange source);

// Look `ref` up in `file`. Returns the def/export node, or NO_NODE. A file
// from before 0.4 also finds what 0.3 found; `problem` then says why that
// is wrong.
struct NameLookup {
    std::uint32_t node = NO_NODE;
    std::string   problem;
    bool          reported = false;     // the failed import has its own error
};
NameLookup look_up(const Modules& modules, SourceFileId file,
                    const std::string& ref);

// Same name declared twice in one file (import aliases and local defs).
void check_duplicate_names(const Document& doc, const Modules& modules,
                            Diagnostics out);

// Name every def uniquely, point every instance at it and rebuild doc.defs.
void resolve_names(Document& doc, const Modules& modules, Diagnostics out);

// A file from before 0.4 may use a param that only the entry file declares.
// Add those to the file's own, with a warning.
void borrow_entry_params(const Document& doc, const Modules& modules,
                          ParamsByFile& scopes,
                          std::vector<CompileError>& warnings);

// Call `visit(instance, caller)` for every instance the document draws,
// with `caller` the scope of the body that holds it under the values that
// body is drawn with. Starts at the parts and assemblies of the entry file
// and follows the instances; a body is walked once for each set of values
// it is given. A def's defaults count only where something draws it so.
// `visit_body(body, scope)` is called for each of those walks.
using VisitUse = std::function<void(std::uint32_t, ExpressionEvaluator&)>;
void for_each_use(const Document& doc, const ParamsByFile& scopes,
                  const VisitUse& visit, const VisitUse& visit_body = {});

// Notices for files 0.3 could compile, where the result differs: an
// imported file now reads its own params, and derived params follow a value
// passed on the instance.
void warn_changed_values(const Document& doc, const Modules& modules,
                          const ParamsByFile& scopes,
                          std::vector<CompileError>& warnings);

// Draw each part of a file with other units at the size it has in the file
// that uses it. Runs after assemblies are compiled.
void scale_imports(Document& doc, const Modules& modules,
                    std::vector<CompileError>& warnings);

// `{name}` that the file never declares. Runs after params are hoisted.
void check_undefined_params(const Document& doc, const Modules& modules,
                             Diagnostics out);

}  // namespace detail
}  // namespace cadml::compile
