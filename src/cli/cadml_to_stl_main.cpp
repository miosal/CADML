// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/engine/flat_stl.hpp>

#include "cli_common.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>

namespace cli = cadml::cli;

namespace {

const char* const kUsage =
    "cadmlstl - export a design as binary STL\n"
    "\n"
    "Usage: cadmlstl <entry.cadml> -o <out.stl> [options]\n"
    "\n"
    "  -o PATH             Where to write the STL (required)\n"
    "  --header TEXT       80-byte STL header (default \"CADML\")\n"
    "  -p, --part NAME     Export only this part (repeatable; default: all,\n"
    "                      merged)\n";

int tool(cli::Args& args) {
    std::filesystem::path entry, output;
    std::string header = "CADML";
    std::vector<std::string> only;
    cadml::compile::CompileOptions opts;
    while (args.next()) {
        if (args.is("-o"))                  output = args.value();
        else if (args.is("--header"))       header = args.value();
        else if (args.is("-p", "--part"))   only.push_back(args.value());
        else if (!args.shared_option(opts)) args.positional(entry);
    }
    if (output.empty()) throw cli::UsageError{ "-o <out.stl> is required" };
    // Readers take a file that begins with "solid" for a text STL.
    const auto text = header.substr(std::min(header.find_first_not_of(" \t"),
                                             header.size()));
    if (text.size() >= 5 && std::equal(text.begin(), text.begin() + 5, "solid",
            [](unsigned char a, char b) { return std::tolower(a) == b; })) {
        throw cli::UsageError{ "--header may not begin with `solid`: readers"
                               " would take the file for a text STL" };
    }

    cli::Design design;
    if (!cli::load(entry, opts, design)) return cli::kExitDesign;

    if (!only.empty()) {
        cadml::engine::FlatEvalResult kept;
        for (const auto& name : only) {
            kept.parts.push_back(*design.parts(name).front());
        }
        design.eval = std::move(kept);
    }
    try {
        cadml::engine::write_stl_binary(
            design.eval, output, header,
            cadml::engine::stl_scale(design.compile.document));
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
