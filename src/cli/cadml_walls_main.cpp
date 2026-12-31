// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/engine/flat_analysis.hpp>

#include "cli_common.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace cli = cadml::cli;

namespace {

const char* const kUsage =
    "cadmlwalls - wall thickness of each part\n"
    "\n"
    "Measures through the material, square to the surface, from the middle\n"
    "and the corners of every triangle. `min` is the thinnest wall sampled\n"
    "and `at` is where. Next to a sharp edge the thickness goes to zero,\n"
    "so read `min` together with `at`.\n"
    "\n"
    "Usage: cadmlwalls <entry.cadml> [options]\n"
    "\n"
    "  -p, --part NAME     Only this part\n"
    "  --max-samples N     Cast at most N rays per part (default: as many\n"
    "                      as take a few seconds; 0: all)\n";

// Every ray is tested against every triangle; this many tests take
// about ten seconds.
constexpr double kRayTests = 1e9;

int tool(cli::Args& args) {
    std::filesystem::path entry;
    std::string only_part;
    double max_samples = -1;
    cadml::compile::CompileOptions opts;
    while (args.next()) {
        if (args.is("-p", "--part")) only_part = args.value();
        else if (args.is("--max-samples")) {
            max_samples = args.number();
            if (max_samples < 0 || max_samples > 4e9 ||
                max_samples != std::floor(max_samples)) {
                throw cli::UsageError{ "--max-samples needs a whole number" };
            }
        }
        else if (!args.shared_option(opts)) args.positional(entry);
    }

    cli::Design design;
    if (!cli::load(entry, opts, design)) return cli::kExitDesign;

    cadml::engine::WallThicknessOptions wall;
    wall.hotspot_count = 1;
    const std::string& u = design.units;
    // A tenth of a micrometre, whatever the document's units.
    wall.min_thickness_mm = 1e-4 / cadml::units_to_mm_scale(u).value_or(1.0);

    std::printf("%-30s  %8s  %10s  %10s  %10s  %10s  %10s  %s\n",
                "part", "samples", ("min (" + u + ")").c_str(),
                ("p1 (" + u + ")").c_str(), ("p10 (" + u + ")").c_str(),
                "median", "mean", "min at");
    for (const auto* part : design.parts(only_part)) {
        const auto& p = *part;
        const double triangles = static_cast<double>(p.mesh.triangle_count());
        const double all = 4 * triangles;
        const double fit = std::floor(kRayTests / std::max(triangles, 1.0));
        const double limit = max_samples >= 0 ? max_samples
                           : all > fit       ? fit : 0;
        wall.max_samples = static_cast<std::uint32_t>(limit);
        const auto r = cadml::engine::flat_wall_thickness(p.mesh, wall);
        std::string at = "-";
        if (!r.hotspots.empty()) {
            const auto& xyz = r.hotspots[0].xyz;
            at = design.length(xyz[0]) + ", " + design.length(xyz[1]) + ", " +
                 design.length(xyz[2]);
        }
        std::printf("%-30s  %8llu  %10s  %10s  %10s  %10s  %10s  %s\n",
                    cli::printable(p.name).c_str(),
                    static_cast<unsigned long long>(r.samples),
                    design.length(r.min_mm).c_str(),
                    design.length(r.p1_mm).c_str(),
                    design.length(r.p10_mm).c_str(),
                    design.length(r.median_mm).c_str(),
                    design.length(r.mean_mm).c_str(),
                    at.c_str());
        if (limit > 0 && limit < all) {
            cli::report("warning", "",
                        "part `" + p.name + "`: " +
                        std::to_string(r.samples) + " of " +
                        std::to_string(static_cast<unsigned long long>(all)) +
                        " places were sampled, so a thin wall can have"
                        " been missed; --max-samples 0 samples all");
        }
        if (r.samples_with_no_hit > 0) {
            const bool closed =
                cadml::engine::flat_topology_adjacency(p.mesh).watertight;
            cli::report(closed ? "note" : "warning", "",
                        "part `" + p.name + "`: " +
                        std::to_string(r.samples_with_no_hit) + " of the"
                        " samples " +
                        (closed ? "lie on an edge too sharp to measure and"
                                  " are left out"
                                : "found no far side, because the part is"
                                  " not closed"));
        }
    }
    return cli::kExitOk;
}

}  // namespace

int main(int argc, char** argv) { return cli::run(argc, argv, kUsage, tool); }
