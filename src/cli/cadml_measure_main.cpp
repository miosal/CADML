// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/engine/flat_analysis.hpp>

#include "cli_common.hpp"

#include <cstdio>
#include <vector>

namespace cli = cadml::cli;
using cadml::engine::MeasureKind;

namespace {

const char* const kUsage =
    "cadmlmeasure - measure the elements cadmltopo lists\n"
    "\n"
    "Usage: cadmlmeasure <entry.cadml> <probes...> [options]\n"
    "\n"
    "An element is what one source node built; A and B may be in different\n"
    "parts. Probes (repeatable):\n"
    "  --bbox ID            Bounding box of an element\n"
    "  --min-distance A:B   Shortest distance between two elements' surfaces,\n"
    "                       and the two points it joins\n"
    "  --mean-distance A:B  Mean distance between their vertices\n"
    "  --max-distance A:B   Largest distance between their vertices\n"
    "\n"
    "  -p, --part NAME     Look only in this part\n";

std::uint32_t element_id(const std::string& text, const std::string& probe) {
    const auto v = cadml::parse_double_strict(text);
    if (!v || *v < 0 || *v != static_cast<std::uint32_t>(*v)) {
        throw cli::UsageError{ probe + " needs element ids from cadmltopo,"
                               " not `" + text + "`" };
    }
    return static_cast<std::uint32_t>(*v);
}

int tool(cli::Args& args) {
    std::filesystem::path entry;
    std::string only_part;
    std::vector<cadml::engine::MeasureProbe> probes;
    cadml::compile::CompileOptions opts;
    while (args.next()) {
        const std::string probe(args.arg());
        auto pair = [&](MeasureKind kind) {
            const auto text = args.value();
            const auto colon = text.find(':');
            if (colon == std::string::npos) {
                throw cli::UsageError{ probe + " needs A:B, not `" + text + "`" };
            }
            probes.push_back({ kind, element_id(text.substr(0, colon), probe),
                               element_id(text.substr(colon + 1), probe) });
        };
        if (args.is("-p", "--part"))          only_part = args.value();
        else if (args.is("--bbox")) {
            probes.push_back({ MeasureKind::Bbox,
                               element_id(args.value(), probe), 0 });
        }
        else if (args.is("--min-distance"))   pair(MeasureKind::DistanceMin);
        else if (args.is("--mean-distance"))  pair(MeasureKind::DistanceMean);
        else if (args.is("--max-distance"))   pair(MeasureKind::DistanceMax);
        else if (!args.shared_option(opts))   args.positional(entry);
    }
    if (probes.empty()) {
        throw cli::UsageError{ "nothing to measure: give --bbox or a"
                               " --*-distance probe" };
    }

    cli::Design design;
    if (!cli::load(entry, opts, design)) return cli::kExitDesign;

    // One mesh for all the parts looked at, so that a probe can join
    // elements of two parts.
    std::vector<cadml::engine::FlatEvalResult::Part> parts;
    for (const auto* p : design.parts(only_part)) parts.push_back(*p);
    const auto result =
        cadml::engine::flat_measure(cadml::engine::merged_mesh(parts), probes);

    const char* u = design.units.c_str();
    auto point = [&](const auto& p) {
        return design.length(p[0]) + ", " + design.length(p[1]) + ", " +
               design.length(p[2]);
    };
    int failures = 0;
    for (std::size_t i = 0; i < result.items.size(); ++i) {
        const auto& hit = result.items[i];
        if (!hit.ok) {
            std::printf("[%zu] %s %u:%u : FAILED  (%s; cadmltopo lists the"
                        " ids that built something)\n",
                        i, hit.kind.c_str(), hit.element_a, hit.element_b,
                        hit.error.c_str());
            ++failures;
        } else if (hit.kind == "bbox") {
            std::printf("[%zu] bbox      element=%u\n"
                        "      min  %s\n"
                        "      max  %s\n"
                        "      size %s x %s x %s %s\n",
                        i, hit.element_a, point(hit.bbox_min).c_str(),
                        point(hit.bbox_max).c_str(),
                        design.length(hit.size[0]).c_str(),
                        design.length(hit.size[1]).c_str(),
                        design.length(hit.size[2]).c_str(), u);
        } else if (hit.kind == "min-distance") {
            std::printf("[%zu] min-distance  element_a=%u element_b=%u\n"
                        "      distance %s %s\n"
                        "      from %s  to %s\n",
                        i, hit.element_a, hit.element_b,
                        design.length(hit.distance).c_str(), u,
                        point(hit.closest_a).c_str(),
                        point(hit.closest_b).c_str());
        } else {
            std::printf("[%zu] %-13s element_a=%u element_b=%u\n"
                        "      distance %s %s   over %llu pair(s)\n",
                        i, hit.kind.c_str(), hit.element_a, hit.element_b,
                        design.length(hit.distance).c_str(), u,
                        static_cast<unsigned long long>(hit.pair_count));
        }
    }
    return failures == 0 ? cli::kExitOk : cli::kExitDesign;
}

}  // namespace

int main(int argc, char** argv) { return cli::run(argc, argv, kUsage, tool); }
