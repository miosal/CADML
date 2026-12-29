// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#pragma once

#include <cadml/engine/flat_evaluator.hpp>

#include <cadml/constants.hpp>

#include <array>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace cadml::engine {

// The bodies that the checks below compare. A part compiled from an
// `<assembly>` is replaced by one part per instance, named by the instance
// id; every other part is kept. `errors` holds what stopped an instance
// from being built on its own.
[[nodiscard]] FlatEvalResult split_assemblies(const Document& doc,
                                              const FlatEvalResult& result);

// Two parts that share volume. The box is where they share it.
struct InterferenceReport {
    std::string part_a;
    std::string part_b;
    double      volume = 0.0;
    std::array<double, 3> bbox_min{ 0, 0, 0 };
    std::array<double, 3> bbox_max{ 0, 0, 0 };
};

// Two parts whose surfaces are closer than the gap asked for. `at` is the
// middle of the shortest line between them. A distance of zero means they
// touch there; how far apart they are elsewhere is not measured.
struct GapReport {
    std::string part_a;
    std::string part_b;
    double      distance = 0.0;
    std::array<double, 3> at{ 0, 0, 0 };
};

struct [[nodiscard]] InterferenceResult {
    std::vector<InterferenceReport>   reports;
    std::vector<GapReport>            gaps;       // only with `min_gap`
    // What could not be measured: a part that is not closed, or a limit
    // below that stopped the comparison early.
    std::vector<FlatEvalError>        errors;
    [[nodiscard]] bool ok() const { return errors.empty(); }
    bool clean() const { return ok() && reports.empty(); }
};

struct InterferenceOptions {
    // Volume tolerance, in cubic units of the document. Pairs that share
    // no more than this are clean, so parts that only touch always are.
    double tolerance = 0.0;

    // Pairs of part names that may overlap, in either order: the
    // document's `meta.allow_interference_pairs`.
    std::vector<std::pair<std::string, std::string>> allow_pairs;

    // Above zero, pairs closer than this that do not overlap are listed
    // in `gaps`.
    double min_gap = 0.0;

    // Pairs whose boxes overlap are intersected, which costs a boolean
    // each. The comparison stops with an error after this many, and after
    // this many reports.
    std::size_t max_pairs   = kMaxBooleanOperands;
    std::size_t max_reports = kMaxDiagnostics;
};

// Compares every pair of `result.parts`: the volume they share and, if
// asked for, the gap between them.
InterferenceResult check_interference(const FlatEvalResult& result,
                                        const InterferenceOptions& opts = {});

}  // namespace cadml::engine
