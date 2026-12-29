// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/compile/bundler.hpp>

#include <cadml/base64.hpp>
#include <cadml/expression.hpp>
#include <cadml/parser.hpp>
#include <cadml/selector.hpp>
#include <cadml/serializer.hpp>
#include <cadml/sha256.hpp>

#include "assembly_compiler.hpp"
#include "lua_string_eval.hpp"
#include "namespaces.hpp"
#include "param_scopes.hpp"
#include "source_provider.hpp"
#include "specialise.hpp"
#include "unrollers.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iomanip>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <utility>
#include <vector>

namespace cadml::compile {

namespace fs = std::filesystem;

namespace {

// A diagnostic of the parser, as the compiler reports it.
CompileError from_parser(const ParseError& e) {
    CompileError ce;
    switch (e.category) {
        case ParseError::Vocabulary: ce.category = CompileError::Vocabulary; break;
        case ParseError::Schema:     ce.category = CompileError::Schema;     break;
        case ParseError::Validation: ce.category = CompileError::Validation; break;
        case ParseError::Expression: ce.category = CompileError::Schema;     break;
        case ParseError::Parse:      ce.category = CompileError::Parse;      break;
    }
    ce.message = e.message;
    ce.source  = e.source;
    return ce;
}

// ─── Source-file hashing (spec §10.4) ────────────────────────────────
//
// SHA-256 of the raw source bytes (UTF-8, post-BOM-stripping but
// pre-LF-normalisation per the parser convention). Output is the
// 64-char lowercase hex form.
std::string content_hash(std::string_view content) {
    // Per spec §10.4: hash is over the bytes AFTER the BOM (so files
    // with and without a BOM that are otherwise identical produce the
    // same hash, which the parser treats as equivalent). Without this
    // a BOM-prefixed save round-trip would invalidate every cached
    // source-map.
    if (content.size() >= 3 &&
        static_cast<unsigned char>(content[0]) == 0xEF &&
        static_cast<unsigned char>(content[1]) == 0xBB &&
        static_cast<unsigned char>(content[2]) == 0xBF) {
        content.remove_prefix(3);
    }
    return sha256_hex(content);
}

// Read an entry .cadml file with the same size cap the bundler applies
// to imports. Returns nullopt on missing/short-read; sets *too_large to
// true (when supplied) if the file exists but exceeds kMaxSourceBytes.
std::optional<std::string> read_file_to_string(const fs::path& path,
                                                 bool* too_large = nullptr) {
    if (too_large) *too_large = false;
    std::error_code ec;
    const auto sz = fs::file_size(path, ec);
    if (ec) return std::nullopt;
    if (sz > cadml::kMaxSourceBytes) {
        if (too_large) *too_large = true;
        return std::nullopt;
    }
    std::ifstream f(path, std::ios::binary);
    if (!f) return std::nullopt;
    std::string out(sz, '\0');
    f.read(out.data(), static_cast<std::streamsize>(sz));
    if (f.gcount() != static_cast<std::streamsize>(sz)) return std::nullopt;
    return out;
}

// ─── Import-path → key resolution (pure string; no filesystem) ───────
//
// Import resolution produces a normalized, root-relative lookup KEY that
// a SourceProvider (source_provider.hpp) maps to bytes. This is pure
// string math — the provider, not the resolver, decides whether/where a
// key resolves to actual content. Per spec §3.4:
//   * `ctl/...`        → relative to the project root (key as-is)
//   * `./...` `../...` → relative to the importing file's directory
//   * bare path        → relative to the importing file's directory
//
// `importing_dir_key` is the directory part of the importing file's key
// ("" for a file at the root). The result is normalized so that, e.g.,
// `../shared/x` from "sub/a.cadml" and `shared/x` from the root both
// collapse to the same key "shared/x" — which is what makes diamond-
// import detection and the SourceFileId cache work.
std::string resolve_import_key(std::string_view raw_path,
                                std::string_view importing_dir_key) {
    const bool is_ctl =
        raw_path.size() >= 4 && raw_path.compare(0, 4, "ctl/") == 0;
    std::string combined;
    if (is_ctl || importing_dir_key.empty()) {
        combined.assign(raw_path);
    } else {
        combined.reserve(importing_dir_key.size() + 1 + raw_path.size());
        combined.assign(importing_dir_key);
        combined += '/';
        combined.append(raw_path);
    }
    return normalize_key(combined);
}

// True if the key's file extension is one of `extensions` (lower case,
// with the dot); the key's own case is ignored.
bool has_extension(std::string_view key,
                   std::initializer_list<std::string_view> extensions) {
    // Not by way of a path: on Windows that throws for some UTF-8 names.
    const auto name = key.substr(key.rfind('/') + 1);
    const auto dot  = name.rfind('.');
    if (dot == 0 || dot == std::string_view::npos) return false;
    std::string ext(name.substr(dot));
    for (char& c : ext) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return std::find(extensions.begin(), extensions.end(), ext) !=
           extensions.end();
}

// The text with every line end as "\n", which is how XML reads it. The
// output then stays the same when it is compiled again, and is the same
// for a checkout with Windows line ends. To Lua the two mean the same.
std::string with_unix_newlines(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '\r') {
            out += text[i];
        } else if (i + 1 == text.size() || text[i + 1] != '\n') {
            out += '\n';
        }
    }
    return out;
}

// Whether the bytes are an STL mesh: a binary file is exactly as long as
// its triangle count says, and a text file lists vertices.
bool looks_like_stl(std::string_view bytes) {
    if (bytes.size() >= 84) {
        std::uint64_t triangles = 0;
        for (int i = 3; i >= 0; --i) {
            triangles = triangles << 8 |
                        static_cast<unsigned char>(bytes[80 + i]);
        }
        if (84 + triangles * 50 == bytes.size()) return true;
    }
    return bytes.find("facet") != std::string_view::npos &&
           bytes.find("vertex") != std::string_view::npos;
}

// Directory part of a normalized key ("" if the key is at the root).
std::string dir_key_of(std::string_view key) {
    const auto slash = key.find_last_of('/');
    if (slash == std::string_view::npos) return {};
    return std::string(key.substr(0, slash));
}

// A normalized key escapes the project root if it climbs out via `..`
// or is root-anchored. `../`-prefixed keys come from `../../..` traversal;
// a leading `/` comes from a root-absolute import like `/etc/passwd`
// (which `fs::path::is_absolute()` does NOT flag on Windows, since it
// lacks a drive letter — so we catch it here for a consistent, honest
// error on every platform). The FilesystemProvider also re-checks
// containment at the filesystem level (symlink-aware); the InMemory
// provider can't escape at all. Belt and braces.
bool key_escapes_root(std::string_view key) {
    return key == ".." || key.rfind("../", 0) == 0 ||
           (!key.empty() && key.front() == '/');
}

// Spec-version acceptance (§15.3): true iff `v` names a spec line this
// compiler implements — every version from kSpecV01 up to kSpecLatest,
// with free patch digits (a patch never adds vocabulary). Applied to
// the entry document and to every imported file. Acceptance only gates
// *recognition*; each file is separately VALIDATED against its own
// declared version's reserved set at parse time (§15.2 pinning).
// Derives from kSpecLatest so a future spec bump needs no edit here.
bool is_supported_spec_version(const std::string& v) {
    const auto spec = cadml::spec_version_parse_strict(v);
    return spec && cadml::kSpecV01 <= *spec && *spec <= cadml::kSpecLatest;
}

// Human-readable acceptance range for §15.3 diagnostics — derived from
// the same constants as the check itself, so the two cannot drift.
std::string supported_spec_versions_text() {
    return cadml::to_string(cadml::kSpecV01) + ".x through " +
           cadml::to_string(cadml::kSpecLatest) + ".x";
}

// ─── Recursive import resolver ───────────────────────────────────────

struct ImportContext {
    // `visited` tracks files currently in the import stack — used for
    // cycle detection; entries are erased on unwind. Keyed by the
    // normalized root-relative import key.
    std::unordered_set<std::string> visited;
    // The same stack by where each file really is, so that a folder
    // which links to a folder above it is a cycle and not a new file.
    std::unordered_set<std::string> visited_real;
    // `seen` tracks files ever-imported across the whole traversal —
    // used so diamond imports reuse a single SourceFileId instead of
    // reparsing the file twice. Never erased.
    std::unordered_map<std::string, SourceFileId> seen;
    // The ENTRY document's declared spec version. The flat output
    // carries the entry's version, so no imported file may be written
    // against a newer spec (its nodes would re-parse against a reserved
    // set that cannot see them). Constructor-required so a new call
    // site cannot forget to set it (a stale default would silently
    // disable the cross-version import checks).
    const SpecVersion entry_spec;
    std::vector<SourceFile>   source_files;    // by id
    detail::ParamsByFile      scopes;          // imported files' params
    detail::Modules           modules;         // names each file declares
    std::vector<Document>     loaded;          // imported files, in the
                                               // order they are first reached
    std::vector<std::pair<SourceFileId, std::string>> loaded_as;  // and alias
    std::vector<CompileError> errors;
    std::vector<CompileError> warnings;
    std::size_t               imported_bytes = 0;
    bool                      too_many = false;   // reported once

    explicit ImportContext(SpecVersion entry) : entry_spec(entry) {}

    // Register a source file under its normalized relative `key` (which
    // becomes the `<source path="...">` entry verbatim). Idempotent: a
    // key seen before returns its existing id (diamond-import reuse).
    SourceFileId register_file(const std::string& key, std::string_view content) {
        auto it = seen.find(key);
        if (it != seen.end()) return it->second;
        SourceFile sf;
        sf.id   = static_cast<SourceFileId>(source_files.size());
        sf.path = key;
        sf.hash = content_hash(content);
        source_files.push_back(sf);
        seen.emplace(key, sf.id);
        return sf.id;
    }

    // Has this key been imported before (regardless of whether it's
    // still on the stack)?
    bool already_seen(const std::string& key) const {
        return seen.find(key) != seen.end();
    }

