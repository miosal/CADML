// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org


#include <cadml/compile/bundler.hpp>
#include <cadml/engine/flat_evaluator.hpp>
#include <cadml/engine/flat_stl.hpp>
#include <cadml/engine/flat_3mf.hpp>
#include <cadml/text.hpp>

#include <emscripten/bind.h>
#include <emscripten/val.h>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace emscripten;

namespace {

// Plain result surfaced to JS as { ok, fcadml, errors, warnings }.
struct CompileOut {
    bool        ok = false;
    std::string fcadml;
    std::string errors;     // newline-joined
    std::string warnings;   // newline-joined
};

std::string join(const std::vector<cadml::compile::CompileError>& v) {
    std::string s;
    for (const auto& e : v) {
        if (!s.empty()) s += '\n';
        s += cadml::printable(e.message);   // one line each
    }
    return s;
}

CompileOut to_out(const cadml::compile::CompileResult& r) {
    CompileOut o;
    o.ok       = r.ok();
    o.fcadml   = r.ok() ? r.flat_text : std::string{};
    o.errors   = join(r.errors);
    o.warnings = join(r.warnings);
    return o;
}

// Copy raw bytes into a fresh JS Uint8Array (the `new Uint8Array(view)`
// copy happens before the local buffer is destroyed, so the returned
// array is safe — a typed_memory_view alone would dangle).
val to_uint8array(const std::string& bytes) {
    const val view = val(typed_memory_view(
        bytes.size(), reinterpret_cast<const std::uint8_t*>(bytes.data())));
    return val::global("Uint8Array").new_(view);
}

// A string argument. embind would throw a BindingError at the caller for
// anything else, so the bindings take a `val` and ask here.
std::string text(const val& argument, const std::string& name) {
    if (!argument.isString()) {
        throw std::runtime_error("`" + name + "` must be a string");
    }
    return argument.as<std::string>();
}

// Every binding runs inside one of these. An exception that left the
// module would reach the page as a bare WebAssembly.Exception without a
// message, so each is turned into the binding's own way of failing.
template <typename Run, typename Failed>
auto guarded(Run&& run, Failed&& failed) -> decltype(run()) {
    try {
        return run();
    } catch (const std::exception& e) {
        return failed(cadml::printable(e.what()));
    } catch (...) {
        return failed("unrecognised exception");
    }
}

CompileOut failed_compile(const std::string& why) {
    CompileOut o;
    o.errors = why;
    return o;
}

val no_bytes(const std::string&) { return val::null(); }

// The parts of a compiled design, or nothing if it has errors or no part.
std::optional<cadml::engine::FlatEvalResult> build(
    const cadml::compile::CompileResult& cr) {
    if (!cr.ok()) return std::nullopt;
    auto er = cadml::engine::evaluate_flat(cr.document);
    if (!er.ok() || er.parts.empty()) return std::nullopt;
    return er;
}

val stl_of(const cadml::compile::CompileResult& cr) {
    const auto er = build(cr);
    if (!er) return val::null();
    std::ostringstream os;
    cadml::engine::write_stl_binary(*er, os, "CADML",
                                    cadml::engine::stl_scale(cr.document));
    return to_uint8array(os.str());
}

val threemf_of(const cadml::compile::CompileResult& cr) {
    const auto er = build(cr);
    if (!er) return val::null();
    std::ostringstream os;
    cadml::engine::ThreeMfOptions opts;
    opts.units = cr.document.meta.units.empty() ? "mm" : cr.document.meta.units;
    cadml::engine::write_3mf(*er, os, opts);
    return to_uint8array(os.str());
}

// ── Single-file API ───────────────────────────────────────────────────

cadml::compile::CompileResult compile_source(const val& source) {
    return cadml::compile::compile_string(text(source, "source"));
}

CompileOut compileSource(const val& source) {
    return guarded([&] { return to_out(compile_source(source)); },
                   failed_compile);
}

val exportStlFromSource(const val& source) {
    return guarded([&] { return stl_of(compile_source(source)); },
                   no_bytes);
}

val export3mfFromSource(const val& source) {
    return guarded([&] { return threemf_of(compile_source(source)); }, no_bytes);
}

// ── Multi-file API (the InMemoryProvider path) ────────────────────────
//
// `jsFiles` is a JS array of { path, contents }. `entry` selects the
// entry within it. Imports resolve by lookup in the array — exactly the
// path a real WASM host (browser editor, playground) uses.

// A file's `contents` is a JS string (source text) or a Uint8Array
// (binary assets such as the PNG/JPEG a `<part texture="…">` names).
// Bytes are copied into a std::string, which is what the
// in-memory provider hands the bundler for `texture-data` inlining.
std::string marshal_contents(const val& contents) {
    if (contents.isString()) return contents.as<std::string>();
    if (contents.instanceof(val::global("Uint8Array"))) {
        const std::size_t n = contents["length"].as<std::size_t>();
        std::string bytes(n, '\0');
        if (n > 0) {
            val view = val(typed_memory_view(
                n, reinterpret_cast<std::uint8_t*>(bytes.data())));
            view.call<void>("set", contents);
        }
        return bytes;
    }
    throw std::runtime_error(
        "a file's `contents` must be a string or a Uint8Array");
}

std::vector<cadml::compile::InMemoryFile> marshal_files(const val& jsFiles) {
    const char* const shape = "files must be an array of { path, contents }";
    if (!jsFiles.isArray()) throw std::runtime_error(shape);
    std::vector<cadml::compile::InMemoryFile> files;
    const unsigned n = jsFiles["length"].as<unsigned>();
    files.reserve(n);
    for (unsigned i = 0; i < n; ++i) {
        const val f = jsFiles[i];
        if (f.isNull() || f.isUndefined() || !f["path"].isString()) {
            throw std::runtime_error(shape);
        }
        files.push_back({ f["path"].as<std::string>(),
                          marshal_contents(f["contents"]) });
    }
    return files;
}

cadml::compile::CompileResult compile_files(const val& jsFiles,
                                            const val& entry) {
    return cadml::compile::compile_in_memory(marshal_files(jsFiles),
                                             text(entry, "entry"));
}

CompileOut compileProject(const val& jsFiles, const val& entry) {
    return guarded(
        [&] { return to_out(compile_files(jsFiles, entry)); },
        failed_compile);
}

val exportStlFromProject(const val& jsFiles, const val& entry) {
    return guarded(
        [&] { return stl_of(compile_files(jsFiles, entry)); },
        no_bytes);
}

// ── Scene API ─────────────────────────────────────────────────────────
//
// One compile + one evaluation, surfaced per part so a renderer can
// give each top-level <part> its own colour and texture:
//
//   { ok, errors, warnings,
//     parts: [ { name, color, stl: Uint8Array,
//                texture: null | { mime, bytes: Uint8Array, scale } } ] }
//
// `stl` is that part alone, as a binary STL, and `texture.scale` the size
// of one tile, both in millimetres for a document of 0.4 or later and in
// the document's units for an older one, as the STL exports are.
// `texture.bytes` is the image file as-is (PNG or JPEG); CADML meshes
// carry no UVs, so the consumer maps the image by projection (triplanar
// in the reference viewers). On any failure `ok` is false, `errors` says
// why and `parts` is empty; warnings are reported either way.

std::string join_eval(const std::vector<cadml::engine::FlatEvalError>& v) {
    std::string s;
    for (const auto& e : v) {
        if (!s.empty()) s += '\n';
        s += cadml::printable(e.message);   // one line each
    }
    return s;
}

val failed_scene(const std::string& errors, const std::string& warnings = {}) {
    val out = val::object();
    out.set("ok", false);
    out.set("errors", errors);
    out.set("warnings", warnings);
    out.set("parts", val::array());
    return out;
}

val scene_of(const cadml::compile::CompileResult& cr) {
    std::string warnings = join(cr.warnings);
    if (!cr.ok()) return failed_scene(join(cr.errors), warnings);

    auto er = cadml::engine::evaluate_flat(cr.document);
    {
        const std::string w = join_eval(er.warnings);
        if (!w.empty()) warnings += (warnings.empty() ? "" : "\n") + w;
    }
    if (!er.ok()) return failed_scene(join_eval(er.errors), warnings);

    const double scale = cadml::engine::stl_scale(cr.document);
    val parts = val::array();
    for (auto& part : er.parts) {
        val jp = val::object();
        jp.set("name", part.name);
        jp.set("color", part.color);
        if (part.texture) {
            val jt = val::object();
            jt.set("mime",  part.texture->mime);
            jt.set("bytes", to_uint8array(part.texture->bytes));
            jt.set("scale", part.texture->scale * scale);
            jp.set("texture", jt);
        } else {
            jp.set("texture", val::null());
        }
        // write_stl_binary takes a whole result; give it this part
        // alone (moved, not copied: `er` is not used afterwards).
        cadml::engine::FlatEvalResult single;
        single.parts.push_back(std::move(part));
        std::ostringstream os;
        cadml::engine::write_stl_binary(single, os, "CADML", scale);
        jp.set("stl", to_uint8array(os.str()));
        parts.call<void>("push", jp);
    }
    val out = val::object();
    out.set("ok", true);
    out.set("errors", std::string{});
    out.set("warnings", warnings);
    out.set("parts", parts);
    return out;
}

val scene_failed(const std::string& why) { return failed_scene(why); }

val sceneFromSource(const val& source) {
    return guarded([&] { return scene_of(compile_source(source)); },
                   scene_failed);
}

val sceneFromProject(const val& jsFiles, const val& entry) {
    return guarded(
        [&] { return scene_of(compile_files(jsFiles, entry)); },
        scene_failed);
}

}  // namespace

EMSCRIPTEN_BINDINGS(cadml) {
    value_object<CompileOut>("CompileOut")
        .field("ok",       &CompileOut::ok)
        .field("fcadml",   &CompileOut::fcadml)
        .field("errors",   &CompileOut::errors)
        .field("warnings", &CompileOut::warnings);

    function("compileSource",        &compileSource);
    function("exportStlFromSource",  &exportStlFromSource);
    function("export3mfFromSource",  &export3mfFromSource);
    function("compileProject",       &compileProject);
    function("exportStlFromProject", &exportStlFromProject);
    function("sceneFromSource",      &sceneFromSource);
    function("sceneFromProject",     &sceneFromProject);
}
