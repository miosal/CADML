// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include "cli_common.hpp"

#include <iostream>

namespace cli = cadml::cli;

namespace {

const char* const kUsage =
    "cadmlc - compile a design to flat CADML\n"
    "\n"
    "Usage: cadmlc <entry.cadml> [-o <out.fcadml>] [options]\n"
    "\n"
    "  -o PATH             Write the flat file here (default: stdout)\n"
    "  --strip-sources     Leave out the <sources> table and src= attributes\n";

int tool(cli::Args& args) {
    std::filesystem::path entry, output;
    cadml::compile::CompileOptions opts;
    while (args.next()) {
        if (args.is("--strip-sources")) opts.include_source_map = false;
        else if (args.is("-o"))         output = args.value();
        else if (!args.shared_option(opts)) args.positional(entry);
    }

    cli::Design design;
    if (!cli::load(entry, opts, design, /*evaluate=*/false)) {
        return cli::kExitDesign;
    }
    if (output.empty()) std::cout << design.compile.flat_text;
    else                cli::write_file(output, design.compile.flat_text);
    return cli::kExitOk;
}

}  // namespace

int main(int argc, char** argv) { return cli::run(argc, argv, kUsage, tool); }
