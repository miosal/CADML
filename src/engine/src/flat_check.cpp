// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/engine/flat_check.hpp>

#include <cadml/engine/flat_analysis.hpp>

#include "flat_manifold.hpp"

#include <algorithm>
#include <limits>
#include <optional>

namespace cadml::engine {

namespace {

bool pair_is_allowed(const std::vector<std::pair<std::string, std::string>>& pairs,
                      const std::string& name_a,
                      const std::string& name_b) {
    for (const auto& p : pairs) {
        if ((p.first == name_a && p.second == name_b) ||
            (p.first == name_b && p.second == name_a)) {
            return true;
        }
    }
    return false;
}

using detail::solid_of;

}  // namespace

FlatEvalResult split_assemblies(const Document& doc,
                                const FlatEvalResult& result) {
    // Rebuild each instance as a part of its own: the assembly part's
    // params, then the one <group id> that places the instance.
    Document split = doc;
    std::vector<std::string> assemblies;
    for (std::uint32_t i = 0; i < doc.nodes.size(); ++i) {
        const auto& n = doc.nodes[i];
        if (n.dead || n.type != NodeType::Part || n.parent != NO_NODE) continue;
        split.nodes[i].dead = true;
        const auto& name = std::get<PartAttrs>(n.attrs).name;
        const auto& known = doc.meta.assembly_parts;
        if (std::find(known.begin(), known.end(), name) == known.end()) continue;
        assemblies.push_back(name);

        std::vector<std::uint32_t> params;
        for (auto c = n.first_child; c != NO_NODE; c = doc.nodes[c].next_sibling) {
            if (doc.nodes[c].dead) continue;
            if (doc.nodes[c].type == NodeType::Param) params.push_back(c);
            if (doc.nodes[c].type != NodeType::Group) continue;

            Node part = n;
            part.first_child = NO_NODE;
            // The <group>s written around an instance have no id.
            auto named = c;
            while (std::get<GroupAttrs>(doc.nodes[named].attrs).id.empty() &&
                   doc.nodes[named].first_child != NO_NODE &&
                   doc.nodes[doc.nodes[named].first_child].type == NodeType::Group) {
                named = doc.nodes[named].first_child;
            }
            std::get<PartAttrs>(part.attrs).name =
                std::get<GroupAttrs>(doc.nodes[named].attrs).id;
            part.next_sibling = NO_NODE;
            const auto part_idx = static_cast<std::uint32_t>(split.nodes.size());
            split.nodes.push_back(std::move(part));

            auto last = NO_NODE;
            auto append = [&](std::uint32_t child) {
                split.nodes[child].parent = part_idx;
                split.nodes[child].next_sibling = NO_NODE;
                (last == NO_NODE ? split.nodes[part_idx].first_child
                                 : split.nodes[last].next_sibling) = child;
                last = child;
            };
            for (const auto p : params) {
                split.nodes.push_back(doc.nodes[p]);
                append(static_cast<std::uint32_t>(split.nodes.size() - 1));
            }
            append(c);
        }
    }

    FlatEvalResult out;
    for (const auto& p : result.parts) {
        if (std::find(assemblies.begin(), assemblies.end(), p.name) ==
            assemblies.end()) {
            out.parts.push_back(p);
        }
    }
    if (assemblies.empty()) return out;

    auto instances = evaluate_flat(split);
    for (auto& p : instances.parts) out.parts.push_back(std::move(p));
    out.errors = std::move(instances.errors);
    return out;
}

namespace {

struct Box { Vec3 lo, hi; };

Box box_of(const FlatMesh& mesh) {
    const double inf = std::numeric_limits<double>::infinity();
    Box b{ { inf, inf, inf }, { -inf, -inf, -inf } };
    for (const auto& v : mesh.vertices) {
        b.lo = { std::min(b.lo.x, v.x), std::min(b.lo.y, v.y), std::min(b.lo.z, v.z) };
        b.hi = { std::max(b.hi.x, v.x), std::max(b.hi.y, v.y), std::max(b.hi.z, v.z) };
    }
    return b;
}

// How far apart two boxes are along the axis that separates them most;
// negative when they share volume.
double separation(const Box& a, const Box& b) {
    return std::max({ a.lo.x - b.hi.x, b.lo.x - a.hi.x,
                      a.lo.y - b.hi.y, b.lo.y - a.hi.y,
                      a.lo.z - b.hi.z, b.lo.z - a.hi.z });
}

}  // namespace

InterferenceResult check_interference(const FlatEvalResult& result,
                                        const InterferenceOptions& opts)
{
    InterferenceResult out;
    const auto& parts = result.parts;
    std::vector<Box> boxes;
    for (const auto& p : parts) boxes.push_back(box_of(p.mesh));

    // Solids are made when a pair first needs one: most parts of a large
    // design are nowhere near each other.
    std::vector<std::optional<manifold::Manifold>> solids(parts.size());
    std::vector<bool> made(parts.size(), false);
    auto solid = [&](std::size_t i) -> const std::optional<manifold::Manifold>& {
        if (!made[i]) {
            made[i] = true;
            solids[i] = solid_of(parts[i].mesh);
            if (!solids[i] && !parts[i].mesh.indices.empty()) {
                out.errors.push_back({
                    "part `" + parts[i].name + "` is not a closed solid, so"
                    " what it overlaps cannot be measured", SourceRange{} });
            }
        }
        return solids[i];
    };

    // A gap as wide as the one asked for passes, whatever rounding leaves.
    const double min_gap = opts.min_gap * (1 - 1e-6);
    std::size_t compared = 0;
    auto stop = [&](const std::string& why) {
        out.errors.push_back({ why + "; the remaining pairs of parts were"
                               " not compared", SourceRange{} });
    };
    for (std::size_t i = 0; i < parts.size(); ++i) {
        for (std::size_t j = i + 1; j < parts.size(); ++j) {
            if (pair_is_allowed(opts.allow_pairs,
                                parts[i].name, parts[j].name)) {
                continue;
            }
            const double apart = separation(boxes[i], boxes[j]);
            bool overlap = false;
            if (apart < 0) {
                if (++compared > opts.max_pairs) {
                    stop("more than " + std::to_string(opts.max_pairs) +
                         " pairs of parts are close enough to overlap");
                    return out;
                }
                const auto& a = solid(i);
                const auto& b = solid(j);
                if (a && b) {
                    const auto shared = *a ^ *b;
                    const double volume =
                        shared.IsEmpty() ? 0.0 : shared.Volume();
                    // Faces that only touch can leave a sliver of
                    // rounding error.
                    overlap = volume >
                              1e-9 * std::min(a->Volume(), b->Volume());
                    if (overlap && volume > opts.tolerance) {
                        const auto box = shared.BoundingBox();
                        out.reports.push_back({
                            parts[i].name, parts[j].name, volume,
                            { box.min.x, box.min.y, box.min.z },
                            { box.max.x, box.max.y, box.max.z } });
                    }
                }
            }
            if (!overlap && min_gap > 0 && apart < min_gap) {
                if (const auto d = flat_min_distance(
                        parts[i].mesh, parts[j].mesh, min_gap)) {
                    const auto mid = (d->a + d->b) / 2;
                    out.gaps.push_back({ parts[i].name, parts[j].name,
                                         d->distance,
                                         { mid.x, mid.y, mid.z } });
                }
            }
            if (out.reports.size() + out.gaps.size() >= opts.max_reports) {
                stop(std::to_string(opts.max_reports) +
                     " overlaps and gaps are reported");
                return out;
            }
        }
    }
    return out;
}

}  // namespace cadml::engine
