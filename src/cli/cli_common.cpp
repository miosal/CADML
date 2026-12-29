// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include "cli_common.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iostream>

namespace fs = std::filesystem;

namespace cadml::cli {

const char* category_name(compile::CompileError::Category c) {
    using compile::CompileError;
    switch (c) {
        case CompileError::Parse:       return "parse";
        case CompileError::Schema:      return "schema";
        case CompileError::Vocabulary:  return "vocabulary";
        case CompileError::Import:      return "import";
        case CompileError::Validation:  return "validation";
        case CompileError::Composition: return "composition";
        case CompileError::Lua:         return "lua";
        case CompileError::Internal:    return "internal";
    }
    return "unknown";
}

std::string Args::value() {
    const std::string option(arg());
    if (!next()) throw UsageError{ option + " needs a value" };
    return std::string(arg());
}

double Args::number() {
    const std::string option(arg());
    const auto text = value();
    const auto v = parse_double_strict(text);
    if (!v) throw UsageError{ option + " needs a number, not `" + text + "`" };
    return *v;
}

bool Args::shared_option(compile::CompileOptions& opts) {
    if (!is("--param")) return false;
    const auto text = value();
    const auto eq = text.find('=');
    if (eq == std::string::npos || eq == 0 || eq + 1 == text.size()) {
        throw UsageError{ "--param needs name=value, not `" + text + "`" };
    }
    opts.params.emplace_back(text.substr(0, eq), text.substr(eq + 1));
    return true;
}

void Args::positional(fs::path& entry) {
    const std::string text(arg());
    if (!text.empty() && text[0] == '-') {
        throw UsageError{ "unknown option `" + text + "`" };
    }
    if (!entry.empty()) {
        throw UsageError{ "unexpected argument `" + text + "`" };
    }
    entry = text;
}

const char* const kSharedUsage =
    "  --param NAME=VALUE  Use VALUE for a param of the entry file, in place\n"
    "                      of the value the file gives (repeatable)\n"
    "  -h, --help          Show this help\n"
    "\n"
    "Exit: 0 fine, 1 the design has errors, 2 the tool was used wrongly.\n";

int run(int argc, char** argv, const char* usage, int (*tool)(Args&)) {
    // An exception that cannot be caught, such as one thrown across Lua's
    // C frames, still ends with a message and an exit code.
    std::set_terminate([] {
        try {
            if (const auto e = std::current_exception()) std::rethrow_exception(e);
            std::fputs("error: the tool stopped unexpectedly\n", stderr);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "error: %s\n", printable(e.what()).c_str());
        } catch (...) {
            std::fputs("error: unrecognised exception\n", stderr);
        }
        std::_Exit(kExitDesign);
    });
    try {
        for (int i = 1; i < argc; ++i) {
            const std::string_view arg = argv[i];
            if (arg == "-h" || arg == "--help") {
                std::cout << usage << kSharedUsage;
                return kExitOk;
            }
        }
        Args args(argc, argv);
        const int code = tool(args);
        std::cout.flush();
        return code;
    } catch (const UsageError& e) {
        std::cerr << "error: " << printable(e.message) << "\n\n" << usage << kSharedUsage;
        return kExitUsage;
    } catch (const std::exception& e) {
        std::cerr << "error: " << printable(e.what()) << "\n";
    } catch (...) {
        std::cerr << "error: unrecognised exception\n";
    }
    return kExitDesign;
}

std::string location(const Document& doc, const fs::path& entry,
                     SourceRange source) {
    if (!source.valid()) return {};
    fs::path file = entry;
    if (source.file < doc.source_files.size()) {
        file = (entry.parent_path() / doc.source_files[source.file].path)
                   .lexically_normal();
    }
    return file.generic_string() + ":" + std::to_string(source.line) + ":" +
           std::to_string(source.column);
}

void report(std::string_view severity, std::string_view category,
            std::string_view message, std::string_view where) {
    if (!where.empty()) std::cerr << printable(where) << ": ";
    std::cerr << severity;
    if (!category.empty()) std::cerr << "[" << category << "]";
    std::cerr << ": " << printable(message) << "\n";
}

std::string Design::fixed(double v, int power, int decimals_in_mm) const {
    const double scale = units_to_mm_scale(units).value_or(1.0);
    const int decimals = decimals_in_mm +
        static_cast<int>(std::ceil(power * std::log10(scale) - 1e-9));
    // -1e-15 would print as -0.000.
    if (std::fabs(v) < 0.5 * std::pow(10.0, -decimals)) v = 0;
    char buf[352];      // the largest double has 309 digits
    std::snprintf(buf, sizeof(buf), "%.*f", decimals, v);
    return buf;
}

std::vector<const engine::FlatEvalResult::Part*> Design::parts(
    std::string_view only) const {
    std::vector<const engine::FlatEvalResult::Part*> out;
    std::string known;
    for (const auto& p : eval.parts) {
        if (only.empty() || p.name == only) out.push_back(&p);
        known += (known.empty() ? "`" : ", `") + p.name + "`";
    }
    if (out.empty()) {
        throw UsageError{ "no part named `" + std::string(only) + "`; " +
                          entry.generic_string() + " has " + known };
    }
    return out;
}

bool load(const fs::path& entry, const compile::CompileOptions& opts,
          Design& out, bool evaluate) {
    if (entry.empty()) throw UsageError{ "no input file" };
    if (!fs::is_regular_file(entry)) {
        throw UsageError{ "cannot find `" + entry.generic_string() + "`" };
    }
    out.entry = entry;
    out.compile = compile::compile_file(entry, opts);
    const auto& doc = out.compile.document;
    for (const auto& w : out.compile.warnings) {
        report("warning", category_name(w.category), w.message,
               location(doc, entry, w.source));
    }
    for (const auto& e : out.compile.errors) {
        report("error", category_name(e.category), e.message,
               location(doc, entry, e.source));
    }
    if (!out.compile.ok()) return false;
    out.units = doc.meta.units.empty() ? std::string("mm") : doc.meta.units;
    if (!evaluate) return true;

    out.eval = engine::evaluate_flat(doc);
    if (out.eval.ok() && out.eval.parts.empty()) {
        out.eval.errors.push_back({ "the design has no <part>, so there is"
                                    " nothing to build", {} });
    }
    for (const auto& w : out.eval.warnings) {
        report("warning", "engine", w.message, location(doc, entry, w.source));
    }
    for (const auto& e : out.eval.errors) {
        report("error", "engine", e.message, location(doc, entry, e.source));
    }
    return out.eval.ok();
}

void write_file(const fs::path& path, std::string_view bytes) {
    std::ofstream f(path, std::ios::binary);
    f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    f.close();
    if (!f) {
        throw UsageError{ "cannot write `" + path.generic_string() + "`" };
    }
}

}  // namespace cadml::cli