    void push_error(CompileError::Category cat, std::string msg, SourceRange src) {
        errors.push_back({ cat, std::move(msg), src });
    }
};

// Record what `doc` (the file `file`) declares under its own names.
// `offset` is where its nodes start in the merged document.
void describe_file(const Document& doc, SourceFileId file, std::uint32_t offset,
                    detail::Modules& modules) {
    auto& m = modules[file];
    for (const auto& [name, idx] : doc.defs) m.defs[name] = idx + offset;
    for (const auto& [name, idx] : doc.exports) {
        // An unnamed part next to named ones needs some name to be reached by.
        m.exports.emplace_back(name == "<anonymous>" ? "part" : name, idx + offset);
    }
    // Source order, not hash order.
    std::sort(m.exports.begin(), m.exports.end(),
              [](const auto& a, const auto& b) { return a.second < b.second; });
    // Imported .lua modules are already listed, for every importer. An entry
    // with no imports owns them all: a re-read .fcadml keeps old file ids.
    const bool owns_all = file == 0 && m.imports.empty();
    for (const auto& n : doc.nodes) {
        if (n.type == NodeType::Script && (owns_all || n.source.file == file)) {
            m.scripts.push_back(n);
        }
    }
}

// Append an imported file's nodes to the host. Its exported parts become
// defs; names stay the file's own until resolve_names().
void merge_imported_doc(Document& host, Document imported, SourceFileId file,
                         const std::string& alias, detail::Modules& modules) {
    const auto offset = static_cast<std::uint32_t>(host.nodes.size());
    describe_file(imported, file, offset, modules);

    // Re-link parent / first_child / next_sibling indices.
    for (auto& n : imported.nodes) {
        if (n.parent != NO_NODE)       n.parent       += offset;
        if (n.first_child != NO_NODE)  n.first_child  += offset;
        if (n.next_sibling != NO_NODE) n.next_sibling += offset;
    }

    const auto& exports = modules.at(file).exports;
    for (const auto& [name, host_idx] : exports) {
        auto& n = imported.nodes[host_idx - offset];
        // An <assembly> stays one until compile_assemblies has placed its
        // instances; it is reached by name like a def meanwhile.
        if (n.type != NodeType::Part) continue;
        const auto& pa = std::get<PartAttrs>(n.attrs);
        DefAttrs da;
        da.name    = exports.size() == 1 ? alias : alias + "." + name;
        da.color   = pa.color;     // preserve imported part colour
        da.texture = pa.texture;   // …and its texture (spec 0.3)
        n.type  = NodeType::Def;
        n.attrs = da;
    }

    // Append nodes.
    for (auto& n : imported.nodes) {
        host.nodes.push_back(std::move(n));
    }

    // Imported file's frontmatter params apply to its exported parts
    // (which are now defs). Hoist them as <param> children of each,
    // preserving declaration order so that derived defaults like
    // `param wh-z = {bk-bot-z + axle-inset}` see their dependencies
    // already bound when the def-eval loop walks param children left
    // to right. Mirrors hoist_params for consistency between the
    // entry-file and imported-file hoists.
    // We don't merge into host.params — those are entry-file params.
    for (const auto& ex : exports) {
        const auto def_idx = ex.second;

        std::vector<std::uint32_t> new_param_nodes;
        new_param_nodes.reserve(imported.params.size());
        for (const auto& p :
             detail::file_params_in(host, def_idx, imported.params)) {
            Node param_node;
            param_node.type = NodeType::Param;
            param_node.parent = def_idx;
            param_node.attrs = ParamAttrs{ p.name, p.value_expr, p.min, p.max,
                                           true, p.from_script };
            param_node.source = p.source;

            const auto pn_idx = static_cast<std::uint32_t>(host.nodes.size());
            host.nodes.push_back(std::move(param_node));
            new_param_nodes.push_back(pn_idx);
        }

        // Chain the new param nodes in declaration order, then splice
        // the chain at the FRONT of the def's children list.
        if (!new_param_nodes.empty()) {
            const auto old_first = host.nodes[def_idx].first_child;
            for (std::size_t i = 0; i + 1 < new_param_nodes.size(); ++i) {
                host.nodes[new_param_nodes[i]].next_sibling = new_param_nodes[i + 1];
            }
            host.nodes[new_param_nodes.back()].next_sibling = old_first;
            host.nodes[def_idx].first_child = new_param_nodes.front();
        }
    }
}

// Hard cap on import-chain nesting depth. resolve_imports_into recurses
// once per level of a chain (a0 imports a1 imports a2 …), and each frame
// holds a parsed Document by value, so an attacker-controlled chain of
// distinct files would exhaust the stack — STATUS_STACK_OVERFLOW natively,
// an opaque trap in the WASM build (smallest stack, most exposed surface).
// The `seen`/`visited` sets dedup diamonds and catch cycles but do NOT
// bound a *linear* acyclic chain; that's this cap's job. Real projects
// nest a handful deep, so 64 is generous.
constexpr int kMaxImportDepth = 64;

template <SourceProvider P>
void resolve_imports_into(Document& host, ImportContext& ctx,
                           const P& provider,
                           SourceFileId host_file,
                           const std::string& importing_dir_key,
                           int depth = 0) {
    auto imports = host.imports;
    host.imports.clear();   // entry file's import directives are
                             // compiled away (they appear nowhere in
                             // .fcadml frontmatter).

    for (const auto& imp : imports) {
        // The name is taken even if the file turns out not to load.
        const auto edge = ctx.modules[host_file].imports.size();
        ctx.modules[host_file].imports.push_back(
            { imp.alias, NO_FILE, imp.is_lua, imp.source });

        // SECURITY: refuse absolute import paths outright. They never
        // appear in legitimate authoring and they're the easiest way
        // for a malicious file to point the compiler at arbitrary
        // filesystem locations (/etc/passwd, /proc/*, etc.).
        if (fs::path(imp.path).is_absolute()) {
            ctx.push_error(CompileError::Import,
                "import: absolute paths are not permitted (`" + imp.path +
                "`); use a path relative to the importing file or a"
                " ctl/ catalogue entry", imp.source);
            continue;
        }

        const std::string key = resolve_import_key(imp.path, importing_dir_key);

        // SECURITY: containment — a key that normalizes to something
        // starting with `../` climbed out of the project root. Refuse it
        // (this blocks `../../../etc/passwd`; absolute paths are caught
        // above). The FilesystemProvider re-checks at the filesystem
        // level so symlink redirection can't sneak past either.
        if (key_escapes_root(key) || provider.outside(key)) {
            ctx.push_error(CompileError::Import,
                "import: `" + imp.path + "` resolves outside the project"
                " root; imports must stay inside the project tree",
                imp.source);
            continue;
        }

        // SECURITY: parse errors quote the file they are about, so reading
        // any other kind of file (`.env`, a key) would leak its contents.
        if (!has_extension(key, { ".cadml", ".fcadml", ".lua" })) {
            ctx.push_error(CompileError::Import,
                "import: `" + imp.path + "` is not a .cadml or .lua file",
                imp.source);
            continue;
        }

        if (ctx.visited.count(key)) {
            ctx.push_error(CompileError::Import,
                "circular import: `" + imp.path + "` is already in the"
                " import chain", imp.source);
            continue;
        }

        // Reached before through another file: that file's nodes are in
        // the document already, so only record this file's name for it.
        // Lua modules are bound again, since the alias is per importer.
        if (!imp.is_lua && ctx.already_seen(key)) {
            ctx.modules[host_file].imports[edge].file = ctx.seen.at(key);
            continue;
        }

        const auto read_result = provider.read(key);
        if (!read_result.contents) {
            if (read_result.too_large) {
                ctx.push_error(CompileError::Import,
                    "imported file `" + key + "` exceeds the " +
                    std::to_string(cadml::kMaxSourceBytes) +
                    "-byte source-size limit", imp.source);
            } else {
                ctx.push_error(CompileError::Import,
                    "cannot find imported file: " + key, imp.source);
            }
            continue;
        }
        const std::string& content = *read_result.contents;
        const std::string& real =
            read_result.real.empty() ? key : read_result.real;
        if (ctx.visited_real.count(real)) {
            ctx.push_error(CompileError::Import,
                "circular import: `" + imp.path + "` is `" + real +
                "`, which is already in the import chain", imp.source);
            continue;
        }
        struct OnStack {
            std::unordered_set<std::string>& stack;
            const std::string& name;
            ~OnStack() { stack.erase(name); }
        } on_stack{ ctx.visited_real, real };
        ctx.visited_real.insert(real);
        const bool first_time = !ctx.already_seen(key);
        if (first_time &&
            (ctx.source_files.size() > cadml::kMaxImportedFiles ||
             content.size() > cadml::kMaxImportedBytes - ctx.imported_bytes)) {
            if (!std::exchange(ctx.too_many, true)) {
                ctx.push_error(CompileError::Import,
                    "import: `" + imp.path + "` takes the project over " +
                    std::to_string(cadml::kMaxImportedFiles) + " imported"
                    " files or " + std::to_string(cadml::kMaxImportedBytes) +
                    " bytes", imp.source);
            }
            continue;
        }
        if (first_time) ctx.imported_bytes += content.size();
        const auto file_id = ctx.register_file(key, content);

        if (imp.is_lua) {
            // The file becomes a <script> that the runtime loads as a
            // module of its own and binds to the alias, so `alias.fn(...)`
            // works and nothing else of the file is visible.
            ScriptAttrs sa;
            sa.lang = "lua";
            sa.source = with_unix_newlines(content);
            sa.module = imp.alias;

            Node script_node;
            script_node.type = NodeType::Script;
            script_node.attrs = std::move(sa);
            script_node.parent = NO_NODE;
            script_node.source = imp.source;
            script_node.source.file = file_id;
            ctx.modules[host_file].scripts.push_back(script_node);
            // The flat output keeps one copy, for provenance.
            if (!first_time) continue;
            const auto script_idx = static_cast<std::uint32_t>(host.nodes.size());
            host.nodes.push_back(std::move(script_node));

            // Splice the script as a top-level sibling at the front of
            // the host so it loads before any geometry that uses it.
            std::uint32_t old_first = NO_NODE;
            for (std::uint32_t i = 0; i < host.nodes.size(); ++i) {
                if (i == script_idx) continue;
                if (host.nodes[i].parent == NO_NODE) { old_first = i; break; }
            }
            host.nodes[script_idx].next_sibling = old_first;
            continue;
        }

        // Recursively parse and resolve.
        ctx.visited.insert(key);

        auto sub = parse(content, file_id);
        for (auto& e : sub.errors) ctx.errors.push_back(from_parser(e));
        for (auto& w : sub.warnings) ctx.warnings.push_back(from_parser(w));
        if (!sub.ok()) {
            ctx.visited.erase(key);
            continue;
        }

        // Spec-version rules for imported files (§15.3): the declared
        // version must be one this compiler implements, and it may not
        // be newer than the entry document's — the flat output declares
        // the entry's version, so defs using newer vocabulary would
        // re-parse against a reserved set that cannot see them.
        // (Parsed once; both branches share one error-and-skip epilogue.)
        const auto& sub_version = sub.document.meta.version;
        const auto  sub_spec    = spec_version_from_string(sub_version);
        auto        spec_cat    = CompileError::Schema;
        std::string spec_error;
        if (!sub_version.empty() && !is_supported_spec_version(sub_version)) {
            spec_error =
                "import: `" + imp.path + "` declares unrecognized spec"
                " version `" + sub_version + "` — this compiler"
                " implements " + supported_spec_versions_text() +
                " (see spec §15.3)";
        } else if (ctx.entry_spec < sub_spec) {
            spec_cat   = CompileError::Import;
            spec_error =
                "import: `" + imp.path + "` is written against spec"
                " version " + to_string(sub_spec) + " but the entry"
                " document declares " + to_string(ctx.entry_spec) +
                " — a document cannot import files that require a newer"
                " spec; bump the entry's `version` declaration";
        }
        if (!spec_error.empty()) {
            ctx.push_error(spec_cat, std::move(spec_error), imp.source);
            ctx.visited.erase(key);
            continue;
        }

        // Bound recursion depth before descending: a deep import chain
        // would otherwise overflow the stack (see kMaxImportDepth). Refuse
        // past the cap with a source-located error instead of crashing —
        // the WASM playground is the most exposed caller of this path.
        if (depth + 1 >= kMaxImportDepth) {
            ctx.push_error(CompileError::Import,
                "import: nesting exceeds the maximum depth of " +
                std::to_string(kMaxImportDepth) + " (at `" + imp.path +
                "`); restructure to reduce chained imports", imp.source);
            ctx.visited.erase(key);
            continue;
        }

        ctx.modules[host_file].imports[edge].file = file_id;
        ctx.source_files[file_id].version = sub_version;
        ctx.modules[file_id].version = sub_spec;
        ctx.modules[file_id].mm_per_unit =
            units_to_mm_scale(sub.document.meta.units).value_or(1);
        ctx.scopes[file_id] = sub.document.params;

        // Recurse into imports of the imported file, relative to ITS
        // directory key. The slot is taken first so files merge in the
        // order they are reached.
        const auto slot = ctx.loaded.size();
        ctx.loaded.emplace_back();
        ctx.loaded_as.emplace_back(file_id, imp.alias);
        resolve_imports_into(sub.document, ctx, provider, file_id,
                              dir_key_of(key), depth + 1);
        ctx.loaded[slot] = std::move(sub.document);

        ctx.visited.erase(key);
    }
}

