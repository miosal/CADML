// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#pragma once

// What every command-line tool shares: reading arguments, loading a
// design, printing diagnostics, and the exit codes.

#include <cadml/compile/bundler.hpp>
#include <cadml/engine/flat_evaluator.hpp>
#include <cadml/text.hpp>

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace cadml::cli {

inline constexpr int kExitOk     = 0;
inline constexpr int kExitDesign = 1;   // the design has errors
inline constexpr int kExitUsage  = 2;   // the tool was used wrongly

// A mistake on the command line. `run` prints it and exits with kExitUsage.
struct UsageError {
    std::string message;
};

// Everything the tools echo from a file goes through this.
using cadml::printable;

// The command line, read left to right.
class Args {
public:
    Args(int argc, char** argv) : argc_(argc), argv_(argv) {}

    bool next() { return ++i_ < argc_; }
    std::string_view arg() const { return argv_[i_]; }
    bool is(std::string_view a, std::string_view b = {}) const {
        return arg() == a || (!b.empty() && arg() == b);
    }

    // The value that follows the current option.
    std::string value();
    double      number();

    // `--param name=value`, which every tool that opens a file accepts.
    bool shared_option(compile::CompileOptions& opts);

    // The current argument is not an option the tool knows: it is the
    // input file, or a mistake.
    void positional(std::filesystem::path& entry);

private:
    int    argc_;
    char** argv_;
    int    i_ = 0;
};

// Runs a tool: prints `usage` and the shared options for -h/--help, turns
// a UsageError into exit code 2 and any other exception into exit code 1.
// Every main() is one call to this.
int run(int argc, char** argv, const char* usage, int (*tool)(Args&));

// "path:line:column" for a place in the design, or "" if there is none.
// The document names its files relative to the entry; a compiled one names
// the file it was made from.
std::string location(const Document& doc, const std::filesystem::path& entry,
                     SourceRange source);

// The word for a category in a diagnostic: "parse", "import", ...
const char* category_name(compile::CompileError::Category c);

// One diagnostic line, on stderr:
//   path:line:column: severity[category]: message
void report(std::string_view severity, std::string_view category,
            std::string_view message, std::string_view where = {});

struct Design {
    std::filesystem::path   entry;
    compile::CompileResult  compile;
    engine::FlatEvalResult  eval;
    std::string             units;      // "mm" when the file names none

    std::size_t warnings() const {
        return compile.warnings.size() + eval.warnings.size();
    }
    // A number in the document's units, with the decimals that show a
    // micrometre, 0.001 mm^2 or 0.01 mm^3, whatever those units are.
    std::string length(double v) const { return fixed(v, 1, 3); }
    std::string area(double v) const { return fixed(v, 2, 3); }
    std::string volume(double v) const { return fixed(v, 3, 2); }

    // Every part, or only the one named. A name the design does not have
    // is a mistake on the command line.
    std::vector<const engine::FlatEvalResult::Part*> parts(
        std::string_view only = {}) const;

private:
    std::string fixed(double v, int power, int decimals_in_mm) const;
};

// Compiles `entry` and, unless `evaluate` is false, builds its parts,
// printing every diagnostic. False when the design has errors; a design
// that was built but has no parts is one of them.
bool load(const std::filesystem::path& entry,
          const compile::CompileOptions& opts, Design& out,
          bool evaluate = true);

// What cadmlcheck looks for once a design has loaded; cadmlbuild runs the
// same checks before it writes anything.
struct CheckOptions {
    std::string tolerance;      // overrides `interference-tolerance`
    double      min_gap = 0;    // 0: gaps are not measured
};

struct CheckCounts {
    std::size_t errors = 0;
    std::size_t warnings = 0;
    std::size_t interference = 0;
    std::size_t gaps = 0;
    std::size_t unmeasured = 0;     // pairs that touch, when a gap was asked for

    bool failed() const {
        return errors + interference + gaps + unmeasured > 0;
    }
};

// Prints what it finds. The counts include the design's own warnings.
CheckCounts check(const Design& design, const CheckOptions& opts);

// Writes a file the tool was asked for.
void write_file(const std::filesystem::path& path, std::string_view bytes);

}  // namespace cadml::cli
