// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include "cli_common.hpp"

#include <cadml/engine/flat_analysis.hpp>
#include <cadml/engine/flat_check.hpp>

#include <cmath>
#include <cstdio>

namespace cadml::cli {

namespace {

std::string number(double v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.6g", v);
    return buf;
}

std::string point(const std::array<double, 3>& p) {
    return "(" + number(p[0]) + ", " + number(p[1]) + ", " + number(p[2]) + ")";
}

std::string box(const std::array<double, 3>& lo,
                const std::array<double, 3>& hi) {
    return "x " + number(lo[0]) + " to " + number(hi[0]) +
           ", y " + number(lo[1]) + " to " + number(hi[1]) +
           ", z " + number(lo[2]) + " to " + number(hi[2]);
}

}  // namespace

CheckCounts check(const Design& design, const CheckOptions& opts) {
    const auto& doc = design.compile.document;
    CheckCounts n;
    n.warnings = design.warnings();

    engine::InterferenceOptions iopts;
    const auto& tolerance = opts.tolerance.empty()
        ? doc.meta.interference_tolerance : opts.tolerance;
    if (auto t = parse_interference_tolerance(tolerance, doc.meta.units)) {
        iopts.tolerance = *t;
    } else {
        throw UsageError{ "`" + tolerance + "` is not a volume; write"
                          " 0.01mm3, 1cm3 or a plain number" };
    }
    iopts.allow_pairs = doc.meta.allow_interference_pairs;

    // A surface that is open or inside out has no volume to speak of. It
    // was accepted without a word before 0.4, so there it stays a warning.
    const bool lenient = spec_version_from_string(doc.meta.version) < kSpecV04;
    auto broken = [&](const std::string& message) {
        report(lenient ? "warning" : "error", "solid", message);
        ++(lenient ? n.warnings : n.errors);
    };
    // An assembly is judged instance by instance.
    const auto bodies = engine::split_assemblies(doc, design.eval);
    for (const auto& e : bodies.errors) {
        report("error", "engine", e.message,
               location(doc, design.entry, e.source));
        ++n.errors;
    }
    for (const auto& p : bodies.parts) {
        if (p.mesh.indices.empty()) continue;
        const auto t = engine::flat_topology_adjacency(p.mesh);
        // Volume over area is about the thickness of a thin part.
        const double thin = 1e-6 * t.max_edge_len_mm * t.area;
        if (!t.watertight) {
            broken("part `" + p.name + "` is not a closed solid: " +
                   std::to_string(t.boundary_edges) + " of its edges are"
                   " open, so its volume and mass mean nothing");
        } else if (std::fabs(t.volume) <= thin) {
            broken("part `" + p.name + "` is flat: it has a surface and next"
                   " to no volume");
        } else if (t.volume < 0) {
            broken("part `" + p.name + "` is inside out (volume " +
                   number(t.volume) + "); draw its profile the other way"
                   " round");
        } else if (t.sheet_at) {
            report("warning", "solid",
                   "part `" + p.name + "` has a sheet of no thickness in it"
                   " at " + point(*t.sheet_at) + ": two solids meet there"
                   " face to face and are not quite joined; let them overlap");
            ++n.warnings;
        } else if (t.body_count > 1) {
            report("warning", "solid",
                   "part `" + p.name + "` is in " +
                   std::to_string(t.body_count) + " loose pieces" +
                   (t.non_manifold_edges > 0
                        ? " (pieces that meet only along an edge are loose)"
                        : "") +
                   "; join them, or make each one a part");
            ++n.warnings;
        }
    }

    const std::string unit = design.units;
    iopts.min_gap = opts.min_gap;
    const auto found = engine::check_interference(bodies, iopts);
    for (const auto& r : found.reports) {
        report("error", "interference",
               "`" + r.part_a + "` overlaps `" + r.part_b + "` by " +
               number(r.volume) + " " + unit + "^3, within " +
               box(r.bbox_min, r.bbox_max));
        ++n.interference;
    }
    for (const auto& g : found.gaps) {
        const std::string at = point(g.at);
        if (g.distance > 0) {
            report("error", "gap",
                   "`" + g.part_a + "` is " + number(g.distance) + " " +
                   unit + " from `" + g.part_b + "` at " + at +
                   ", closer than " + number(opts.min_gap));
            ++n.gaps;
        } else {
            report("error", "gap",
                   "`" + g.part_a + "` touches `" + g.part_b + "` at " +
                   at + ", so how close they are elsewhere is not measured");
            ++n.unmeasured;
        }
    }
    for (const auto& e : found.errors) {
        report("error", "interference", e.message);
        ++n.errors;
    }
    return n;
}

}  // namespace cadml::cli