// Def names are document-wide once resolve_names() has run.
std::int64_t find_def(const Document& doc, const std::string& ref_name) {
    const auto it = doc.defs.find(ref_name);
    if (it == doc.defs.end()) return -1;
    return static_cast<std::int64_t>(it->second);
}

// Resolve every import of the entry and append the files to it.
template <SourceProvider P>
void merge_imports(Document& entry, ImportContext& ctx, const P& provider,
                    const std::string& entry_dir_key) {
    resolve_imports_into(entry, ctx, provider, 0, entry_dir_key);
    describe_file(entry, 0, 0, ctx.modules);
    for (std::size_t i = 0; i < ctx.loaded.size(); ++i) {
        const auto& [file, alias] = ctx.loaded_as[i];
        merge_imported_doc(entry, std::move(ctx.loaded[i]), file, alias,
                           ctx.modules);
    }
    ctx.loaded.clear();
}

// ─── Param hoisting ──────────────────────────────────────────────────
//
// Frontmatter `param x = N` declarations on the entry file become
// <param> child elements of EVERY top-level <part>/<assembly>/<def>
// in the flat output (per spec §10.2.1).
//
// Three reasons every top-level scope gets the params:
//   - Multi-part entry files (peg-in-hole.cadml: block + peg) need
//     all parts to see the same params.
//   - Top-level <def> instantiated from a <part> evaluates in its
//     OWN scope (caller-scope split for instance-override hygiene),
//     so a doc-level param like `{tube-size}` referenced inside the
//     def's body would otherwise fall through. Hoisting puts the
//     param into the def as a default — instance overrides still
//     win when present.
//   - A <param> the body declares itself hides the file's param of that
//     name; see file_params_in() for what is then written.
//
// Imported files follow the same rule with THEIR OWN params: a helper def
// in bolt.cadml reads bolt.cadml's params, never the importing file's.
void hoist_params(Document& doc, const detail::ParamsByFile& scopes) {
    // `<post height="8"/>` binds height on the imported part only. Its
    // helper defs hold their own copy of the file's params, so hand the
    // part's values on wherever it draws one, unless the call sets them.
    for (auto& n : doc.nodes) {
        if (n.dead || n.type != NodeType::Instance || n.source.file == 0) continue;
        auto& ia = std::get<InstanceAttrs>(n.attrs);
        const auto def_idx = find_def(doc, ia.ref_name);
        if (def_idx < 0) continue;
        const auto target = static_cast<std::uint32_t>(def_idx);
        if (doc.nodes[target].source.file != n.source.file) continue;
        for (const auto& name : detail::inherited_params(
                 doc, target, detail::params_for(scopes, n.source.file))) {
            ia.param_overrides.emplace(name, "{" + name + "}");
        }
    }

    auto hoist_into = [&](std::uint32_t target_idx) {
        const auto params = detail::file_params_in(
            doc, target_idx,
            detail::params_for(scopes, doc.nodes[target_idx].source.file));
        // A copy made for an instance has them already.
        std::unordered_set<std::string> existing;
        for (auto& child : doc.children(target_idx)) {
            if (child.dead) continue;
            if (child.type != NodeType::Param) continue;
            existing.insert(std::get<ParamAttrs>(child.attrs).name);
        }

        std::vector<std::uint32_t> new_param_nodes;
        new_param_nodes.reserve(params.size());
        for (const auto& p : params) {
            if (existing.count(p.name)) continue;
            Node n;
            n.type = NodeType::Param;
            n.parent = target_idx;
            n.attrs = ParamAttrs{ p.name, p.value_expr, p.min, p.max, true,
                                  p.from_script };
            n.source = p.source;

            const auto idx = static_cast<std::uint32_t>(doc.nodes.size());
            doc.nodes.push_back(std::move(n));
            new_param_nodes.push_back(idx);
        }

        // Splice the params at the FRONT of the target's children
        // list, in declaration order (so first param appears first).
        const auto old_first = doc.nodes[target_idx].first_child;
        for (std::size_t i = 0; i + 1 < new_param_nodes.size(); ++i) {
            doc.nodes[new_param_nodes[i]].next_sibling = new_param_nodes[i + 1];
        }
        if (!new_param_nodes.empty()) {
            doc.nodes[new_param_nodes.back()].next_sibling = old_first;
            doc.nodes[target_idx].first_child = new_param_nodes.front();
        }
    };

    // Hoist into every export (top-level <part>/<assembly>) AND every
    // top-level <def> (collected from doc.defs but filtered to those
    // whose parent is the synthetic root, since imports inject
    // qualified entries into doc.defs that point at nested nodes).
    //
    // doc.exports / doc.defs are unordered_maps; iterate by ascending
    // node index so the synthesised <param> children end up at
    // platform-independent positions in doc.nodes.
    auto sorted_indices = [](const std::unordered_map<std::string,
                                                       std::uint32_t>& m) {
        std::vector<std::uint32_t> out;
        out.reserve(m.size());
        for (const auto& [_, v] : m) out.push_back(v);
        std::sort(out.begin(), out.end());
        return out;
    };
    for (const auto export_idx : sorted_indices(doc.exports)) {
        hoist_into(export_idx);
    }
    for (const auto def_idx : sorted_indices(doc.defs)) {
        if (def_idx >= doc.nodes.size()) continue;
        if (doc.nodes[def_idx].dead) continue;
        if (doc.nodes[def_idx].parent != NO_NODE) continue; // top-level only
        hoist_into(def_idx);
    }

    doc.params.clear();   // params now live in the body
}

// ─── Param min/max validation (spec §3.5) ──────
//
// For every Instance, look up its def and check that any override whose
// matching def-param declares a min/max evaluates to a number inside
// the declared range. Override values are evaluated in the scope of the
// body holding the instance under the values that body is itself drawn
// with (for_each_use), matching how the engine binds them.

// ─── texture="…" helpers (spec 0.3) ──────────────────────────────────

// MIME type for a texture path by extension (case-insensitive). Only
// the two image formats every consumer can decode (and glTF core
// mandates) are accepted in 0.3.
std::string texture_mime_from_path(std::string_view path) {
    const auto dot = path.rfind('.');
    if (dot == std::string_view::npos) return {};
    std::string ext(path.substr(dot + 1));
    for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (ext == "png")                  return "image/png";
    if (ext == "jpg" || ext == "jpeg") return "image/jpeg";
    return {};
}

bool is_supported_texture_mime(std::string_view mime) {
    return mime == "image/png" || mime == "image/jpeg";
}

