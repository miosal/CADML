// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/engine/flat_analysis.hpp>

#include "cli_common.hpp"

#include <cstdio>

namespace cli = cadml::cli;

namespace {

const char* const kUsage =
    "cadmlbounds - bounding box, sphere and cylinders of each part\n"
    "\n"
    "Usage: cadmlbounds <entry.cadml> [options]\n"
    "\n"
    "  -p, --part NAME     Only this part\n";

int tool(cli::Args& args) {
    std::filesystem::path entry;
    std::string only_part;
    cadml::compile::CompileOptions opts;
    while (args.next()) {
        if (args.is("-p", "--part"))        only_part = args.value();
        else if (!args.shared_option(opts)) args.positional(entry);
    }

    cli::Design design;
    if (!cli::load(entry, opts, design)) return cli::kExitDesign;

    // Values are in the document's units; the labels say which.
    const char* u = design.units.c_str();
    auto volume = [&](double v) {
        return "(volume " + design.volume(v) + " " + u + "^3)";
    };
    auto sizes = [&](double x, double y, double z) {
        return design.length(x) + " x " + design.length(y) + " x " +
               design.length(z) + " " + u;
    };
    auto point = [&](const auto& p) {
        return design.length(p[0]) + ", " + design.length(p[1]) + ", " +
               design.length(p[2]) + " " + u;
    };

    for (const auto* part : design.parts(only_part)) {
        const auto b = cadml::engine::flat_bounds(part->mesh);
        const double w = b.aabb_max[0] - b.aabb_min[0];
        const double h = b.aabb_max[1] - b.aabb_min[1];
        const double d = b.aabb_max[2] - b.aabb_min[2];
        const auto& half = b.principal_box_extents;
        const double r = b.sphere_radius;

        std::printf("Part: %s\n", cli::printable(part->name).c_str());
        std::printf("  AABB     min %s\n", point(b.aabb_min).c_str());
        std::printf("           max %s\n", point(b.aabb_max).c_str());
        std::printf("           size %s  %s\n", sizes(w, h, d).c_str(),
                    volume(w * h * d).c_str());
        std::printf("  principal_axes_box (PCA, NOT min-OBB)\n");
        std::printf("           centre %s\n",
                    point(b.principal_box_center).c_str());
        std::printf("           full extents %s  %s\n",
                    sizes(half[0] * 2, half[1] * 2, half[2] * 2).c_str(),
                    volume(b.principal_box_volume_mm3).c_str());
        for (int k = 0; k < 3; ++k) {
            const auto* axis = &b.principal_box_axes[3 * k];
            std::printf("           axis %d: %+.3f, %+.3f, %+.3f\n", k + 1,
                        axis[0], axis[1], axis[2]);
        }
        std::printf("  sphere   centre %s   radius %s %s  %s\n",
                    point(b.sphere_center).c_str(), design.length(r).c_str(),
                    u, volume(4.0 / 3.0 * 3.14159265358979323846 * r * r * r)
                           .c_str());
        for (int k = 0; k < 3; ++k) {
            std::printf("  cyl%c    radius %s %s   height %s %s   %s\n"
                        "          axis through %s (AABB midline)\n",
                        "XYZ"[k], design.length(b.cyl_radius[k]).c_str(), u,
                        design.length(b.cyl_height[k]).c_str(), u,
                        volume(b.cyl_volume[k]).c_str(),
                        point(b.cyl_axis_point[k]).c_str());
        }
        std::printf("\n");
    }
    return cli::kExitOk;
}

}  // namespace

int main(int argc, char** argv) { return cli::run(argc, argv, kUsage, tool); }
