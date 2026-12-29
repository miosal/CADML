// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include "cli_common.hpp"

#include <cstdio>
#include <iostream>

namespace cli = cadml::cli;

namespace {

const char* const kUsage =
    "cadmlbuild - compile a design and write it only if it checks clean\n"
    "\n"
    "Usage: cadmlbuild <entry.cadml> [-o <out.fcadml>] [options]\n"
    "\n"
    "  -o PATH             Write the flat file here (default: stdout)\n"
    "  --strip-sources     Leave out the <sources> table and src= attributes\n"
    "  --min-gap LENGTH    As cadmlcheck\n"
    "  --tolerance VOLUME  As cadmlcheck\n"
    "  --strict            Fail on warnings as well\n"
    "  -q, --quiet         Print only the findings, not the summary\n";

int tool(cli::Args& args) {
    std::filesystem::path entry, output;
    bool quiet = false, strict = false;
    cli::CheckOptions check;
    cadml::compile::CompileOptions opts;
    while (args.next()) {
        if (args.is("-q", "--quiet"))         quiet = true;
        else if (args.is("--strict"))         strict = true;
        else if (args.is("--strip-sources"))  opts.include_source_map = false;
        else if (args.is("-o"))               output = args.value();
        else if (args.is("--tolerance"))      check.tolerance = args.value();
        else if (args.is("--min-gap"))        check.min_gap = args.number();
        else if (!args.shared_option(opts))   args.positional(entry);
    }

    cli::Design design;
    cli::CheckCounts n;
    const bool loaded = cli::load(entry, opts, design);
    if (loaded) n = cli::check(design, check);
    else        n.errors = design.compile.errors.size() + design.eval.errors.size();

    // A flat file that hides an overlap would mislead whoever reads it, so
    // nothing is written unless every check is clean.
    if (!loaded || n.failed() || (strict && n.warnings > 0)) {
        if (!quiet) {
            std::printf("\nISSUES - %zu error(s), %zu warning(s),"
                        " %zu interference report(s) - no .fcadml written\n",
                        n.errors, loaded ? n.warnings : design.warnings(),
                        n.interference + n.gaps + n.unmeasured);
        }
        return cli::kExitDesign;
    }

    if (output.empty()) std::cout << design.compile.flat_text;
    else                cli::write_file(output, design.compile.flat_text);
    if (!quiet) {
        std::printf("\nOK - %zu part(s)%s%s\n", design.eval.parts.size(),
                    output.empty() ? " (.fcadml on stdout)" : ", wrote ",
                    output.generic_string().c_str());
    }
    return cli::kExitOk;
}

}  // namespace

int main(int argc, char** argv) { return cli::run(argc, argv, kUsage, tool); }