// Mutable access to the TextureAttrs of a <part>/<def>, nullptr for any
// other node type.
TextureAttrs* texture_attrs_of(Node& n) {
    if (n.dead) return nullptr;
    if (n.type == NodeType::Part) return &std::get<PartAttrs>(n.attrs).texture;
    if (n.type == NodeType::Def)  return &std::get<DefAttrs>(n.attrs).texture;
    return nullptr;
}
const TextureAttrs* texture_attrs_of(const Node& n) {
    return texture_attrs_of(const_cast<Node&>(n));
}

// §15.2/§15.3 coherence of the MERGED document: the flat output declares
// the ENTRY file's spec version, so every def name and instance
// reference in it must mean the same thing when re-parsed under that
// version's reserved set. Two ways this can break, both diagnosed here:
//
//  1. An older-spec import legally uses a name (as a def, alias, or
//     instance reference) that the entry's newer spec reserves — e.g. a
//     `version 0.1` library with `<def name="stl">` merged into a
//     `version 0.2` entry. Serialized flat output would re-parse the
//     name as the built-in, corrupting the round-trip.
//
//  2. A document uses a built-in introduced AFTER its declared spec
//     version — e.g. `<stl>` in a `version 0.1` file, where §15.2
//     pinning classifies the name as an ordinary instance reference.
//     If nothing defines that name it can only be a stale `version`
//     declaration; failing the compile with a pointed error beats
//     compiling clean and rendering an empty mesh at eval.
//
// Dotted references (`lib.gear`) can never collide with built-ins (no
// built-in name contains a dot), so they pass through untouched.
void check_entry_spec_vocabulary(const Document& doc,
                                  const detail::Modules& modules,
                                  std::vector<CompileError>& errors) {
    const auto entry_spec = spec_version_from_string(doc.meta.version);
    for (const auto& n : doc.nodes) {
        if (n.dead) continue;
        // `texture*` attributes are spec 0.3 vocabulary (§5.1). Under an
        // older declared version they were unknown attributes the parser
        // ignored; now that they mean something, a pre-0.3 document
        // using them is a stale `version` declaration — same treatment
        // as `<stl>` in a 0.1 file below.
        if (const TextureAttrs* t = texture_attrs_of(n);
            t && entry_spec < kSpecV03 &&
            (!t->empty() || !t->type.empty() || !t->scale_expr.empty())) {
            errors.push_back({ CompileError::Vocabulary,
                "`texture` attributes are available since spec version " +
                to_string(kSpecV03) + ", but this document declares"
                " `version " + doc.meta.version + "`; bump the `version`"
                " declaration to use them",
                n.source });
        }
        if (n.type == NodeType::Def) {
            const auto& da = std::get<DefAttrs>(n.attrs);
            if (node_type_from_builtin_name(da.name, entry_spec)
                    != NodeType::Unknown) {
                errors.push_back({ CompileError::Vocabulary,
                    "<def name=\"" + da.name + "\"> (from an imported file"
                    " whose older spec version leaves the name free)"
                    " collides with a built-in element name of the entry"
                    " document's spec version " + to_string(entry_spec) +
                    " — rename the def or its import alias",
                    n.source });
            }
        } else if (n.type == NodeType::Instance) {
            const auto& ia = std::get<InstanceAttrs>(n.attrs);
            if (node_type_from_builtin_name(ia.ref_name, entry_spec)
                    != NodeType::Unknown) {
                errors.push_back({ CompileError::Vocabulary,
                    "reference `<" + ia.ref_name + "/>` (from an imported"
                    " file whose older spec version leaves the name free)"
                    " collides with a built-in element name of the entry"
                    " document's spec version " + to_string(entry_spec) +
                    " — rename the referenced def or its import alias",
                    n.source });
            } else if (const auto since = builtin_since(ia.ref_name);
                       since && entry_spec < *since &&
                       detail::look_up(modules, detail::module_of(modules, n),
                                       ia.ref_name).node == NO_NODE) {
                errors.push_back({ CompileError::Vocabulary,
                    "`<" + ia.ref_name + "/>` does not resolve to any def"
                    " — it is a built-in element since spec version " +
                    to_string(*since) + ", but this document declares"
                    " `version " + doc.meta.version + "`; bump the"
                    " `version` declaration to use the built-in",
                    n.source });
            }
        }
    }
}

void validate_param_overrides(const Document& doc,
                                const detail::ParamsByFile& scopes,
                                std::vector<CompileError>& errors) {
    for (std::uint32_t ni = 0; ni < doc.nodes.size(); ++ni) {
        const auto& n = doc.nodes[ni];
        if (n.dead) continue;
        if (n.type != NodeType::Instance) continue;
        const auto& inst = std::get<InstanceAttrs>(n.attrs);
        if (inst.param_overrides.empty()) continue;

        const auto def_resolved = find_def(doc, inst.ref_name);
        if (def_resolved < 0) continue;  // unresolved ref reported elsewhere
        const auto def_idx = static_cast<std::uint32_t>(def_resolved);

        // Collect the def's param decls (min/max + value_expr) in one pass.
        struct DefParam {
            std::string value_expr;
            std::optional<double> min;
            std::optional<double> max;
        };
        std::unordered_map<std::string, DefParam> def_params;
        // Declaration order matters: a param default may reference an
        // earlier param (e.g. `plate-top-z = {leg-h + plate-t}`), so the
        // defaults must be evaluated in source order, not the arbitrary
        // hash order of `def_params`. Keep a parallel ordered list of the
        // param names for the evaluation pass below.
        std::vector<std::string> def_param_order;
        for (auto& child : doc.children(def_idx)) {
            if (child.dead) continue;
            if (child.type != NodeType::Param) continue;
            const auto& pa = std::get<ParamAttrs>(child.attrs);
            if (def_params.emplace(pa.name, DefParam{pa.value_expr, pa.min, pa.max}).second)
                def_param_order.push_back(pa.name);
        }

        // Check that the def's defaults evaluate: its file's params, then
        // its own.
        // Surface the underlying expression error if a default fails
        // (div-by-zero, undefined identifier) — the previous silent
        // discard meant a later instance override referencing the
        // unbound param produced a confusing "undefined identifier"
        // error at the override site instead of the actual root cause.
        ExpressionEvaluator e;
        const auto def_file = doc.nodes[def_idx].source.file;
        for (const auto& p : detail::params_for(scopes, def_file)) {
            std::vector<ExpressionError> errs;
            if (auto v = e.evaluate_number(p.value_expr, p.source, errs)) {
                e.set_param(p.name, *v);
            } else if (!errs.empty()) {
                CompileError ce;
                ce.category = CompileError::Validation;
                ce.message  = "entry param `" + p.name +
                              "` default expression `" + p.value_expr +
                              "` failed: " + errs.front().message;
                ce.source   = p.source;
                errors.push_back(std::move(ce));
            }
        }
        for (const auto& name : def_param_order) {
            const auto& dp = def_params.at(name);
            std::vector<ExpressionError> errs;
            if (auto v = e.evaluate_number(dp.value_expr, n.source, errs)) {
                e.set_param(name, *v);
            } else if (!errs.empty()) {
                CompileError ce;
                ce.category = CompileError::Validation;
                ce.message  = "def param `" + name +
                              "` default expression `" + dp.value_expr +
                              "` failed: " + errs.front().message;
                ce.source   = n.source;
                errors.push_back(std::move(ce));
            }
        }

        for (const auto& [override_name, override_expr] : inst.param_overrides) {
            (void)override_expr;
            if (def_params.count(override_name)) continue;
            // Per spec §6.7: overrides naming a param the def
            // doesn't declare are compile-time errors. Silent
            // swallow used to mask typos like `<my-hole d="3"/>`
            // when the def actually declared `diameter`.
            errors.push_back({ CompileError::Validation,
                "instance `" + inst.tag() + "` overrides param `" +
                override_name + "` but the referenced def declares no such"
                " param", n.source });
        }
    }

    // min and max, against the value each instance is really given.
    detail::for_each_use(doc, scopes,
        [&](std::uint32_t ni, ExpressionEvaluator& caller) {
        const auto& n = doc.nodes[ni];
        const auto& inst = std::get<InstanceAttrs>(n.attrs);
        const auto def = find_def(doc, inst.ref_name);
        if (def < 0) return;
        for (const auto& child : doc.children(static_cast<std::uint32_t>(def))) {
            if (child.dead || child.type != NodeType::Param) continue;
            const auto& pa = std::get<ParamAttrs>(child.attrs);
            const auto given = inst.param_overrides.find(pa.name);
            if (given == inst.param_overrides.end() || (!pa.min && !pa.max)) continue;
            const std::string what =
                "instance `" + inst.tag() + "`: override `" + pa.name + "=";

            std::vector<ExpressionError> errs;
            const auto v = caller.evaluate_number(given->second, n.source, errs);
            if (!v) {
                errors.push_back({ CompileError::Validation,
                    "instance `" + inst.tag() + "`: cannot evaluate override `" +
                    pa.name + "=" + given->second + "`" +
                    (errs.empty() ? "" : ": " + errs.front().message), n.source });
                continue;
            }
            std::ostringstream value;
            value << *v;
            if (pa.min && *v < *pa.min) {
                std::ostringstream limit;
                limit << *pa.min;
                errors.push_back({ CompileError::Validation,
                    what + value.str() + "` is below declared min " + limit.str(),
                    n.source });
            }
            if (pa.max && *v > *pa.max) {
                std::ostringstream limit;
                limit << *pa.max;
                errors.push_back({ CompileError::Validation,
                    what + value.str() + "` is above declared max " + limit.str(),
                    n.source });
            }
        }
    });
}

