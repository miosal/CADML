// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/engine/flat_3mf.hpp>

#include "cli_common.hpp"

#include <cstdio>

namespace cli = cadml::cli;

namespace {

const char* const kUsage =
    "cadml3mf - export a design as 3MF\n"
    "\n"
    "Usage: cadml3mf <entry.cadml> -o <out.3mf> [options]\n"
    "\n"
    "  -o PATH             Where to write the 3MF (required)\n"
    "  --title TEXT        Title metadata (default: the entry's file name)\n"
    "  --units UNIT        mm, cm, m, in or ft, in place of the file's units\n";

int tool(cli::Args& args) {
    std::filesystem::path entry, output;
    cadml::engine::ThreeMfOptions out;
    std::string units;
    cadml::compile::CompileOptions opts;
    while (args.next()) {
        if (args.is("-o"))                  output = args.value();
        else if (args.is("--title"))        out.title = args.value();
        else if (args.is("--units"))        units = args.value();
        else if (!args.shared_option(opts)) args.positional(entry);
    }
    if (output.empty()) throw cli::UsageError{ "-o <out.3mf> is required" };

    cli::Design design;
    if (!cli::load(entry, opts, design)) return cli::kExitDesign;

    out.units = units.empty() ? design.units : units;
    if (out.title.empty()) out.title = entry.stem().string();
    try {
        cadml::engine::write_3mf(design.eval, output, out);
    } catch (const std::exception& e) {
        throw cli::UsageError{ e.what() };
    }

    std::size_t triangles = 0;
    for (const auto& p : design.eval.parts) triangles += p.mesh.triangle_count();
    std::printf("wrote %s - %zu triangles from %zu part(s)\n",
                output.generic_string().c_str(), triangles,
                design.eval.parts.size());
    return cli::kExitOk;
}

}  // namespace

int main(int argc, char** argv) { return cli::run(argc, argv, kUsage, tool); }
