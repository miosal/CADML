// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include "cli_common.hpp"

#include <cstdio>

namespace cli = cadml::cli;

namespace {

const char* const kUsage =
    "cadmlcheck - check a design\n"
    "\n"
    "Reports what the compiler and the engine report, parts that are not\n"
    "closed solids or are in loose pieces, and parts that overlap. The\n"
    "instances of an <assembly> are compared with each other.\n"
    "\n"
    "Usage: cadmlcheck <entry.cadml> [options]\n"
    "\n"
    "  --min-gap LENGTH    Also report parts closer than LENGTH (document\n"
    "                      units), and those that touch, whose gap elsewhere\n"
    "                      is not measured\n"
    "  --tolerance VOLUME  Overlap to accept, in place of the file's\n"
    "                      interference-tolerance (0.01mm3, 1cm3, 1)\n"
    "  --strict            Fail on warnings as well\n"
    "  -q, --quiet         Print only the findings, not the summary\n";

int tool(cli::Args& args) {
    std::filesystem::path entry;
    bool quiet = false, strict = false;
    cli::CheckOptions check;
    cadml::compile::CompileOptions opts;
    while (args.next()) {
        if (args.is("-q", "--quiet"))    quiet = true;
        else if (args.is("--strict"))    strict = true;
        else if (args.is("--tolerance")) check.tolerance = args.value();
        else if (args.is("--min-gap")) {
            check.min_gap = args.number();
            if (check.min_gap <= 0) {
                throw cli::UsageError{ "--min-gap needs a length above 0" };
            }
        }
        else if (!args.shared_option(opts)) args.positional(entry);
    }

    cli::Design design;
    if (!cli::load(entry, opts, design)) {
        if (!quiet) {
            std::printf("\nFAILED - %zu error(s), %zu warning(s)\n",
                        design.compile.errors.size() + design.eval.errors.size(),
                        design.warnings());
        }
        return cli::kExitDesign;
    }

    const auto n = cli::check(design, check);
    const bool failed = n.failed() || (strict && n.warnings > 0);
    if (!quiet) {
        std::printf("\n%s - %zu error(s), %zu warning(s),"
                    " %zu interference report(s)",
                    n.failed() || n.warnings > 0 ? "ISSUES" : "OK",
                    n.errors, n.warnings, n.interference);
        if (check.min_gap > 0) std::printf(", %zu gap report(s)", n.gaps);
        if (n.unmeasured > 0) std::printf(", %zu not measured", n.unmeasured);
        std::printf(", %zu part(s)\n", design.eval.parts.size());
    }
    return failed ? cli::kExitDesign : cli::kExitOk;
}

}  // namespace

int main(int argc, char** argv) { return cli::run(argc, argv, kUsage, tool); }