// min and max, against what each param comes to where it is drawn. Runs
// after params are hoisted, when a body holds every param it can read.
void check_param_ranges(const Document& doc, const detail::ParamsByFile& scopes,
                        const detail::Modules& modules, detail::Diagnostics out) {
    std::set<std::tuple<SourceFileId, std::uint32_t, std::string>> told;
    detail::for_each_use(doc, scopes, {},
        [&](std::uint32_t body, ExpressionEvaluator& scope) {
        for (const auto& child : doc.children(body)) {
            if (child.dead || child.type != NodeType::Param) continue;
            const auto& pa = std::get<ParamAttrs>(child.attrs);
            if (!pa.min && !pa.max) continue;
            std::vector<ExpressionError> errs;
            const auto v = scope.evaluate_number("{" + pa.name + "}",
                                                 child.source, errs);
            // The parser has checked a file's param written as a number.
            if (!v || (pa.from_file && !pa.from_script &&
                       v == parse_double_strict(pa.value_expr))) continue;
            const bool below = pa.min && *v < *pa.min;
            if (!below && !(pa.max && *v > *pa.max)) continue;
            if (!told.emplace(child.source.file, child.source.line,
                              pa.name).second) continue;
            const auto text = [](double x) { return format_double_canonical(x, 6); };
            detail::report_by_version(out, modules,
                detail::module_of(modules, child), CompileError::Validation,
                "param `" + pa.name + "` comes to " + text(*v) + ", which is " +
                (below ? "below min=" + text(*pa.min)
                       : "above max=" + text(*pa.max)), child.source);
        }
    });
}

// ─── <stl> source inlining ───────────────────────────────────────────
//
// An authoring `<stl src="mesh.stl">` is lowered to the self-contained
// base64 `data=` form the engine reads (encoded via the shared
// cadml/base64.hpp helper), so the flat document carries no external
// asset references (and the filesystem-free engine — including the
// WASM build — never has to resolve a path). This mirrors how imports and
// Lua modules are inlined.

// Resolve every <stl src="…"> through `provider`, reusing the import
// machinery's containment + size guards, and replace `src` with the
// embedded base64 `data`. Paths resolve relative to the directory of the
// file that authored the node (recovered from the source-map table), the
// same rule imports follow. `data`-form nodes are left untouched.
template <SourceProvider P>
void resolve_stl_imports(Document& doc, const P& provider,
                          const std::vector<SourceFile>& source_files,
                          std::vector<CompileError>& errors) {
    // N nodes referencing the same file (two <stl> uses of one asset, or
    // one <stl> cloned by pattern/for unrolling) read and encode it once
    // per distinct resolved key. Only successes are memoised so every
    // failing node still gets its own source-located error. Each node
    // still embeds its own copy of the string — sharing one blob across
    // nodes would be a document-format change (a `<sources>`-like table).
    std::unordered_map<std::string, std::string> encoded_by_key;

    for (auto& n : doc.nodes) {
        if (n.dead || n.type != NodeType::Stl) continue;
        auto& a = std::get<StlAttrs>(n.attrs);
        if (!a.data.empty() || a.src.empty()) continue;

        auto fail = [&](std::string msg) {
            errors.push_back({ CompileError::Import, std::move(msg), n.source });
        };

        // SECURITY: reject absolute paths outright, exactly as imports do.
        if (fs::path(a.src).is_absolute() ||
            a.src.front() == '/' || a.src.front() == '\\') {
            fail("stl: absolute paths are not permitted (`" + a.src +
                 "`); use a path relative to the document");
            continue;
        }

        std::string dir;
        if (n.source.file != NO_FILE && n.source.file < source_files.size()) {
            dir = dir_key_of(source_files[n.source.file].path);
        }
        const std::string key = resolve_import_key(a.src, dir);
        if (key_escapes_root(key) || provider.outside(key)) {
            fail("stl: `" + a.src + "` resolves outside the project root");
            continue;
        }
        // SECURITY: the bytes are embedded in the output, so only a mesh
        // may be read, never `.env` or a key that happens to be nearby.
        if (!has_extension(key, { ".stl" })) {
            fail("stl: `" + a.src + "` is not a .stl file");
            continue;
        }

        if (const auto it = encoded_by_key.find(key);
            it != encoded_by_key.end()) {
            a.data     = it->second;
            a.encoding = "base64";
            a.src.clear();
            continue;
        }

        const ReadResult rr = provider.read(key);
        if (!rr.contents) {
            fail(rr.too_large
                     ? "stl: `" + a.src + "` exceeds the " +
                           std::to_string(cadml::kMaxSourceBytes) +
                           "-byte size limit"
                     : "stl: cannot find referenced file `" + a.src + "`");
            continue;
        }

        if (!looks_like_stl(*rr.contents)) {
            fail("stl: `" + a.src + "` does not contain an STL mesh");
            continue;
        }

        a.data     = base64_encode(*rr.contents);
        a.encoding = "base64";
        a.src.clear();
        encoded_by_key.emplace(key, a.data);
    }
}

// ─── texture="…" image inlining (spec 0.3) ───────────────────────────
//
// `<part texture="grass.png">` / `<def texture="…">` are lowered to the
// self-contained `texture-data` + `texture-type` form the engine reads,
// exactly as `<stl src>` is lowered to `data`: paths resolve relative to
// the authoring file, reuse the import containment guards, and the
// image bytes are base64-embedded so the flat document carries no
// external asset references.

template <SourceProvider P>
void resolve_texture_refs(Document& doc, const P& provider,
                           const std::vector<SourceFile>& source_files,
                           std::vector<CompileError>& errors) {
    // A pre-0.3 document cannot carry textures; leave `src` in place so
    // check_entry_spec_vocabulary reports the version to bump instead
    // of an unrelated read error.
    if (spec_version_from_string(doc.meta.version) < kSpecV03) return;

    std::unordered_map<std::string, std::string> encoded_by_key;

    for (auto& n : doc.nodes) {
        TextureAttrs* t = texture_attrs_of(n);
        if (!t || !t->data.empty() || t->src.empty()) continue;

        auto fail = [&](std::string msg) {
            errors.push_back({ CompileError::Import, std::move(msg), n.source });
        };

        // SECURITY: reject absolute paths outright, exactly as imports do.
        if (fs::path(t->src).is_absolute() ||
            t->src.front() == '/' || t->src.front() == '\\') {
            fail("texture: absolute paths are not permitted (`" + t->src +
                 "`); use a path relative to the document");
            continue;
        }

        const std::string mime = texture_mime_from_path(t->src);
        if (mime.empty()) {
            fail("texture: `" + t->src + "` is not a supported image format"
                 " (use a .png or .jpg/.jpeg file)");
            continue;
        }

        std::string dir;
        if (n.source.file != NO_FILE && n.source.file < source_files.size()) {
            dir = dir_key_of(source_files[n.source.file].path);
        }
        const std::string key = resolve_import_key(t->src, dir);
        if (key_escapes_root(key) || provider.outside(key)) {
            fail("texture: `" + t->src + "` resolves outside the project root");
            continue;
        }

        if (const auto it = encoded_by_key.find(key);
            it != encoded_by_key.end()) {
            t->data = it->second;
            t->type = mime;
            t->src.clear();
            continue;
        }

        const ReadResult rr = provider.read(key);
        if (!rr.contents) {
            fail(rr.too_large
                     ? "texture: `" + t->src + "` exceeds the " +
                           std::to_string(cadml::kMaxTextureBytes) +
                           "-byte size limit"
                     : "texture: cannot find referenced file `" + t->src + "`");
            continue;
        }
        if (rr.contents->size() > cadml::kMaxTextureBytes) {
            fail("texture: `" + t->src + "` exceeds the " +
                 std::to_string(cadml::kMaxTextureBytes) + "-byte size limit");
            continue;
        }

        // Whatever is read ends up in the output, so the file has to be
        // what its name says: a text file renamed to .png is refused.
        const std::string_view magic = mime == "image/png"
            ? std::string_view("\x89PNG\r\n\x1a\n", 8)
            : std::string_view("\xff\xd8\xff", 3);
        if (!std::string_view(*rr.contents).starts_with(magic)) {
            fail("texture: `" + t->src + "` is not a " +
                 (mime == "image/png" ? "PNG" : "JPEG") +
                 " image; give the path of one");
            continue;
        }

        t->data = base64_encode(*rr.contents);
        t->type = mime;
        t->src.clear();
        encoded_by_key.emplace(key, t->data);
    }
}

