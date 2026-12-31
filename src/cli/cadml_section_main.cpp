// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/engine/flat_analysis.hpp>

#include "cli_common.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <sstream>

namespace cli = cadml::cli;

namespace {

const char* const kUsage =
    "cadmlsection - cut a design with a plane and draw the outlines\n"
    "\n"
    "Usage: cadmlsection <entry.cadml> --plane xy|xz|yz --at NUMBER [options]\n"
    "\n"
    "Writes an SVG in document units: `--plane xz --at 2` cuts at y = 2 and\n"
    "draws x across and z up.\n"
    "\n"
    "  --plane xy|xz|yz    The two axes drawn; the cut is square to the third\n"
    "  --at NUMBER         Where along the third axis to cut\n"
    "  --text              List each outline's bounds and area instead\n"
    "  -o PATH             Write the SVG here (default: stdout)\n"
    "  -p, --part NAME     Only this part\n";

int tool(cli::Args& args) {
    std::filesystem::path entry, output;
    std::string plane, only_part;
    double at = 0;
    bool have_at = false, text = false;
    cadml::compile::CompileOptions opts;
    while (args.next()) {
        if (args.is("--plane"))             plane = args.value();
        else if (args.is("--at"))           { at = args.number(); have_at = true; }
        else if (args.is("--text"))         text = true;
        else if (args.is("-o"))             output = args.value();
        else if (args.is("-p", "--part"))   only_part = args.value();
        else if (!args.shared_option(opts)) args.positional(entry);
    }
    if (plane != "xy" && plane != "xz" && plane != "yz") {
        throw cli::UsageError{ "--plane needs xy, xz or yz" };
    }
    if (!have_at) throw cli::UsageError{ "--at NUMBER is required" };

    cli::Design design;
    if (!cli::load(entry, opts, design)) return cli::kExitDesign;

    const char* u = design.units.c_str();
    const char cut_axis = plane == "xy" ? 'z' : plane == "xz" ? 'y' : 'x';
    double lo[2] = { 0, 0 }, hi[2] = { 0, 0 };
    bool any = false;
    int status = cli::kExitOk;
    std::ostringstream paths;
    for (const auto* part : design.parts(only_part)) {
        const auto section = cadml::engine::flat_section(part->mesh, plane, at);
        if (!section.ok()) {
            cli::report("error", "section",
                        "part `" + part->name + "`: " + section.error);
            status = cli::kExitDesign;
            continue;
        }
        double area = 0;
        for (const auto& o : section.outlines) area += o.area;
        if (text) {
            std::printf("part `%s` at %c = %g: %zu outline(s), area %s %s^2\n",
                        cli::printable(part->name).c_str(), cut_axis, at,
                        section.outlines.size(), design.area(area).c_str(), u);
        }
        paths << "  <path fill-rule=\"evenodd\" d=\"";
        for (const auto& o : section.outlines) {
            if (text) {
                std::printf("  %-5s  %c %s to %s  %c %s to %s"
                            "  area %s  %zu points\n",
                            o.area < 0 ? "hole" : "outer",
                            plane[0], design.length(o.min[0]).c_str(),
                            design.length(o.max[0]).c_str(),
                            plane[1], design.length(o.min[1]).c_str(),
                            design.length(o.max[1]).c_str(),
                            design.area(std::fabs(o.area)).c_str(),
                            o.points.size());
            }
            for (int k = 0; k < 2; ++k) {
                lo[k] = any ? std::min(lo[k], o.min[k]) : o.min[k];
                hi[k] = any ? std::max(hi[k], o.max[k]) : o.max[k];
            }
            any = true;
            for (std::size_t i = 0; i < o.points.size(); ++i) {
                // SVG's y runs down the page, CADML's second axis runs up.
                paths << (i == 0 ? "M" : "L")
                      << cadml::format_double_canonical(o.points[i][0], 9) << ","
                      << cadml::format_double_canonical(-o.points[i][1], 9);
            }
            paths << "Z";
        }
        paths << "\"/>\n";
    }
    if (text) return status;

    const double w = hi[0] - lo[0], h = hi[1] - lo[1];
    const double millimetre =
        1 / cadml::units_to_mm_scale(design.units).value_or(1.0);
    const double margin = 0.05 * std::max({ w, h, millimetre });
    auto n = [](double v) { return cadml::format_double_canonical(v, 9); };
    // SVG has no metres or feet; the numbers are then left bare.
    const std::string su =
        (design.units == "mm" || design.units == "cm" || design.units == "in")
            ? design.units : std::string();
    std::ostringstream svg;
    svg << "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\""
        << n(w + 2 * margin) << su << "\" height=\"" << n(h + 2 * margin) << su
        << "\" viewBox=\"" << n(lo[0] - margin) << " " << n(-hi[1] - margin)
        << " " << n(w + 2 * margin) << " " << n(h + 2 * margin) << "\""
        << " fill=\"#c8ccd4\" stroke=\"#20242c\" stroke-width=\""
        << n(margin / 20) << "\">\n"
        << paths.str() << "</svg>\n";
    if (output.empty()) std::cout << svg.str();
    else                cli::write_file(output, svg.str());
    return status;
}

}  // namespace

int main(int argc, char** argv) { return cli::run(argc, argv, kUsage, tool); }
