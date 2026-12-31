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
    "cadmldiff - compare the parts of two designs\n"
    "\n"
    "Usage: cadmldiff <a.cadml> <b.cadml> [options]\n"
    "\n"
    "Parts are matched by name. `differs` is the volume that is in one of\n"
    "the two and not in the other, so a part is equal only if it is the\n"
    "same solid in the same place. --param applies to <b.cadml> only, so\n"
    "naming one file twice shows what a param changes. Exits 1 when the\n"
    "designs differ.\n"
    "\n"
    "  --rel-tol FRACTION  Differing volume to accept, as a fraction of the\n"
    "                      part's volume (default 1e-6)\n"
    "  --abs-tol VOLUME    or absolute, in units of <a.cadml> cubed\n"
    "                      (default 0)\n";

int tool(cli::Args& args) {
    std::filesystem::path path_a, path_b;
    double rel_tol = 1e-6, abs_tol = 0;
    cadml::compile::CompileOptions opts;
    while (args.next()) {
        if (args.is("--rel-tol"))           rel_tol = args.number();
        else if (args.is("--abs-tol"))      abs_tol = args.number();
        else if (args.shared_option(opts))  {}
        else args.positional(path_a.empty() ? path_a : path_b);
    }
    if (path_b.empty()) throw cli::UsageError{ "two input files are needed" };

    cli::Design a, b;
    if (!cli::load(path_a, {}, a) || !cli::load(path_b, opts, b)) {
        return cli::kExitDesign;
    }

    // Everything is compared and printed in A's units.
    const std::string& u = a.units;
    if (a.units != b.units) {
        const double scale = *cadml::units_to_mm_scale(b.units) /
                             *cadml::units_to_mm_scale(a.units);
        for (auto& p : b.eval.parts) {
            for (auto& v : p.mesh.vertices) v = v * scale;
        }
    }
    const std::string u3 = u + "3";

    auto delta = [&](double v) { return (v < 0 ? "" : "+") + a.volume(v); };

    const auto rep = cadml::engine::flat_diff(a.eval, b.eval);

    int added = 0, removed = 0, changed = 0, equal = 0;
    std::printf("%-30s  %-10s  %12s  %12s  %12s  %12s\n", "part", "status",
                ("vol_a (" + u3 + ")").c_str(), ("vol_b (" + u3 + ")").c_str(),
                "delta", "differs");
    for (const auto& e : rep.entries) {
        const char* status = "CHANGED";
        std::string differs = "-";
        if (e.in_a && !e.in_b)      { status = "REMOVED"; ++removed; }
        else if (!e.in_a && e.in_b) { status = "ADDED";   ++added; }
        else if (!e.comparable)     { status = "NOT SOLID"; ++changed; }
        else {
            differs = a.volume(e.differing_volume);
            const double tol = std::max(
                abs_tol, rel_tol * std::max(std::fabs(e.volume_a),
                                            std::fabs(e.volume_b)));
            if (e.differing_volume <= tol) { status = "equal"; ++equal; }
            else                           { ++changed; }
        }
        std::printf("%-30s  %-10s  %12s  %12s  %12s  %12s\n",
                    cli::printable(e.part).c_str(), status,
                    a.volume(e.volume_a).c_str(), a.volume(e.volume_b).c_str(),
                    delta(e.volume_b - e.volume_a).c_str(),
                    differs.c_str());
    }

    std::printf("\nTotals: %s -> %s %s (delta %s, %+.2f%%)\n",
                a.volume(rep.total_volume_a).c_str(),
                a.volume(rep.total_volume_b).c_str(), u3.c_str(),
                delta(rep.total_volume_b - rep.total_volume_a).c_str(),
                rep.total_volume_a > 0
                    ? 100.0 * (rep.total_volume_b - rep.total_volume_a) /
                        rep.total_volume_a
                    : 0.0);
    std::printf("Parts: %d equal, %d changed, %d added, %d removed\n",
                equal, changed, added, removed);
    return (changed + added + removed) > 0 ? cli::kExitDesign : cli::kExitOk;
}

}  // namespace

int main(int argc, char** argv) { return cli::run(argc, argv, kUsage, tool); }