// All composition constructs (<for>, <pattern>, <assembly>, <connect>,
// mating instances) are now lowered by the bundler. Any remaining
// instance with at/port outside an assembly context is an error.
//
// Also reject `<extrude>` attributes that the engine cannot
// honour: `scale`, `draft`, and `direction`. These were silently
// ignored in earlier builds; rejecting them up front prevents users
// from authoring tapered or downward extrudes that quietly render as
// straight upward ones.
void check_unsupported_constructs(const Document& doc,
                                    std::vector<CompileError>& errors) {
    for (const auto& n : doc.nodes) {
        if (n.dead) continue;
        // Mating instances should only appear inside <assembly>. After
        // assembly compilation, any surviving at/port is an error.
        if (n.type == NodeType::Instance) {
            const auto& inst = std::get<InstanceAttrs>(n.attrs);
            if (!inst.at.empty() || !inst.port.empty()) {
                CompileError e;
                e.category = CompileError::Composition;
                e.message  = std::string(
                    "instance `" + inst.tag() +
                    "` has at/port outside of <assembly> context");
                e.source = n.source;
                errors.push_back(std::move(e));
            }
        }
        if (n.type == NodeType::Extrude) {
            const auto& a = std::get<ExtrudeAttrs>(n.attrs);
            auto reject = [&](std::string_view attr_name,
                               const std::string& value,
                               std::string_view hint) {
                CompileError e;
                e.category = CompileError::Schema;
                e.message  = std::string("<extrude ") + std::string(attr_name) +
                    "=\"" + value + "\"> is not supported; " +
                    std::string(hint);
                e.source = n.source;
                errors.push_back(std::move(e));
            };
            // Accept any value that resolves to the default — `scale="1"`
            // and `scale="1.0"` both mean "no scale", and a literal-text
            // comparison would surprise authors. Expression-form values
            // ({…}) the bundler can't evaluate here are conservatively
            // rejected because the engine would silently ignore them.
            auto literal_equals = [](const std::string& expr, double want) {
                auto v = parse_double_strict(expr);
                return v.has_value() && *v == want;
            };
            auto direction_is_plus_z = [](std::string_view expr) {
                while (!expr.empty() && (expr.front() == ' ' || expr.front() == '\t'))
                    expr.remove_prefix(1);
                while (!expr.empty() && (expr.back() == ' ' || expr.back() == '\t'))
                    expr.remove_suffix(1);
                return expr == "+z" || expr == "z" ||
                       expr == "+Z" || expr == "Z";
            };
            if (!literal_equals(a.scale_expr, 1.0)) {
                reject("scale", a.scale_expr,
                    "remove the attribute or use <loft> between two "
                    "scaled profiles for a tapered extrude.");
            }
            if (!literal_equals(a.draft_expr, 0.0)) {
                reject("draft", a.draft_expr,
                    "remove the attribute or use <loft> between an "
                    "offset profile pair to produce a draft angle.");
            }
            if (!direction_is_plus_z(a.direction_expr)) {
                reject("direction", a.direction_expr,
                    "remove the attribute and wrap the extrude in a "
                    "<group transform=\"rotate(...)\"> to extrude along "
                    "a non-+z axis.");
            }
        }
        // <stl> takes its mesh from exactly one source (spec §5.4).
        // Both set would silently drop `src` at eval; neither set only
        // surfaced as an eval-time warning plus an empty mesh. Reject
        // both halves here, where the author can actually fix them.
        // (This runs after resolve_stl_imports, which lowers a resolved
        // `src` into `data` and clears `src` — a post-compile flat doc
        // has one source and passes clean.)
        if (n.type == NodeType::Stl) {
            const auto& a = std::get<StlAttrs>(n.attrs);
            const bool has_src  = !a.src.empty();
            const bool has_data = !a.data.empty();
            if (has_src && has_data) {
                CompileError e;
                e.category = CompileError::Schema;
                e.message  = "<stl> has both `src` and `data`; the mesh"
                             " comes from exactly one source — remove one";
                e.source = n.source;
                errors.push_back(std::move(e));
            } else if (!has_src && !has_data) {
                CompileError e;
                e.category = CompileError::Schema;
                e.message  = "<stl> has no mesh source; set `src` (a"
                             " relative .stl path) or `data` (embedded"
                             " base64 STL)";
                e.source = n.source;
                errors.push_back(std::move(e));
            }
        }
        // texture="…" (spec 0.3 §5.1): the image comes from exactly one
        // source, and an embedded image must say what it is. Checked
        // after resolve_texture_refs, so a lowered `texture=` (now
        // `texture-data` + `texture-type`) passes clean.
        if (const TextureAttrs* t = texture_attrs_of(n)) {
            auto schema = [&](std::string msg) {
                CompileError e;
                e.category = CompileError::Schema;
                e.message  = std::move(msg);
                e.source   = n.source;
                errors.push_back(std::move(e));
            };
            const bool has_src  = !t->src.empty();
            const bool has_data = !t->data.empty();
            if (has_src && has_data) {
                schema("`texture` and `texture-data` are both set; the image"
                       " comes from exactly one source — remove one");
            } else if (has_data && t->type.empty()) {
                schema("`texture-data` needs a `texture-type` (\"image/png\""
                       " or \"image/jpeg\") so consumers can decode it");
            } else if (!t->type.empty() && !is_supported_texture_mime(t->type)) {
                schema("`texture-type=\"" + t->type + "\"` is not supported;"
                       " use \"image/png\" or \"image/jpeg\"");
            } else if (t->empty() && (!t->type.empty() || !t->scale_expr.empty())) {
                schema("`texture-type` / `texture-scale` without a texture"
                       " image; set `texture` (a relative .png/.jpg path) or"
                       " `texture-data` (embedded base64 image)");
            }
        }
    }
}

// ─── <def> cycle detection ───────────────────────────────────────────
//
// A self-referential def — `<def name="a"><a/></def>` — or a mutual
// chain a→b→a expands forever. The flat evaluator already guards against
// this with a depth-64 recursion limit (it emits a warning and yields an
// empty mesh), so a cycle can never crash the renderer. But catching it
// in the bundler turns a silent empty mesh + runtime warning into a
// clean compile-time error pointing at the offending def — which is what
// the author actually needs.
//
// We build the def→def reference graph (a def D has an edge to def E iff
// D's body contains an instance ref resolving to E) and run a 3-colour
// DFS for a back-edge. Only def→def edges participate — a use-site
// reference from a <part> body is not part of the graph, so ordinary
// (acyclic) def composition is unaffected.
void check_def_cycles(const Document& doc, std::vector<CompileError>& errors) {
    auto closest_def_ancestor = [&](std::uint32_t node_idx) -> std::int64_t {
        auto cur = doc.nodes[node_idx].parent;
        while (cur != NO_NODE) {
            if (doc.nodes[cur].type == NodeType::Def)
                return static_cast<std::int64_t>(cur);
            cur = doc.nodes[cur].parent;
        }
        return -1;
    };

    // Adjacency over def node indices. Touch every def so isolated defs
    // are still visited (and so a self-loop on a never-referenced def is
    // detected if its own body references itself).
    std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> graph;
    for (std::uint32_t i = 0; i < doc.nodes.size(); ++i) {
        if (doc.nodes[i].dead) continue;
        if (doc.nodes[i].type == NodeType::Def) graph[i];
    }
    for (std::uint32_t i = 0; i < doc.nodes.size(); ++i) {
        const auto& n = doc.nodes[i];
        if (n.dead) continue;
        if (n.type != NodeType::Instance) continue;
        const auto src = closest_def_ancestor(i);
        if (src < 0) continue;        // use-site ref, not a def→def edge
        const auto& ia = std::get<InstanceAttrs>(n.attrs);
        const auto tgt = find_def(doc, ia.ref_name);
        if (tgt < 0) continue;        // unresolved ref reported elsewhere
        graph[static_cast<std::uint32_t>(src)]
            .push_back(static_cast<std::uint32_t>(tgt));
    }

    // 3-colour DFS, iterative with an explicit stack — NOT recursion.
    // SECURITY: a linear chain of un-nested defs (a0→a1→…→aN) makes the
    // DFS go N deep, and N is attacker-controlled (one `<def>` per line
    // in a single file). A recursive lambda overflowed the call stack on
    // such input — ironically crashing inside the very check meant to
    // guard against pathological def graphs. The explicit stack keeps the
    // frontier on the heap, so depth is bounded by memory, not the call
    // stack.
    //
    // Each stack frame is (node, next-edge-index), mirroring a recursion
    // frame: a node stays Gray (on the path) while its edges are being
    // walked, and goes Black once all are exhausted — so a back-edge to a
    // Gray node is a cycle.
    enum Color { White, Gray, Black };
    std::unordered_map<std::uint32_t, Color> color;

    auto report_cycle = [&](std::uint32_t v) {
        const auto& dn = doc.nodes[v];
        const auto name = std::get<DefAttrs>(dn.attrs).name;
        CompileError ce;
        ce.category = CompileError::Composition;
        ce.message  =
            "cyclic <def> reference: `" + name + "` is reachable "
            "from its own body (a self-referential def chain). A "
            "CADML <def> may not reference itself directly or "
            "transitively — the expansion would never terminate.";
        ce.source = dn.source;
        errors.push_back(std::move(ce));
    };

    bool reported = false;
    std::vector<std::pair<std::uint32_t, std::size_t>> stack;  // (node, edge idx)
    // Iterate start nodes in ascending node-index order (source order)
    // so the FIRST cycle reported is the same on every platform.
    // `graph` is an unordered_map; hash-iteration order would otherwise
    // make the error message platform-dependent when a file has more
    // than one independent cycle.
    std::vector<std::uint32_t> start_nodes;
    start_nodes.reserve(graph.size());
    for (const auto& kv : graph) start_nodes.push_back(kv.first);
    std::sort(start_nodes.begin(), start_nodes.end());
    for (const auto start : start_nodes) {
        if (reported) break;
        if (color.count(start)) continue;          // already Black
        color[start] = Gray;
        stack.emplace_back(start, 0);
        while (!stack.empty() && !reported) {
            auto& [u, ei] = stack.back();
            const auto& edges = graph[u];
            if (ei < edges.size()) {
                const auto v = edges[ei++];          // advance this frame's cursor
                const Color cv = color.count(v) ? color[v] : White;
                if (cv == Gray) {                    // back-edge → cycle
                    report_cycle(v);
                    reported = true;
                } else if (cv == White) {
                    color[v] = Gray;
                    stack.emplace_back(v, 0);
                }
                // Black → already fully explored, skip.
            } else {
                color[u] = Black;                    // all edges done
                stack.pop_back();
            }
        }
    }
}

