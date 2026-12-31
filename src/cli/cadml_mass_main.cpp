// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/engine/flat_analysis.hpp>

#include "cli_common.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

namespace cli = cadml::cli;

namespace {

const char* const kUsage =
    "cadmlmass - volume, mass and inertia of each part\n"
    "\n"
    "Usage: cadmlmass <entry.cadml> [options]\n"
    "\n"
    "  -p, --part NAME     Only this part\n"
    "  --material NAME     steel, aluminum, brass, copper, titanium, lead,\n"
    "                      abs, pla, petg, nylon, wood-pine, wood-oak, water\n"
    "  --density VALUE     Density in g/cm^3, in place of --material\n"
    "  -t, --tensor        Print the full inertia tensors\n";

// Densities in g/cm^3. Values from common engineering references —
// these are nominal, not precision. Multiply by 1000 to get kg/m^3.
const std::map<std::string, double> kMaterials = {
    { "steel",     7.85 },
    { "aluminum",  2.70 },   { "aluminium", 2.70 },
    { "brass",     8.50 },
    { "copper",    8.96 },
    { "titanium",  4.51 },
    { "lead",     11.34 },
    { "abs",       1.05 },
    { "pla",       1.24 },
    { "petg",      1.27 },
    { "nylon",     1.14 },
    { "wood-pine", 0.50 },
    { "wood-oak",  0.75 },
    { "water",     1.00 },
};

int tool(cli::Args& args) {
    std::filesystem::path entry;
    std::string only_part;
    std::string material;
    double density_override = 0;     // g/cm^3
    bool full_tensor = false;
    cadml::compile::CompileOptions opts;
    while (args.next()) {
        if (args.is("-p", "--part"))        only_part = args.value();
        else if (args.is("--material"))     material = args.value();
        else if (args.is("--density"))      density_override = args.number();
        else if (args.is("-t", "--tensor")) full_tensor = true;
        else if (!args.shared_option(opts)) args.positional(entry);
    }

    // Resolve density (g/cm^3 -> kg/m^3).
    double density_kg_m3 = 0;
    if (density_override > 0) {
        density_kg_m3 = density_override * 1000.0;
    } else if (!material.empty()) {
        auto it = kMaterials.find(material);
        if (it == kMaterials.end()) {
            std::string known;
            for (const auto& kv : kMaterials) known += " " + kv.first;
            throw cli::UsageError{ "unknown material `" + material +
                                   "`; one of:" + known };
        }
        density_kg_m3 = it->second * 1000.0;
        std::printf("[material: %s, density %.2f g/cm^3]\n\n",
                    material.c_str(), it->second);
    }

    cli::Design design;
    if (!cli::load(entry, opts, design)) return cli::kExitDesign;

    // Resolve the document's units → mm scale once and hand it to the
    // mass-property library so volume / area / inertia all land in the
    // physical units their `_mm3` / `_mm2` / kg·mm² field names
    // advertise — regardless of whether the file declares `units mm`,
    // `units in`, `units m`, etc.
    const std::string doc_units = design.units;
    const auto unit_scale_opt = cadml::units_to_mm_scale(doc_units);
    if (!unit_scale_opt) {
        cli::report("error", "", "unknown `units " + doc_units + "`, so"
                    " volumes cannot be converted to mm");
        return cli::kExitDesign;
    }
    const double unit_to_mm = *unit_scale_opt;

    double total_mass_kg = 0;
    double total_volume_mm3 = 0;
    const auto parts = design.parts(only_part);
    for (const auto* part : parts) {
        const auto& p = *part;

        auto mp = cadml::engine::flat_mass_properties(
            p.mesh, density_kg_m3, unit_to_mm);
        total_mass_kg += mp.mass_kg;
        total_volume_mm3 += mp.volume_mm3;

        std::printf("Part: %s\n", cli::printable(p.name).c_str());
        std::printf("  triangles      %llu  (%llu degenerate)\n",
                    static_cast<unsigned long long>(p.mesh.triangle_count()),
                    static_cast<unsigned long long>(mp.degenerate_triangles));
        std::printf("  watertight     %s\n",
                    mp.is_watertight ? "yes"
                    : mp.volume_mm3 < 0 ? "no (inside out)"
                                        : "no (the surface is open)");
        std::printf("  volume         %.2f mm^3  (%.3f cm^3)  [document units: %s]\n",
                    mp.volume_mm3, mp.volume_mm3 * 1e-3, doc_units.c_str());
        std::printf("  surface area   %.2f mm^2\n", mp.surface_area_mm2);
        std::printf("  centre of mass %.3f, %.3f, %.3f mm\n",
                    mp.center_of_mass[0], mp.center_of_mass[1],
                    mp.center_of_mass[2]);
        if (mp.mass_kg > 0) {
            std::printf("  mass           %.3f g  (%.4f kg)\n",
                        mp.mass_kg * 1000.0, mp.mass_kg);
            std::printf("  weight         %.3f N  @9.81 m/s^2\n",
                        mp.mass_kg * 9.81);
        }
        // Inertia tensors, both about the local origin and (shifted)
        // about the centre of mass. Units depend on whether the
        // caller supplied a density:
        //   density supplied → kg·mm²
        //   no density       → mm⁵ (pure geometric moment integral)
        // Most engineering use wants the COM tensor; the origin tensor
        // is surfaced too so consumers that need it (joint frames,
        // mounting fixtures) don't have to redo the parallel-axis
        // shift themselves.
        auto extract = [](const std::array<double, 9>& I) {
            struct { double xx, yy, zz, xy, xz, yz; } r;
            r.xx = I[0]; r.yy = I[4]; r.zz = I[8];
            r.xy = I[1]; r.xz = I[2]; r.yz = I[5];
            return r;
        };
        const auto Io = extract(mp.inertia_origin);
        const auto Ic = extract(mp.inertia_com);
        const char* unit = (mp.density_kg_per_m3 > 0)
            ? "kg*mm^2" : "mm^5 (geometric, no density applied)";
        if (full_tensor) {
            std::printf("  inertia about local origin [%s]:\n", unit);
            std::printf("    [ %12.3e %12.3e %12.3e ]\n", Io.xx, Io.xy, Io.xz);
            std::printf("    [ %12.3e %12.3e %12.3e ]\n", Io.xy, Io.yy, Io.yz);
            std::printf("    [ %12.3e %12.3e %12.3e ]\n", Io.xz, Io.yz, Io.zz);
            std::printf("  inertia about COM [%s]:\n", unit);
            std::printf("    [ %12.3e %12.3e %12.3e ]\n", Ic.xx, Ic.xy, Ic.xz);
            std::printf("    [ %12.3e %12.3e %12.3e ]\n", Ic.xy, Ic.yy, Ic.yz);
            std::printf("    [ %12.3e %12.3e %12.3e ]\n", Ic.xz, Ic.yz, Ic.zz);
        } else {
            auto off_max = [](const auto& I) {
                return std::max({ std::fabs(I.xy), std::fabs(I.xz),
                                  std::fabs(I.yz) });
            };
            std::printf("  inertia about local origin (diag)"
                        " Ixx=%.3e Iyy=%.3e Izz=%.3e [%s]\n",
                        Io.xx, Io.yy, Io.zz, unit);
            std::printf("    max off-diagonal magnitude: %.3e\n", off_max(Io));
            std::printf("  inertia about COM             (diag)"
                        " Ixx=%.3e Iyy=%.3e Izz=%.3e [%s]\n",
                        Ic.xx, Ic.yy, Ic.zz, unit);
            std::printf("    max off-diagonal magnitude: %.3e\n", off_max(Ic));
        }
        std::printf("\n");
    }

    if (parts.size() > 1) {
        std::printf("Total volume %.2f mm^3 (%.3f cm^3)",
                    total_volume_mm3, total_volume_mm3 * 1e-3);
        if (total_mass_kg > 0) {
            std::printf(", total mass %.3f g (%.4f kg)",
                        total_mass_kg * 1000.0, total_mass_kg);
        }
        std::printf("\n");
    }
    return cli::kExitOk;
}

}  // namespace

int main(int argc, char** argv) { return cli::run(argc, argv, kUsage, tool); }
