// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/engine/flat_analysis.hpp>

#include "cli_common.hpp"

#include <cstdio>

namespace cli = cadml::cli;

namespace {

const char* const kUsage =
    "cadmltopo - the faces each element left on each part\n"
    "\n"
    "The ids are the ones cadmlmeasure takes. They change when the file is\n"
    "edited.\n"
    "\n"
    "Usage: cadmltopo <entry.cadml> [options]\n"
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
    const std::string& u = design.units;
    const std::string u2 = u + "^2";
    const std::string u3 = u + "^3";

    for (const auto* part : design.parts(only_part)) {
        const auto& p = *part;
        auto t = cadml::engine::flat_topology(p.mesh, design.compile.document);

        std::printf("Part: %s\n", cli::printable(p.name).c_str());
        std::printf("  triangles      %llu\n",
                    static_cast<unsigned long long>(t.triangles));
        std::printf("  vertices       %llu\n",
                    static_cast<unsigned long long>(t.vertices));
        std::printf("  volume         %s %s\n",
                    design.volume(t.volume_mm3).c_str(), u3.c_str());
        std::printf("  surface area   %s %s\n",
                    design.area(t.surface_area_mm2).c_str(), u2.c_str());
        std::printf("  bbox           %s x %s x %s %s\n",
                    design.length(t.bbox_max[0] - t.bbox_min[0]).c_str(),
                    design.length(t.bbox_max[1] - t.bbox_min[1]).c_str(),
                    design.length(t.bbox_max[2] - t.bbox_min[2]).c_str(),
                    u.c_str());

        if (!t.elements.empty()) {
            std::printf("  elements (%zu):\n", t.elements.size());
            // Each row is the faces one element left on the part.
            const std::string surf_hdr = "surface (" + u2 + ")";
            std::printf("    %-6s  %-12s  %-22s  %8s  %14s  %s\n",
                        "id", "tag", "name", "tris", surf_hdr.c_str(),
                        "written at");
            // Ids change with every edit; where the element was written
            // is what tells one from another.
            const auto& doc = design.compile.document;
            for (const auto& e : t.elements) {
                const auto where = e.node_id < doc.nodes.size()
                    ? cli::location(doc, entry, doc.nodes[e.node_id].source)
                    : std::string();
                std::printf("    %-6u  %-12s  %-22s  %8llu  %14s  %s\n",
                            e.node_id, e.tag.c_str(),
                            e.name.empty() ? "(unnamed)" : cli::printable(e.name).c_str(),
                            static_cast<unsigned long long>(e.triangles),
                            design.area(e.surface_area_mm2).c_str(),
                            cli::printable(where).c_str());
            }
        }
        std::printf("\n");
    }
    return cli::kExitOk;
}

}  // namespace

int main(int argc, char** argv) { return cli::run(argc, argv, kUsage, tool); }