// ─── Selector syntax validation (spec §13) ───────────────────────────
//
// Selector grammar is static, so its SYNTAX is validated here at compile
// time — a malformed `select` / `open` is a real, source-located error
// rather than something the engine discovers (and could only warn about)
// at render time. The worst-case failure mode was a bad selector
// silently falling back to "match everything"; rejecting it here
// removes that path entirely. Geometric outcomes (e.g. a well-formed selector
// that happens to match zero edges) remain engine-side warnings per
// spec §14.2.
void validate_selectors(const Document& doc, std::vector<CompileError>& errors) {
    auto err = [&](const std::string& msg, const SourceRange& src) {
        CompileError ce;
        ce.category = CompileError::Schema;
        ce.message  = msg;
        ce.source   = src;
        errors.push_back(std::move(ce));
    };

    // True iff `s` is the legacy shell keyword form: a non-empty list of
    // `start` / `end` tokens separated by spaces/commas.
    auto is_shell_keyword_form = [](const std::string& s) {
        std::size_t i = 0;
        bool any = false;
        auto is_sep = [](char c){ return c==','||c==' '||c=='\t'; };
        while (i < s.size()) {
            while (i < s.size() && is_sep(s[i])) ++i;
            const std::size_t ts = i;
            while (i < s.size() && !is_sep(s[i])) ++i;
            if (i > ts) {
                const auto tok = s.substr(ts, i - ts);
                if (tok != "start" && tok != "end") return false;
                any = true;
            }
        }
        return any;
    };

    for (const auto& n : doc.nodes) {
        if (n.dead) continue;
        if (n.type == NodeType::Fillet || n.type == NodeType::Chamfer) {
            const std::string& sel = (n.type == NodeType::Fillet)
                ? std::get<FilletAttrs>(n.attrs).select
                : std::get<ChamferAttrs>(n.attrs).select;
            const char* who = (n.type == NodeType::Fillet) ? "fillet" : "chamfer";
            auto sp = parse_selector(sel);
            if (!sp.ok) {
                err(std::string(who) + " select: " + sp.error, n.source);
            } else if (sp.selector.is_face()) {
                err(std::string(who) + " select expects an edge selector "
                    "(edge:…) or `all`, not a face selector", n.source);
            }
        } else if (n.type == NodeType::Shell) {
            const std::string& open = std::get<ShellAttrs>(n.attrs).open;
            if (open.empty()) continue;
            if (is_shell_keyword_form(open)) continue;   // legacy start/end
            auto sp = parse_selector(open);
            if (!sp.ok) {
                err(open.find(':') != std::string::npos
                        ? "shell open: " + sp.error
                        : "shell open=\"" + open + "\": write `start`, `end`,"
                          " `start end` or a face such as `face:normal=+z`",
                    n.source);
            } else if (sp.selector.is_all()) {
                err("shell open=\"all\" is invalid — it would remove every "
                    "face and leave nothing", n.source);
            } else if (sp.selector.is_edge()) {
                err("shell open expects a face selector (face:…) or the "
                    "`start`/`end` keywords, not an edge selector", n.source);
            }
        }
    }
}

}  // namespace

// ─── Public API ──────────────────────────────────────────────────────

namespace {

// A part or an assembly of nothing but params, ports and connections.
void check_parts_build(const Document& doc, const detail::Modules& modules,
                       detail::Diagnostics out) {
    for (const auto& [file, m] : modules) {
        for (const auto& [name, idx] : m.exports) {
            const auto& part = doc.nodes[idx];
            const bool assembly = part.type == NodeType::Assembly;
            bool builds = false;
            for (const auto& c : doc.children(idx)) {
                builds |= c.type != NodeType::Param && c.type != NodeType::Port &&
                          c.type != NodeType::Connect;
            }
            if (builds) continue;
            detail::report_by_version(out, modules, file, CompileError::Schema,
                std::string(assembly ? "<assembly" : "<part") + " name=\"" +
                name + "\"> holds no geometry; put " +
                (assembly ? "an instance of a part"
                          : "a solid such as an <extrude>, or an instance,") +
                " in it", part.source);
        }
    }
}

// Parse the entry source into `result.document`, forwarding parse errors.
// Returns false (with errors populated) if parsing failed.
bool parse_entry(CompileResult& result, std::string_view source,
                 const CompileOptions& opts) {
    auto parsed = parse(source, /*file_id=*/0);
    for (auto& e : parsed.errors) result.errors.push_back(from_parser(e));
    for (auto& w : parsed.warnings) result.warnings.push_back(from_parser(w));
    if (!parsed.ok()) return false;
    // Per spec §15.3: the compiler accepts every spec version it
    // implements (patch-level refinements included — patch releases add
    // no vocabulary) and rejects any other declaration so a future file
    // written against a newer spec can't silently parse under older
    // semantics. Each file is still *validated* against its own declared
    // version's reserved set (§15.2) — acceptance here only gates
    // recognition. (Empty version is already rejected by the parser when
    // the file has any content; that case won't reach here.)
    if (!parsed.document.meta.version.empty() &&
        !is_supported_spec_version(parsed.document.meta.version)) {
        CompileError ce;
        ce.category = CompileError::Schema;
        ce.message  = "unrecognized spec version `" +
            parsed.document.meta.version +
            "` — this compiler implements " +
            supported_spec_versions_text() + " (see spec §15.3)";
        ce.source = {};
        result.errors.push_back(std::move(ce));
        return false;
    }
    if (parsed.document.exports.empty()) {
        result.errors.push_back({ CompileError::Schema,
            "the file has no <part> and no <assembly>, so there is nothing to"
            " build or import", { 0, 1, 1 } });
        return false;
    }
    result.document = std::move(parsed.document);
    for (const auto& [name, value] : opts.params) {
        auto& params = result.document.params;
        const auto it = std::find_if(params.begin(), params.end(),
            [&](const ParamDecl& p) { return p.name == name; });
        if (it == params.end()) {
            std::string known;
            for (const auto& p : params) known += " `" + p.name + "`";
            result.errors.push_back({ CompileError::Validation,
                "`" + name + "` is not a param of the entry file, which " +
                (known.empty() ? "declares none" : "declares" + known), {} });
            continue;
        }
        // The same rules as for the value written in the file.
        if (const auto problem = check_expression(value)) {
            result.errors.push_back({ CompileError::Validation,
                "`" + name + "=" + value + "`: " + problem->message, it->source });
            continue;
        }
        it->value_expr = value;
    }
    // Ranges are checked on the values, whichever way they are written.
    ExpressionEvaluator e;
    for (const auto& p : result.document.params) {
        std::vector<ExpressionError> errs;
        const auto v = e.evaluate_number(p.value_expr, p.source, errs);
        if (!v) continue;
        e.set_param(p.name, *v);
        const bool passed = std::any_of(opts.params.begin(), opts.params.end(),
            [&](const auto& given) { return given.first == p.name; });
        if (passed && ((p.min && *v < *p.min) || (p.max && *v > *p.max))) {
            result.errors.push_back({ CompileError::Validation,
                "`" + p.name + "=" + p.value_expr + "` is outside the range"
                " the param declares", p.source });
        }
    }
    return result.ok();
}

// Seed the entry as source_files[0] — UNLESS parse() already populated
// source_files from a <sources> block (a .fcadml round-trip), in which
// case the original table is preserved so src= back-references keep
// pointing at the user-authored paths. `entry_key` is the path recorded
// for the entry in the <sources> table.
void seed_entry_source(CompileResult& result, std::string_view source,
                        std::string_view entry_key) {
    if (result.document.source_files.empty()) {
        SourceFile entry_sf;
        entry_sf.id   = 0;
        entry_sf.path = std::string(entry_key);
        entry_sf.hash = content_hash(source);
        entry_sf.version = result.document.meta.version;
        result.document.source_files = { entry_sf };
    }
}

// The provider-independent lowering pipeline: everything from the
// param-snapshot through serialization. Shared by compile_string
// (filesystem) and compile_in_memory (in-memory) — they differ only in
// HOW imports were resolved before this runs, not in what happens after.
void run_lowering(CompileResult& result, const CompileOptions& opts,
                   detail::ParamsByFile scopes, detail::Modules modules) {
    const detail::Diagnostics out{ result.errors, result.warnings };
    modules[0].version = spec_version_from_string(result.document.meta.version);
    modules[0].mm_per_unit =
        units_to_mm_scale(result.document.meta.units).value_or(1);

    // Every name in the merged document must stay coherent under the
    // entry's declared spec version (§15.2/§15.3) — checked before
    // unrolling so each offending site is reported once, not per clone.
    check_entry_spec_vocabulary(result.document, modules, result.errors);
    const bool vocabulary_ok = result.ok();
    check_parts_build(result.document, modules, out);

    // Files are namespaces: settle what every name means while each file's
    // names are still its own.
    detail::check_duplicate_names(result.document, modules, out);
    if (vocabulary_ok) detail::resolve_names(result.document, modules, out);
    const bool names_ok = result.ok();

    // Capture entry-file params before hoisting moves them into the body.
    scopes[0] = result.document.params;
    detail::borrow_entry_params(result.document, modules, scopes,
                                result.warnings);
    detail::warn_changed_values(result.document, modules, scopes,
                                result.warnings);

    // <for> and <pattern> unrolling and script calls: the flat engine has
    // neither. Plain param refs are left symbolic for the engine.
    detail::evaluate_bodies(result.document, scopes, modules, out);

    // Assemblies — after unrolling so the compiler sees a flat instance list.
    if (names_ok) detail::compile_assemblies(result.document, scopes, modules, out);

    // Validate param min/max against instance overrides BEFORE hoisting,
    // while the entry's params are still the unmoved declaration list.
    validate_param_overrides(result.document, scopes, result.errors);
    detail::scale_imports(result.document, modules, result.warnings);

    hoist_params(result.document, scopes);
    if (result.ok()) check_param_ranges(result.document, scopes, modules, out);
    if (result.ok()) detail::check_undefined_params(result.document, modules, out);
    // An assembly that was not compiled still holds its mates.
    if (names_ok) check_unsupported_constructs(result.document, result.errors);

    // Reject self-referential / mutually-recursive defs at compile time
    // (the engine has a runtime depth guard too, but a source-located
    // compile error is the better authoring signal).
    check_def_cycles(result.document, result.errors);

    // Validate modifier selector syntax (spec §13) — a malformed
    // select/open is a real error, not a silent engine fallback.
    validate_selectors(result.document, result.errors);

    // A def used many times, or copied, says the same thing each time.
    for (auto* list : { &result.errors, &result.warnings }) {
        std::set<std::tuple<std::string, SourceFileId, std::uint32_t,
                            std::uint32_t>> seen;
        std::erase_if(*list, [&](const CompileError& d) {
            return !seen.emplace(d.message, d.source.file, d.source.line,
                                 d.source.column).second;
        });
    }
    if (!result.ok()) return;

    // The version of each file goes with the list of sources.
    if (!opts.include_source_map) {
        const auto entry = result.document.meta.version;
        const bool entry_old = spec_version_from_string(entry) < kSpecV04;
        for (const auto& f : result.document.source_files) {
            if (f.version.empty() ||
                (spec_version_from_string(f.version) < kSpecV04) == entry_old) continue;
            result.warnings.push_back({ CompileError::Schema,
                "`" + f.path + "` is version " + f.version + " and the entry"
                " file " + entry + ". Without its sources the output is read"
                " as " + entry + " throughout, and what is a warning here can"
                " be an error there. Keep the sources", {} });
            break;
        }
    }

    result.document.meta.compiled = true;
    SerializeOptions sopts;
    sopts.include_source_map = opts.include_source_map;
    result.flat_text = serialize(result.document, sopts);
}

}  // namespace

