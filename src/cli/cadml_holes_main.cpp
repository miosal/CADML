// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/engine/flat_analysis.hpp>

#include "cli_common.hpp"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <utility>

namespace cli = cadml::cli;

namespace {

const char* const kUsage =
    "cadmlholes - the round holes in each part\n"
    "\n"
    "Lists every hole an extruded <circle> cut, wherever it was written,\n"
    "once for each wall it went through, with the depth of material along\n"
    "the axis. The kind is what the finished part shows: `through`,\n"
    "`blind`, or `closed` for a cavity without a mouth. Holes drawn into a\n"
    "2D profile, revolved bores and notches that go less than half way\n"
    "round are not listed. A <circle> with few segments counts as round,\n"
    "across its corners; one that a transform stretched does not.\n"
    "\n"
    "Usage: cadmlholes <entry.cadml> [options]\n"
    "\n"
    "  --csv               Comma-separated output\n";

const char* kind(const cadml::engine::HoleEntry& e) {
    return e.through ? "through" : e.closed ? "closed" : "blind";
}

int tool(cli::Args& args) {
    std::filesystem::path entry;
    bool csv = false;
    cadml::compile::CompileOptions opts;
    while (args.next()) {
        if (args.is("--csv"))               csv = true;
        else if (!args.shared_option(opts)) args.positional(entry);
    }

    cli::Design design;
    if (!cli::load(entry, opts, design)) return cli::kExitDesign;
    const auto report =
        cadml::engine::flat_holes(design.compile.document, design.eval);
    auto at = [&](const auto& e, const char* between) {
        return design.length(e.at[0]) + between + design.length(e.at[1]) +
               between + design.length(e.at[2]);
    };
    const char* u = design.units.c_str();
    if (report.unread > 0) {
        cli::report("warning", "", std::to_string(report.unread) +
                    " <circle>(s) cut a surface that cannot be read as a"
                    " round hole; it is not listed");
    }

    if (csv) {
        std::printf("part,diameter_%s,depth_%s,kind,axis,x,y,z,node_id\n", u, u);
        for (const auto& e : report.entries) {
            std::printf("%s,%s,%s,%s,%s,%s,%u\n",
                        cli::printable(e.part_name).c_str(),
                        design.length(e.diameter).c_str(),
                        design.length(e.depth).c_str(),
                        kind(e),
                        e.axis.c_str(), at(e, ",").c_str(), e.node_id);
        }
        return cli::kExitOk;
    }
    if (report.entries.empty()) {
        std::printf("(no round holes found; holes drawn into a 2D profile and"
                    " revolved bores are not listed)\n");
        return cli::kExitOk;
    }

    const std::string dia = std::string("dia (") + u + ")";
    const std::string depth = std::string("depth (") + u + ")";
    std::printf("%-24s  %10s  %10s  %-7s  %-5s  %s\n", "part", dia.c_str(),
                depth.c_str(), "kind", "axis", "mouth at");
    // As printed, so that holes of one size count together.
    std::map<double, std::pair<std::string, int>> sizes;
    for (const auto& e : report.entries) {
        const std::string diameter = design.length(e.diameter);
        std::printf("%-24s  %10s  %10s  %-7s  %-5s  %s\n",
                    cli::printable(e.part_name).c_str(), diameter.c_str(),
                    design.length(e.depth).c_str(),
                    kind(e), e.axis.c_str(),
                    at(e, ", ").c_str());
        auto& size = sizes[std::strtod(diameter.c_str(), nullptr)];
        size.first = diameter;
        ++size.second;
    }
    std::printf("\n%zu hole(s) by diameter:\n", report.entries.size());
    for (const auto& [d, size] : sizes) {
        std::printf("  %8s %s  x %d\n", size.first.c_str(), u, size.second);
    }
    return cli::kExitOk;
}

}  // namespace

int main(int argc, char** argv) { return cli::run(argc, argv, kUsage, tool); }