namespace {

// A file of one mistake repeated must not fill the screen: the first
// kMaxDiagnostics of each kind are kept and the rest counted.
CompileResult with_few_diagnostics(CompileResult result) {
    const auto cut = [](std::vector<CompileError>& list, const char* kind) {
        if (list.size() <= cadml::kMaxDiagnostics) return;
        CompileError more;
        more.category = list[cadml::kMaxDiagnostics].category;
        more.message = std::to_string(list.size() - cadml::kMaxDiagnostics) +
                       " more " + kind + " are not shown";
        list.resize(cadml::kMaxDiagnostics);
        list.push_back(std::move(more));
    };
    cut(result.errors, "errors");
    cut(result.warnings, "warnings");
    return result;
}

CompileResult compile_text(std::string_view source,
                           const fs::path& base_dir,
                           const CompileOptions& opts) {
    CompileResult result;
    if (!parse_entry(result, source, opts)) return result;
    seed_entry_source(result, source, "<entry>");

    detail::ParamsByFile scopes;
    detail::Modules modules;
    if (!base_dir.empty()) {
        // Filesystem-backed imports rooted at base_dir. The entry itself
        // was supplied as `source` (not read through the provider), and
        // it lives at the root, so its imports resolve relative to "".
        FilesystemProvider provider{ base_dir };
        ImportContext ctx(
            spec_version_from_string(result.document.meta.version));
        ctx.source_files = result.document.source_files;
        merge_imports(result.document, ctx, provider, /*entry_dir_key=*/"");
        result.document.source_files = std::move(ctx.source_files);
        scopes = std::move(ctx.scopes);
        modules = std::move(ctx.modules);
        for (auto& e : ctx.errors)   result.errors.push_back(std::move(e));
        for (auto& w : ctx.warnings) result.warnings.push_back(std::move(w));
        resolve_stl_imports(result.document, provider,
                             result.document.source_files, result.errors);
        resolve_texture_refs(result.document, provider,
                              result.document.source_files, result.errors);
    } else if (!result.document.imports.empty()) {
        // Single-file mode: imports declared but nowhere to resolve them.
        CompileError e;
        e.category = CompileError::Import;
        e.message  = "import directives present but no base directory"
                     " supplied — use compile_file, compile_in_memory,"
                     " or pass base_dir";
        result.errors.push_back(std::move(e));
        return result;
    } else {
        // Single-file mode: an <stl src> is the same kind of external
        // reference as an import — with no base directory it can never
        // be resolved, so fail here (where the author can fix it) rather
        // than compiling clean and rendering an empty mesh at eval.
        for (const auto& n : result.document.nodes) {
            if (n.dead || n.type != NodeType::Stl) continue;
            const auto& a = std::get<StlAttrs>(n.attrs);
            if (a.src.empty() || !a.data.empty()) continue;
            CompileError e;
            e.category = CompileError::Import;
            e.message  = "stl: `src=\"" + a.src + "\"` cannot be resolved"
                         " — no base directory supplied; use compile_file,"
                         " compile_in_memory, or pass base_dir (or embed"
                         " the mesh as base64 `data`)";
            e.source = n.source;
            result.errors.push_back(std::move(e));
        }
        for (const auto& n : result.document.nodes) {
            const TextureAttrs* t = texture_attrs_of(n);
            if (!t || t->src.empty() || !t->data.empty()) continue;
            if (spec_version_from_string(result.document.meta.version)
                    < kSpecV03) continue;   // the spec gate reports this one
            CompileError e;
            e.category = CompileError::Import;
            e.message  = "texture: `texture=\"" + t->src + "\"` cannot be"
                         " resolved — no base directory supplied; use"
                         " compile_file, compile_in_memory, or pass base_dir"
                         " (or embed the image as base64 `texture-data`)";
            e.source = n.source;
            result.errors.push_back(std::move(e));
        }
        if (!result.ok()) return result;
    }

    if (modules.empty()) describe_file(result.document, 0, 0, modules);
    run_lowering(result, opts, std::move(scopes), std::move(modules));
    return result;
}

}  // namespace

CompileResult compile_string(std::string_view source,
                              const fs::path& base_dir,
                              const CompileOptions& opts) {
    return with_few_diagnostics(compile_text(source, base_dir, opts));
}

namespace {

CompileResult compile_files(const std::vector<InMemoryFile>& files,
                                 std::string_view entry_path,
                                 const CompileOptions& opts) {
    CompileResult result;

    InMemoryProvider provider{ files };
    const std::string entry_key = normalize_key(entry_path);

    const auto entry_src = provider.read(entry_key);
    if (!entry_src.contents) {
        CompileError e;
        e.category = CompileError::Import;
        if (entry_src.too_large) {
            e.message = "entry file `" + std::string(entry_path) +
                "` exceeds the " +
                std::to_string(cadml::kMaxSourceBytes) +
                "-byte source-size limit";
        } else {
            e.message = "entry file `" + std::string(entry_path) +
                "` is not among the provided in-memory files";
        }
        result.errors.push_back(std::move(e));
        return result;
    }

    if (!parse_entry(result, *entry_src.contents, opts)) return result;
    seed_entry_source(result, *entry_src.contents, entry_key);

    ImportContext ctx(
        spec_version_from_string(result.document.meta.version));
    const std::string root = dir_key_of(entry_key);
    if (ctx.entry_spec >= kSpecV04) provider.set_root(root);
    ctx.source_files = result.document.source_files;
    // Register the entry as file 0 in both maps so a self-import or a
    // diamond back to the entry is detected / reuses id 0.
    ctx.visited.insert(entry_key);
    ctx.visited_real.insert(entry_src.real.empty() ? entry_key
                                                   : entry_src.real);
    ctx.seen.emplace(entry_key, static_cast<SourceFileId>(0));
    merge_imports(result.document, ctx, provider, root);
    result.document.source_files = std::move(ctx.source_files);
    for (auto& e : ctx.errors)   result.errors.push_back(std::move(e));
    for (auto& w : ctx.warnings) result.warnings.push_back(std::move(w));
    resolve_stl_imports(result.document, provider,
                         result.document.source_files, result.errors);
    resolve_texture_refs(result.document, provider,
                          result.document.source_files, result.errors);

    // Older entries could always reach them here, though not on a disk.
    provider.set_root(root);
    for (const auto& f : result.document.source_files) {
        if (f.id == 0 || ctx.entry_spec >= kSpecV04 || !provider.outside(f.path)) continue;
        result.warnings.push_back({ CompileError::Import,
            "`" + f.path + "` is imported from outside the entry file's"
            " folder; this is an error from version 0.4", { f.id, 1, 1 } });
    }

    run_lowering(result, opts, std::move(ctx.scopes), std::move(ctx.modules));
    return result;
}

}  // namespace

CompileResult compile_in_memory(const std::vector<InMemoryFile>& files,
                                 std::string_view entry_path,
                                 const CompileOptions& opts) {
    return with_few_diagnostics(compile_files(files, entry_path, opts));
}

CompileResult compile_file(const fs::path& entry, const CompileOptions& opts) {
    CompileResult result;
    if (!fs::exists(entry)) {
        CompileError e;
        e.category = CompileError::Parse;
        e.message  = "cannot find entry file: " + entry.string();
        result.errors.push_back(std::move(e));
        return result;
    }
    // A link must not pass another kind of file off as a document: parse
    // errors quote what they read. A name without an extension
    // (`/dev/stdin`) promises nothing, so it may lead anywhere.
    std::error_code link_ec;
    const auto target = fs::weakly_canonical(entry, link_ec);
    const bool same_kind = link_ec
        ? free_of_links(entry.parent_path(), entry.filename())
        : same_extension(target, entry);
    if (entry.has_extension() && !same_kind) {
        CompileError e;
        e.category = CompileError::Import;
        e.message  = "entry file `" + entry.string() +
            "` is a link to another kind of file";
        result.errors.push_back(std::move(e));
        return result;
    }
    bool too_large = false;
    const auto content_opt = read_file_to_string(entry, &too_large);
    if (!content_opt) {
        CompileError e;
        e.category = CompileError::Import;
        if (too_large) {
            e.message = "entry file `" + entry.string() +
                "` exceeds the " +
                std::to_string(cadml::kMaxSourceBytes) +
                "-byte source-size limit";
        } else {
            e.message = "cannot read entry file: " + entry.string();
        }
        result.errors.push_back(std::move(e));
        return result;
    }
    const auto& content = *content_opt;

    // Resolve the entry path to an absolute form before deriving the
    // import base directory. For a bare relative entry like
    // `cadmlc bolt.cadml`, fs::path::parent_path() returns "" and
    // compile_string then refuses every import with "no base_dir".
    // weakly_canonical anchors the relative entry to the current
    // working directory, so `./bolt.cadml` and `bolt.cadml` resolve
    // the same way an absolute path always did.
    std::error_code ec;
    auto canonical_entry = fs::weakly_canonical(entry, ec);
    if (ec) canonical_entry = fs::absolute(entry, ec);
    auto base_dir = canonical_entry.parent_path();
    if (base_dir.empty()) base_dir = fs::current_path();

    result = compile_string(content, base_dir, opts);

    // Replace the synthetic "<entry>" path with the real filename. Compiled
    // input brings its own table, which still names the original sources.
    if (!result.document.source_files.empty() &&
        result.document.source_files[0].path == "<entry>") {
        result.document.source_files[0].path =
            entry.filename().generic_string();
        // Re-emit if source map is enabled (path went into the output).
        if (opts.include_source_map) {
            SerializeOptions sopts;
            sopts.include_source_map = true;
            result.flat_text = serialize(result.document, sopts);
        }
    }
    return result;
}

}  // namespace cadml::compile
