// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/engine/flat_analysis.hpp>

#include "flat_manifold.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <map>
#include <set>
#include <tuple>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cadml::engine {

namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();

// Tag string for a node. Built-ins go through libcadml's canonical
// helper; for `Instance` the actual element name lives in the node's
// InstanceAttrs::ref_name and we pull it from there at the call site.
std::string node_tag(NodeType t) {
    auto sv = builtin_name_from_node_type(t);
    if (!sv.empty()) return std::string(sv);
    if (t == NodeType::Instance) return "instance";
    return "unknown";
}

// Best-effort name accessor for any node type — variants that carry a
// human-meaningful name (Part, Def, Assembly, Port, Param, Instance)
// surface it; everything else returns empty.
std::string node_name(const Node& n) {
    return std::visit([](auto&& a) -> std::string {
        if constexpr (requires { a.name; })          return a.name;
        else if constexpr (requires { a.ref_name; }) return a.ref_name;
        else if constexpr (requires { a.id; }) {
            if constexpr (std::is_same_v<decltype(a.id), std::string>) return a.id;
            else                                                       return {};
        }
        else return std::string{};
    }, n.attrs);
}

}  // namespace

// ─── Topology adjacency ──────────────────────────────────────────────
namespace {

// For each vertex, a number shared by every vertex at the same position.
std::vector<std::uint32_t> weld(const FlatMesh& mesh) {
    struct Hash {
        std::size_t operator()(const std::array<double, 3>& p) const {
            std::size_t h = 0;
            for (double c : p) {
                h = h * 1000003u ^ std::hash<double>{}(c);
            }
            return h;
        }
    };
    std::unordered_map<std::array<double, 3>, std::uint32_t, Hash> seen;
    std::vector<std::uint32_t> id(mesh.vertices.size());
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
        const auto& v = mesh.vertices[i];
        // Adding zero makes -0.0 and 0.0 the same key.
        const std::array<double, 3> key{ v.x + 0.0, v.y + 0.0, v.z + 0.0 };
        id[i] = seen.emplace(key, static_cast<std::uint32_t>(seen.size()))
                    .first->second;
    }
    return id;
}

std::uint64_t edge_key(std::uint32_t a, std::uint32_t b) {
    return (a < b) ? (std::uint64_t(a) << 32 | b)
                   : (std::uint64_t(b) << 32 | a);
}

struct Shells {
    std::vector<std::uint32_t> parent;
    std::uint32_t find(std::uint32_t x) {
        while (parent[x] != x) { parent[x] = parent[parent[x]]; x = parent[x]; }
        return x;
    }
    // Smaller root wins, so the result does not depend on visiting order.
    void unite(std::uint32_t a, std::uint32_t b) {
        const auto ra = find(a), rb = find(b);
        if (ra != rb) parent[std::max(ra, rb)] = std::min(ra, rb);
    }
};

}  // namespace

TopologyAdjacency flat_topology_adjacency(const FlatMesh& mesh) {
    TopologyAdjacency out;
    if (mesh.indices.empty()) return out;

    const auto id = weld(mesh);
    const auto tris = static_cast<std::uint32_t>(mesh.triangle_count());
    auto corner = [&](std::uint32_t t, int k) {
        return id[mesh.indices[3 * t + k]];
    };
    auto degenerate = [&](std::uint32_t t) {
        return corner(t, 0) == corner(t, 1) || corner(t, 1) == corner(t, 2) ||
               corner(t, 2) == corner(t, 0);
    };

    // ── Edge classification ────────────────────────────────────────
    // `net` counts the triangles running along the edge one way minus
    // those running the other way: zero for a consistently wound pair.
    struct Edge { std::uint32_t count = 0; int net = 0; std::uint32_t tri = 0; };
    std::unordered_map<std::uint64_t, Edge> edges;
    edges.reserve(mesh.indices.size());
    Shells shells;
    shells.parent.resize(tris);
    for (std::uint32_t t = 0; t < tris; ++t) shells.parent[t] = t;
    double min_len = kInf;
    double max_len = 0;
    for (std::uint32_t t = 0; t < tris; ++t) {
        if (degenerate(t)) continue;
        for (int k = 0; k < 3; ++k) {
            const auto a = corner(t, k), b = corner(t, (k + 1) % 3);
            auto& e = edges[edge_key(a, b)];
            if (e.count++ == 0) e.tri = t;
            e.net += (a < b) ? 1 : -1;
            const double L = (mesh.vertices[mesh.indices[3 * t + k]] -
                              mesh.vertices[mesh.indices[3 * t + (k + 1) % 3]])
                                 .length();
            min_len = std::min(min_len, L);
            max_len = std::max(max_len, L);
        }
    }
    for (const auto& [k, e] : edges) {
        if (e.count > 2) ++out.non_manifold_edges;
        if (e.net != 0)  ++out.boundary_edges;
    }
    // An edge joins the two triangles that share it. Where more meet, two
    // walls only touch: material does not pass through a line, so pieces
    // that meet along one are separate.
    for (std::uint32_t t = 0; t < tris; ++t) {
        if (degenerate(t)) continue;
        for (int k = 0; k < 3; ++k) {
            const auto& e =
                edges[edge_key(corner(t, k), corner(t, (k + 1) % 3))];
            if (e.count == 2) shells.unite(e.tri, t);
        }
    }
    out.min_edge_len_mm = (min_len == kInf) ? 0 : min_len;
    out.max_edge_len_mm = max_len;
    out.manifold        = (out.non_manifold_edges == 0);
    // Two solids that meet along an edge share it four ways and are still
    // closed, so what counts is that every triangle along an edge is
    // answered by one running back.
    out.watertight      = out.boundary_edges == 0 && !edges.empty();

    // ── Shells and the volume each encloses ────────────────────────
    struct Shell {
        double volume = 0, area = 0;
        bool   closed = true;
        std::uint32_t first = 0;    // its first triangle
    };
    std::map<std::uint32_t, Shell> parts;
    for (std::uint32_t t = 0; t < tris; ++t) {
        if (degenerate(t)) continue;
        const auto& v0 = mesh.vertices[mesh.indices[3 * t]];
        const auto& v1 = mesh.vertices[mesh.indices[3 * t + 1]];
        const auto& v2 = mesh.vertices[mesh.indices[3 * t + 2]];
        const auto [shell, fresh] = parts.try_emplace(shells.find(t));
        if (fresh) shell->second.first = t;
        const double area = (v1 - v0).cross(v2 - v0).length() / 2;
        shell->second.volume += v0.dot(v1.cross(v2)) / 6;
        shell->second.area   += area;
        out.area             += area;
    }
    out.shell_count = static_cast<std::uint32_t>(parts.size());
    for (const auto& [root, s] : parts) out.volume += s.volume;

    // Only a shell that is closed by itself is a body. The others are parts
    // of a surface that a sheet of no thickness runs into; a shell that is
    // closed and holds nothing is such a sheet too.
    if (out.watertight) {
        std::map<std::pair<std::uint64_t, std::uint32_t>, int> net;
        for (std::uint32_t t = 0; t < tris; ++t) {
            if (degenerate(t)) continue;
            for (int k = 0; k < 3; ++k) {
                const auto a = corner(t, k), b = corner(t, (k + 1) % 3);
                const auto key = edge_key(a, b);
                if (edges[key].count > 2) {
                    net[{ key, shells.find(t) }] += (a < b) ? 1 : -1;
                }
            }
        }
        auto see_sheet = [&](Vec3 at) {
            if (!out.sheet_at) out.sheet_at = { at.x, at.y, at.z };
        };
        for (const auto& [where, n] : net) {
            if (n == 0) continue;
            parts[where.second].closed = false;
            // The middle of this edge is on the sheet.
            const auto t = edges[where.first].tri;
            for (int k = 0; k < 3; ++k) {
                if (edge_key(corner(t, k), corner(t, (k + 1) % 3)) != where.first) {
                    continue;
                }
                see_sheet((mesh.vertices[mesh.indices[3 * t + k]] +
                           mesh.vertices[mesh.indices[3 * t + (k + 1) % 3]]) / 2);
            }
        }
        for (const auto& [root, s] : parts) {
            const bool holds = std::fabs(s.volume) >
                               1e-9 * s.area * out.max_edge_len_mm;
            if (s.closed && holds) {
                if (s.volume > 0) ++out.body_count;
            } else {
                see_sheet(mesh.vertices[mesh.indices[3 * s.first]]);
            }
        }
    }

    // ── Genus estimate (largest shell only, closed manifold) ──────
    // χ = V - E + F. For a closed orientable surface χ = 2 - 2g.
    out.genus_estimate = -1;
    if (out.watertight) {
        std::map<std::uint32_t, std::uint32_t> shell_size;
        for (std::uint32_t t = 0; t < tris; ++t) {
            if (!degenerate(t)) ++shell_size[shells.find(t)];
        }
        std::uint32_t big_root = 0, big_n = 0;
        for (const auto& [r, n] : shell_size) {
            if (n > big_n) { big_n = n; big_root = r; }
        }
        std::unordered_set<std::uint32_t> big_verts;
        std::unordered_set<std::uint64_t> big_edges;
        for (std::uint32_t t = 0; t < tris; ++t) {
            if (degenerate(t) || shells.find(t) != big_root) continue;
            for (int k = 0; k < 3; ++k) {
                big_verts.insert(corner(t, k));
                big_edges.insert(edge_key(corner(t, k), corner(t, (k + 1) % 3)));
            }
        }
        const int chi = static_cast<int>(big_verts.size())
                      - static_cast<int>(big_edges.size())
                      + static_cast<int>(big_n);
        if ((2 - chi) % 2 == 0) out.genus_estimate = (2 - chi) / 2;
    }
    return out;
}

// ─── Mass properties ─────────────────────────────────────────────────
//
// Volume via signed tetrahedra: V_tri = (1/6) v0·(v1×v2). Sum over a
// closed mesh yields enclosed volume; the sign reflects winding.
//
// COM via signed-tetrahedra moment: integral of position × density
// over each tet is (1/24) (v0+v1+v2) ⊗ V_tri (component-wise on x/y/z)
// — actually the simpler form is r_centroid × V_tri = (1/4)(v0+v1+v2)
// × V_tri, but for the COM of a uniform-density solid bounded by a
// triangle mesh the formula reduces to:
//   V = sum 1/6 v0·(v1×v2)
//   M = sum (v0+v1+v2)/4 * 1/6 v0·(v1×v2)
//   COM = M / V
//
// Inertia tensor about origin via Mirtich '96 closed-form integration
// of the triangle-mesh contribution. Implemented using the 10-term
// per-triangle expansion (see mirtich.com or the canonical Eberly
// derivation). The raw integrals are pure mm⁵ geometric moments. When
// the caller supplies a non-zero density the tensors are multiplied
// by ρ (in kg/mm³) so the result becomes kg · mm².
MassProperties flat_mass_properties(const FlatMesh& mesh,
                                     double density_kg_per_m3,
                                     double unit_to_mm)
{
    MassProperties out;
    out.density_kg_per_m3 = density_kg_per_m3;
    if (mesh.vertices.empty() || mesh.indices.size() < 3) return out;

    // Mirtich integrals — the 10 we need for inertia. See:
    // https://people.csail.mit.edu/bkph/articles/Volume_Integration.pdf
    double integral_1   = 0;
    double integral_x   = 0,  integral_y  = 0,  integral_z  = 0;
    double integral_x2  = 0,  integral_y2 = 0,  integral_z2 = 0;
    double integral_xy  = 0,  integral_yz = 0,  integral_xz = 0;

    double surface_area  = 0;
    std::uint64_t degenerate = 0;
    const std::size_t ntri = mesh.indices.size() / 3;

    for (std::size_t t = 0; t < ntri; ++t) {
        const auto i0 = mesh.indices[t * 3 + 0];
        const auto i1 = mesh.indices[t * 3 + 1];
        const auto i2 = mesh.indices[t * 3 + 2];
        if (i0 >= mesh.vertices.size() ||
            i1 >= mesh.vertices.size() ||
            i2 >= mesh.vertices.size()) continue;
        const auto& v0 = mesh.vertices[i0];
        const auto& v1 = mesh.vertices[i1];
        const auto& v2 = mesh.vertices[i2];

        const double e1x = v1.x - v0.x, e1y = v1.y - v0.y, e1z = v1.z - v0.z;
        const double e2x = v2.x - v0.x, e2y = v2.y - v0.y, e2z = v2.z - v0.z;
        // n = e1 × e2 (un-normalised; magnitude = 2 * area)
        const double nx = e1y * e2z - e1z * e2y;
        const double ny = e1z * e2x - e1x * e2z;
        const double nz = e1x * e2y - e1y * e2x;
        const double area2 = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (area2 < 1e-18) { ++degenerate; continue; }
        surface_area += area2 * 0.5;

        // Per-vertex triple products. The Mirtich/Eberly form for the
        // 10 integrals reduces nicely to per-component sums of vertex
        // products. See "Polyhedral Mass Properties Revisited" (Eberly).
        auto sub = [](double x0, double x1, double x2,
                      double& f1, double& f2, double& f3,
                      double& g0, double& g1, double& g2) {
            const double t0 = x0 + x1;
            f1 = t0 + x2;
            const double t1 = x0 * x0;
            const double t2 = t1 + x1 * t0;
            f2 = t2 + x2 * f1;
            f3 = x0 * t1 + x1 * t2 + x2 * f2;
            g0 = f2 + x0 * (f1 + x0);
            g1 = f2 + x1 * (f1 + x1);
            g2 = f2 + x2 * (f1 + x2);
        };

        double f1x, f2x, f3x, g0x, g1x, g2x;
        double f1y, f2y, f3y, g0y, g1y, g2y;
        double f1z, f2z, f3z, g0z, g1z, g2z;
        sub(v0.x, v1.x, v2.x, f1x, f2x, f3x, g0x, g1x, g2x);
        sub(v0.y, v1.y, v2.y, f1y, f2y, f3y, g0y, g1y, g2y);
        sub(v0.z, v1.z, v2.z, f1z, f2z, f3z, g0z, g1z, g2z);

        // Per-triangle contribution to each integral.
        integral_1  += nx * f1x;
        integral_x  += nx * f2x;
        integral_y  += ny * f2y;
        integral_z  += nz * f2z;
        integral_x2 += nx * f3x;
        integral_y2 += ny * f3y;
        integral_z2 += nz * f3z;
        integral_xy += nx * (v0.y * g0x + v1.y * g1x + v2.y * g2x);
        integral_yz += ny * (v0.z * g0y + v1.z * g1y + v2.z * g2y);
        integral_xz += nz * (v0.x * g0z + v1.x * g1z + v2.x * g2z);
    }

    integral_1  *= 1.0 / 6.0;
    integral_x  *= 1.0 / 24.0;
    integral_y  *= 1.0 / 24.0;
    integral_z  *= 1.0 / 24.0;
    integral_x2 *= 1.0 / 60.0;
    integral_y2 *= 1.0 / 60.0;
    integral_z2 *= 1.0 / 60.0;
    integral_xy *= 1.0 / 120.0;
    integral_yz *= 1.0 / 120.0;
    integral_xz *= 1.0 / 120.0;

    // The integrals above are in DOCUMENT units (raw triangle coords).
    // Convert to mm via `unit_to_mm` so the *_mm3 / *_mm2 / kg·mm²
    // fields on the output actually carry their named units.
    const double s1 = unit_to_mm;
    const double s2 = s1 * s1;
    const double s3 = s2 * s1;
    const double s5 = s2 * s3;

    out.volume_mm3       = integral_1 * s3;
    out.surface_area_mm2 = surface_area * s2;
    out.degenerate_triangles = degenerate;

    // Reject the COM division when the volume is below a *relative*
    // threshold tied to the mesh's surface area. surface_area^1.5 is
    // volume-shaped and unit-correct (both scale with extent^3) so
    // the test works regardless of unit_to_mm. Below the threshold
    // the COM stays at (0, 0, 0).
    const double vol_ref = std::pow(std::max(surface_area, 1e-30), 1.5);
    if (std::fabs(integral_1) > 1e-12 * vol_ref) {
        out.center_of_mass = {
            (integral_x / integral_1) * s1,
            (integral_y / integral_1) * s1,
            (integral_z / integral_1) * s1,
        };
    }

    // Inertia tensor about origin (mass = 1):
    //   Ixx = integral_y2 + integral_z2
    //   Iyy = integral_x2 + integral_z2
    //   Izz = integral_x2 + integral_y2
    //   Ixy = -integral_xy   (off-diagonals are negated)
    //   Iyz = -integral_yz
    //   Ixz = -integral_xz
    //
    // The raw integrals are doc-unit⁵; multiply by s5 to land in mm⁵.
    const double Ixx =  (integral_y2 + integral_z2) * s5;
    const double Iyy =  (integral_x2 + integral_z2) * s5;
    const double Izz =  (integral_x2 + integral_y2) * s5;
    const double Ixy = -integral_xy * s5;
    const double Iyz = -integral_yz * s5;
    const double Ixz = -integral_xz * s5;
    out.inertia_origin = {
        Ixx, Ixy, Ixz,
        Ixy, Iyy, Iyz,
        Ixz, Iyz, Izz,
    };

    // Parallel-axis shift to the centre of mass:
    //   I_com = I_origin − M ⋅ (||c||² · I − c cᵀ)
    // with M = volume in mm³ (the implicit mass in the unit-density
    // integrals once unit-scaled). All quantities are now in mm-based
    // units, so the shift composes cleanly.
    const double cx = out.center_of_mass[0];
    const double cy = out.center_of_mass[1];
    const double cz = out.center_of_mass[2];
    const double M  = out.volume_mm3;
    const double Ixx_c = Ixx - M * (cy * cy + cz * cz);
    const double Iyy_c = Iyy - M * (cx * cx + cz * cz);
    const double Izz_c = Izz - M * (cx * cx + cy * cy);
    const double Ixy_c = Ixy + M * (cx * cy);
    const double Iyz_c = Iyz + M * (cy * cz);
    const double Ixz_c = Ixz + M * (cx * cz);
    out.inertia_com = {
        Ixx_c, Ixy_c, Ixz_c,
        Ixy_c, Iyy_c, Iyz_c,
        Ixz_c, Iyz_c, Izz_c,
    };

    out.is_watertight = out.volume_mm3 > 0 &&
                        flat_topology_adjacency(mesh).watertight;

    if (density_kg_per_m3 > 0) {
        // mm³ → m³: multiply by 1e-9.
        out.mass_kg = out.volume_mm3 * 1e-9 * density_kg_per_m3;
        // Fold density into both tensors so consumers report
        // results in kg·mm² directly.
        const double rho_per_mm3 = density_kg_per_m3 * 1e-9;  // kg/mm³
        for (auto& v : out.inertia_origin) v *= rho_per_mm3;
        for (auto& v : out.inertia_com)    v *= rho_per_mm3;
    }
    return out;
}

// ─── Bounding shapes ─────────────────────────────────────────────────
//
// AABB is trivial. OBB uses PCA on the vertex set: covariance matrix,
// 3x3 Jacobi eigendecomposition (we don't ship Eigen here, so a small
// in-file Jacobi is appropriate), eigenvectors → axes, project all
// vertices, take min/max per axis.
//
// Sphere uses Ritter's two-pass algorithm: pick a far pair, sphere
// around them, then expand for any vertex outside. ~10 % loose vs.
// the optimal Welzl sphere; sufficient for shipping-volume estimates.
//
// Bounding cylinder per axis: radius = max distance from the axis
// line to any vertex; height = AABB extent on that axis. Useful for
// "what stock would I clamp this to in a lathe".

namespace {

void jacobi_3x3(double m[3][3], double evec[3][3], double eval[3]) {
    // Symmetric Jacobi for a 3×3 covariance matrix.
    //
    // Convergence + skip thresholds are SCALE-RELATIVE (a fraction of
    // the input's Frobenius norm). The old code used absolute 1e-12 /
    // 1e-15 thresholds; for parts whose extents are ~1e-3 mm (μm
    // features) the covariance entries are O(1e-6) and the sweep
    // quit immediately with garbage eigenvectors.
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) evec[i][j] = (i == j ? 1.0 : 0.0);
    }
    double frob_sq = 0;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) frob_sq += m[i][j] * m[i][j];
    const double frob = std::sqrt(frob_sq);
    if (frob == 0.0) {
        for (int i = 0; i < 3; ++i) eval[i] = 0;
        return;
    }
    constexpr double kEpsRel = 1e-12;
    const double conv_thresh  = kEpsRel * frob;
    const double skip_thresh  = kEpsRel * frob;

    for (int sweep = 0; sweep < 50; ++sweep) {
        double off = 0;
        for (int i = 0; i < 3; ++i)
            for (int j = i + 1; j < 3; ++j) off += std::fabs(m[i][j]);
        if (off < conv_thresh) break;

        for (int p = 0; p < 3; ++p) {
            for (int q = p + 1; q < 3; ++q) {
                if (std::fabs(m[p][q]) < skip_thresh) continue;
                const double app = m[p][p], aqq = m[q][q];
                const double theta = (aqq - app) / (2 * m[p][q]);
                double t;
                if (std::fabs(theta) > 1e15) t = 1.0 / (2 * theta);
                else {
                    const double s = (theta > 0 ? 1.0 : -1.0);
                    t = s / (std::fabs(theta) + std::sqrt(theta * theta + 1));
                }
                const double c = 1.0 / std::sqrt(t * t + 1);
                const double s = t * c;
                m[p][p] = app - t * m[p][q];
                m[q][q] = aqq + t * m[p][q];
                m[p][q] = m[q][p] = 0;
                for (int r = 0; r < 3; ++r) {
                    if (r != p && r != q) {
                        const double mp = m[r][p], mq = m[r][q];
                        m[r][p] = m[p][r] = c * mp - s * mq;
                        m[r][q] = m[q][r] = s * mp + c * mq;
                    }
                    const double vp = evec[r][p], vq = evec[r][q];
                    evec[r][p] = c * vp - s * vq;
                    evec[r][q] = s * vp + c * vq;
                }
            }
        }
    }
    for (int i = 0; i < 3; ++i) eval[i] = m[i][i];

    // Sort eigenvalues largest-first and reorder eigenvector columns
    // to match — gives the OBB its longest extent on axis 0.
    int order[3] = { 0, 1, 2 };
    std::sort(order, order + 3,
              [&](int a, int b) { return eval[a] > eval[b]; });
    double sorted_eval[3];
    double sorted_evec[3][3];
    for (int k = 0; k < 3; ++k) {
        sorted_eval[k] = eval[order[k]];
        for (int r = 0; r < 3; ++r) sorted_evec[r][k] = evec[r][order[k]];
    }
    for (int k = 0; k < 3; ++k) {
        eval[k] = sorted_eval[k];
        for (int r = 0; r < 3; ++r) evec[r][k] = sorted_evec[r][k];
    }

    // Force right-handedness: flip the third column if the basis is
    // left-handed so callers don't have to special-case mirrored OBBs.
    const double det =
        evec[0][0] * (evec[1][1] * evec[2][2] - evec[1][2] * evec[2][1]) -
        evec[0][1] * (evec[1][0] * evec[2][2] - evec[1][2] * evec[2][0]) +
        evec[0][2] * (evec[1][0] * evec[2][1] - evec[1][1] * evec[2][0]);
    if (det < 0) {
        for (int r = 0; r < 3; ++r) evec[r][2] = -evec[r][2];
    }
}

}  // namespace

BoundingShapes flat_bounds(const FlatMesh& mesh) {
    BoundingShapes out;
    if (mesh.vertices.empty()) return out;

    out.aabb_min = {  kInf,  kInf,  kInf };
    out.aabb_max = { -kInf, -kInf, -kInf };

    double cx = 0, cy = 0, cz = 0;
    for (const auto& v : mesh.vertices) {
        out.aabb_min[0] = std::min(out.aabb_min[0], v.x);
        out.aabb_min[1] = std::min(out.aabb_min[1], v.y);
        out.aabb_min[2] = std::min(out.aabb_min[2], v.z);
        out.aabb_max[0] = std::max(out.aabb_max[0], v.x);
        out.aabb_max[1] = std::max(out.aabb_max[1], v.y);
        out.aabb_max[2] = std::max(out.aabb_max[2], v.z);
        cx += v.x; cy += v.y; cz += v.z;
    }
    const double n = static_cast<double>(mesh.vertices.size());
    cx /= n; cy /= n; cz /= n;

    // ── PCA OBB ───────────────────────────────────────────────────────
    // Covariance about the centroid.
    double cov[3][3] = {{0,0,0},{0,0,0},{0,0,0}};
    for (const auto& v : mesh.vertices) {
        const double dx = v.x - cx, dy = v.y - cy, dz = v.z - cz;
        cov[0][0] += dx * dx;  cov[0][1] += dx * dy;  cov[0][2] += dx * dz;
        cov[1][1] += dy * dy;  cov[1][2] += dy * dz;
        cov[2][2] += dz * dz;
    }
    cov[1][0] = cov[0][1]; cov[2][0] = cov[0][2]; cov[2][1] = cov[1][2];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) cov[i][j] /= n;

    double evec[3][3], eval[3];
    jacobi_3x3(cov, evec, eval);

    // Project every vertex onto each principal axis, find extents.
    double pmin[3] = {  kInf,  kInf,  kInf };
    double pmax[3] = { -kInf, -kInf, -kInf };
    for (const auto& v : mesh.vertices) {
        const double dx = v.x - cx, dy = v.y - cy, dz = v.z - cz;
        for (int k = 0; k < 3; ++k) {
            const double dot = dx * evec[0][k] + dy * evec[1][k] + dz * evec[2][k];
            pmin[k] = std::min(pmin[k], dot);
            pmax[k] = std::max(pmax[k], dot);
        }
    }
    // Centre = centroid + Σ axis_k * (pmin+pmax)/2.
    out.principal_box_center = { cx, cy, cz };
    for (int k = 0; k < 3; ++k) {
        const double mid = (pmin[k] + pmax[k]) * 0.5;
        out.principal_box_center[0] += mid * evec[0][k];
        out.principal_box_center[1] += mid * evec[1][k];
        out.principal_box_center[2] += mid * evec[2][k];
        out.principal_box_extents[k] = (pmax[k] - pmin[k]) * 0.5;
    }
    // Pack axes row-major: row i = axis i.
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            out.principal_box_axes[i * 3 + j] = evec[j][i];
    out.principal_box_volume_mm3 = 8.0 *
        out.principal_box_extents[0] * out.principal_box_extents[1] * out.principal_box_extents[2];

    // PCA-OBB ≠ minimum-bounding OBB. For asymmetric mass distributions
    // (e.g. an L-bracket where one diagonal carries more material than
    // the other) PCA finds max-variance axes that point ~45° off the
    // natural sides; the projected extents along those axes can exceed
    // the AABB. The min-OBB is bounded above by the AABB by definition,
    // so when PCA inflates we replace the OBB with the AABB. A proper
    // rotating-calipers / Klee min-OBB would be tighter than both, but
    // is a separate refactor.
    {
        const double aabb_w = out.aabb_max[0] - out.aabb_min[0];
        const double aabb_h = out.aabb_max[1] - out.aabb_min[1];
        const double aabb_d = out.aabb_max[2] - out.aabb_min[2];
        const double aabb_vol = aabb_w * aabb_h * aabb_d;
        if (out.principal_box_volume_mm3 > aabb_vol) {
            out.principal_box_axes    = { 1,0,0, 0,1,0, 0,0,1 };
            out.principal_box_extents = { aabb_w * 0.5, aabb_h * 0.5, aabb_d * 0.5 };
            out.principal_box_center  = {
                (out.aabb_max[0] + out.aabb_min[0]) * 0.5,
                (out.aabb_max[1] + out.aabb_min[1]) * 0.5,
                (out.aabb_max[2] + out.aabb_min[2]) * 0.5,
            };
            out.principal_box_volume_mm3 = aabb_vol;
        }
    }

    // ── Ritter sphere ─────────────────────────────────────────────────
    // Pass 1: pick the vertex farthest from a deterministic seed, then
    // the vertex farthest from that. Sphere = midpoint, radius = half
    // the distance.
    //
    // The seed is the lexicographically smallest (x, y, z) vertex —
    // independent of Manifold's `Merge()` which may permute vertices
    // between runs. Using `vertices[0]` directly produced sphere
    // centres that drifted across Manifold versions even when the
    // input geometry was identical.
    auto farthest_from = [&](const auto& origin) {
        double best = -1; std::size_t idx = 0;
        for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
            const auto& v = mesh.vertices[i];
            const double d2 =
                (v.x - origin.x) * (v.x - origin.x) +
                (v.y - origin.y) * (v.y - origin.y) +
                (v.z - origin.z) * (v.z - origin.z);
            if (d2 > best) { best = d2; idx = i; }
        }
        return idx;
    };
    std::size_t seed = 0;
    for (std::size_t i = 1; i < mesh.vertices.size(); ++i) {
        const auto& vi = mesh.vertices[i];
        const auto& vs = mesh.vertices[seed];
        if (vi.x < vs.x ||
            (vi.x == vs.x && vi.y < vs.y) ||
            (vi.x == vs.x && vi.y == vs.y && vi.z < vs.z)) {
            seed = i;
        }
    }
    const std::size_t a = farthest_from(mesh.vertices[seed]);
    const std::size_t b = farthest_from(mesh.vertices[a]);
    const auto& va = mesh.vertices[a];
    const auto& vb = mesh.vertices[b];
    out.sphere_center = {
        (va.x + vb.x) * 0.5, (va.y + vb.y) * 0.5, (va.z + vb.z) * 0.5
    };
    out.sphere_radius = std::sqrt(
        (va.x - vb.x) * (va.x - vb.x) +
        (va.y - vb.y) * (va.y - vb.y) +
        (va.z - vb.z) * (va.z - vb.z)) * 0.5;
    // Pass 2: expand for any vertex outside.
    for (const auto& v : mesh.vertices) {
        const double dx = v.x - out.sphere_center[0];
        const double dy = v.y - out.sphere_center[1];
        const double dz = v.z - out.sphere_center[2];
        const double d  = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (d > out.sphere_radius) {
            const double new_r = (out.sphere_radius + d) * 0.5;
            const double k = (new_r - out.sphere_radius) / d;
            out.sphere_center[0] += dx * k;
            out.sphere_center[1] += dy * k;
            out.sphere_center[2] += dz * k;
            out.sphere_radius = new_r;
        }
    }

    // ── Bounding cylinder per AABB axis ───────────────────────────────
    // Axis k's cylinder is parallel to world axis k, runs through
    // the AABB midpoint (NOT the vertex centroid — the centroid is
    // pulled toward vertex-dense regions and would silently offset
    // the cylinder for asymmetric parts). The reported radius is the
    // max perpendicular distance from any vertex to that midline.
    const std::array<double, 3> aabb_mid{
        (out.aabb_min[0] + out.aabb_max[0]) * 0.5,
        (out.aabb_min[1] + out.aabb_max[1]) * 0.5,
        (out.aabb_min[2] + out.aabb_max[2]) * 0.5,
    };
    for (int k = 0; k < 3; ++k) {
        const int i = (k + 1) % 3;
        const int j = (k + 2) % 3;
        double max_r2 = 0;
        for (const auto& v : mesh.vertices) {
            const std::array<double, 3> dv{
                v.x - aabb_mid[0],
                v.y - aabb_mid[1],
                v.z - aabb_mid[2],
            };
            const double r2 = dv[i] * dv[i] + dv[j] * dv[j];
            if (r2 > max_r2) max_r2 = r2;
        }
        out.cyl_radius[k] = std::sqrt(max_r2);
        out.cyl_height[k] = out.aabb_max[k] - out.aabb_min[k];
        out.cyl_volume[k] =
            3.14159265358979323846 *
            out.cyl_radius[k] * out.cyl_radius[k] *
            out.cyl_height[k];
        // Axis-line anchor: the AABB midpoint with the k'th
        // coordinate cleared (the axis spans the full k-extent).
        out.cyl_axis_point[k] = aabb_mid;
        out.cyl_axis_point[k][k] = out.aabb_min[k];
    }
    return out;
}

// ─── Topology breakdown ──────────────────────────────────────────────
FlatTopology flat_topology(const FlatMesh& mesh, const Document& doc) {
    FlatTopology out;
    if (mesh.vertices.empty() || mesh.indices.empty()) return out;

    out.triangles = mesh.indices.size() / 3;
    out.vertices  = mesh.vertices.size();

    out.bbox_min = {  kInf,  kInf,  kInf };
    out.bbox_max = { -kInf, -kInf, -kInf };

    struct Acc {
        std::uint64_t triangles    = 0;
        double        surface_area = 0;
        std::array<double, 3> bbox_min{  kInf,  kInf,  kInf };
        std::array<double, 3> bbox_max{ -kInf, -kInf, -kInf };
    };
    std::unordered_map<std::uint32_t, Acc> by_node;

    const bool have_attr =
        mesh.triangle_node.size() == out.triangles;

    for (std::size_t t = 0; t < out.triangles; ++t) {
        const auto i0 = mesh.indices[t * 3 + 0];
        const auto i1 = mesh.indices[t * 3 + 1];
        const auto i2 = mesh.indices[t * 3 + 2];
        if (i0 >= mesh.vertices.size() ||
            i1 >= mesh.vertices.size() ||
            i2 >= mesh.vertices.size()) continue;
        const auto& v0 = mesh.vertices[i0];
        const auto& v1 = mesh.vertices[i1];
        const auto& v2 = mesh.vertices[i2];

        // Signed-tet contribution (1/6 v0·(v1×v2)).
        const double cx = v1.y * v2.z - v1.z * v2.y;
        const double cy = v1.z * v2.x - v1.x * v2.z;
        const double cz = v1.x * v2.y - v1.y * v2.x;
        const double vol6 = v0.x * cx + v0.y * cy + v0.z * cz;

        const double e1x = v1.x - v0.x, e1y = v1.y - v0.y, e1z = v1.z - v0.z;
        const double e2x = v2.x - v0.x, e2y = v2.y - v0.y, e2z = v2.z - v0.z;
        const double area2 = std::sqrt(
            (e1y * e2z - e1z * e2y) * (e1y * e2z - e1z * e2y) +
            (e1z * e2x - e1x * e2z) * (e1z * e2x - e1x * e2z) +
            (e1x * e2y - e1y * e2x) * (e1x * e2y - e1y * e2x));

        out.volume_mm3       += vol6;
        out.surface_area_mm2 += area2;

        auto extend = [](std::array<double, 3>& lo,
                         std::array<double, 3>& hi,
                         double x, double y, double z) {
            lo[0] = std::min(lo[0], x); hi[0] = std::max(hi[0], x);
            lo[1] = std::min(lo[1], y); hi[1] = std::max(hi[1], y);
            lo[2] = std::min(lo[2], z); hi[2] = std::max(hi[2], z);
        };
        extend(out.bbox_min, out.bbox_max, v0.x, v0.y, v0.z);
        extend(out.bbox_min, out.bbox_max, v1.x, v1.y, v1.z);
        extend(out.bbox_min, out.bbox_max, v2.x, v2.y, v2.z);

        if (have_attr) {
            const auto nid = mesh.triangle_node[t];
            auto& a = by_node[nid];
            a.triangles    += 1;
            a.surface_area += area2;
            extend(a.bbox_min, a.bbox_max, v0.x, v0.y, v0.z);
            extend(a.bbox_min, a.bbox_max, v1.x, v1.y, v1.z);
            extend(a.bbox_min, a.bbox_max, v2.x, v2.y, v2.z);
        }
    }
    out.volume_mm3       /= 6.0;
    out.surface_area_mm2 *= 0.5;

    // Materialise per-element list, sorted by node_id.
    std::vector<std::uint32_t> ids;
    ids.reserve(by_node.size());
    for (const auto& kv : by_node) ids.push_back(kv.first);
    std::sort(ids.begin(), ids.end());

    for (const auto id : ids) {
        const auto& a = by_node[id];
        FlatTopology::Element e;
        e.node_id      = id;
        e.triangles    = a.triangles;
        e.surface_area_mm2 = a.surface_area * 0.5;
        e.bbox_min = a.bbox_min;
        e.bbox_max = a.bbox_max;
        if (id < doc.nodes.size()) {
            const auto& n = doc.nodes[id];
            e.tag  = node_tag(n.type);
            e.name = node_name(n);
        } else {
            e.tag = "unknown";
        }
        out.elements.push_back(std::move(e));
    }
    return out;
}

// ─── File-to-file diff ───────────────────────────────────────────────
DiffReport flat_diff(const FlatEvalResult& a, const FlatEvalResult& b) {
    DiffReport out;

    auto volume = [](const FlatMesh& m) {
        double six_times = 0;
        for (std::size_t t = 0; t < m.triangle_count(); ++t) {
            const auto* i = &m.indices[3 * t];
            six_times += m.vertices[i[0]].dot(
                m.vertices[i[1]].cross(m.vertices[i[2]]));
        }
        return six_times / 6;
    };

    // Index parts by name.
    std::map<std::string, std::size_t> by_a, by_b;
    for (std::size_t i = 0; i < a.parts.size(); ++i) by_a[a.parts[i].name] = i;
    for (std::size_t i = 0; i < b.parts.size(); ++i) by_b[b.parts[i].name] = i;

    std::set<std::string> names;
    for (const auto& kv : by_a) names.insert(kv.first);
    for (const auto& kv : by_b) names.insert(kv.first);

    for (const auto& name : names) {
        DiffEntry e;
        e.part = name;
        if (auto it = by_a.find(name); it != by_a.end()) {
            e.in_a = true;
            e.volume_a = volume(a.parts[it->second].mesh);
            out.total_volume_a += e.volume_a;
        }
        if (auto it = by_b.find(name); it != by_b.end()) {
            e.in_b = true;
            e.volume_b = volume(b.parts[it->second].mesh);
            out.total_volume_b += e.volume_b;
        }
        if (e.in_a && e.in_b) {
            const auto& ma = a.parts[by_a[name]].mesh;
            const auto& mb = b.parts[by_b[name]].mesh;
            auto same = [](Vec3 l, Vec3 r) {
                return l.x == r.x && l.y == r.y && l.z == r.z;
            };
            if (ma.indices == mb.indices &&
                std::equal(ma.vertices.begin(), ma.vertices.end(),
                           mb.vertices.begin(), mb.vertices.end(), same)) {
                e.comparable = true;
            } else if (const auto sa = detail::solid_of(ma),
                                  sb = detail::solid_of(mb);
                       sa && sb) {
                e.comparable = true;
                e.differing_volume = std::max(
                    0.0, sa->Volume() + sb->Volume() -
                             2 * (*sa ^ *sb).Volume());
            }
        }
        out.entries.push_back(std::move(e));
    }
    return out;
}

// ─── Surface distance ────────────────────────────────────────────────
namespace {

struct Tri {
    Vec3 p[3];
    Vec3 lo, hi;        // bounding box
};

// The triangles of `mesh`, or only those that `element` produced.
std::vector<Tri> triangles_of(const FlatMesh& mesh,
                              std::optional<std::uint32_t> element = {}) {
    std::vector<Tri> out;
    const std::size_t n = mesh.triangle_count();
    if (element && mesh.triangle_node.size() != n) return out;
    for (std::size_t t = 0; t < n; ++t) {
        if (element && mesh.triangle_node[t] != *element) continue;
        Tri tri;
        for (int k = 0; k < 3; ++k) {
            const auto i = mesh.indices[3 * t + k];
            if (i >= mesh.vertices.size()) break;
            tri.p[k] = mesh.vertices[i];
            if (k == 2) {
                tri.lo = { std::min({ tri.p[0].x, tri.p[1].x, tri.p[2].x }),
                           std::min({ tri.p[0].y, tri.p[1].y, tri.p[2].y }),
                           std::min({ tri.p[0].z, tri.p[1].z, tri.p[2].z }) };
                tri.hi = { std::max({ tri.p[0].x, tri.p[1].x, tri.p[2].x }),
                           std::max({ tri.p[0].y, tri.p[1].y, tri.p[2].y }),
                           std::max({ tri.p[0].z, tri.p[1].z, tri.p[2].z }) };
                out.push_back(tri);
            }
        }
    }
    return out;
}

double box_distance_sq(const Tri& a, const Tri& b) {
    auto gap = [](double lo1, double hi1, double lo2, double hi2) {
        return std::max({ 0.0, lo1 - hi2, lo2 - hi1 });
    };
    const double dx = gap(a.lo.x, a.hi.x, b.lo.x, b.hi.x);
    const double dy = gap(a.lo.y, a.hi.y, b.lo.y, b.hi.y);
    const double dz = gap(a.lo.z, a.hi.z, b.lo.z, b.hi.z);
    return dx * dx + dy * dy + dz * dz;
}

// Closest point of a triangle to `p` (Ericson, Real-Time Collision
// Detection, 5.1.5).
Vec3 closest_on_triangle(Vec3 p, const Tri& t) {
    const Vec3 a = t.p[0], b = t.p[1], c = t.p[2];
    const Vec3 ab = b - a, ac = c - a, ap = p - a;
    const double d1 = ab.dot(ap), d2 = ac.dot(ap);
    if (d1 <= 0 && d2 <= 0) return a;
    const Vec3 bp = p - b;
    const double d3 = ab.dot(bp), d4 = ac.dot(bp);
    if (d3 >= 0 && d4 <= d3) return b;
    const double vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) return a + ab * (d1 / (d1 - d3));
    const Vec3 cp = p - c;
    const double d5 = ab.dot(cp), d6 = ac.dot(cp);
    if (d6 >= 0 && d5 <= d6) return c;
    const double vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) return a + ac * (d2 / (d2 - d6));
    const double va = d3 * d6 - d5 * d4;
    if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) {
        return b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
    }
    const double denom = va + vb + vc;
    return a + ab * (vb / denom) + ac * (vc / denom);
}

// Closest points of segments p1-q1 and p2-q2 (Ericson 5.1.9).
std::pair<Vec3, Vec3> closest_on_segments(Vec3 p1, Vec3 q1, Vec3 p2, Vec3 q2) {
    const Vec3 d1 = q1 - p1, d2 = q2 - p2, r = p1 - p2;
    const double a = d1.length_sq(), e = d2.length_sq(), f = d2.dot(r);
    double s = 0, t = 0;
    if (a > 0 && e > 0) {
        const double b = d1.dot(d2), c = d1.dot(r);
        const double denom = a * e - b * b;
        if (denom > 0) s = std::clamp((b * f - c * e) / denom, 0.0, 1.0);
        t = (b * s + f) / e;
        if (t < 0)      { t = 0; s = std::clamp(-c / a, 0.0, 1.0); }
        else if (t > 1) { t = 1; s = std::clamp((b - c) / a, 0.0, 1.0); }
    } else if (a > 0) {
        s = std::clamp(-d1.dot(r) / a, 0.0, 1.0);
    } else if (e > 0) {
        t = std::clamp(f / e, 0.0, 1.0);
    }
    return { p1 + d1 * s, p2 + d2 * t };
}

// Where segment p-q passes through the inside of a triangle.
std::optional<Vec3> segment_through_triangle(Vec3 p, Vec3 q, const Tri& t) {
    const Vec3 a = t.p[0], b = t.p[1], c = t.p[2];
    const Vec3 n = (b - a).cross(c - a);
    const double dp = n.dot(p - a), dq = n.dot(q - a);
    if (dp * dq > 0 || dp == dq) return std::nullopt;
    const Vec3 x = p + (q - p) * (dp / (dp - dq));
    if ((b - a).cross(x - a).dot(n) < 0 || (c - b).cross(x - b).dot(n) < 0 ||
        (a - c).cross(x - c).dot(n) < 0) {
        return std::nullopt;
    }
    return x;
}

struct Closest {
    double dist_sq;
    Vec3   a, b;
    bool   found = false;

    void offer(Vec3 pa, Vec3 pb) {
        const double d = (pa - pb).length_sq();
        if (d < dist_sq) { dist_sq = d; a = pa; b = pb; found = true; }
    }
};

void closest_of_triangles(const Tri& s, const Tri& t, Closest& best) {
    for (int i = 0; i < 3; ++i) {
        best.offer(s.p[i], closest_on_triangle(s.p[i], t));
        best.offer(closest_on_triangle(t.p[i], s), t.p[i]);
        for (int j = 0; j < 3; ++j) {
            const auto [pa, pb] = closest_on_segments(
                s.p[i], s.p[(i + 1) % 3], t.p[j], t.p[(j + 1) % 3]);
            best.offer(pa, pb);
        }
        if (auto x = segment_through_triangle(s.p[i], s.p[(i + 1) % 3], t)) {
            best.offer(*x, *x);
        }
        if (auto x = segment_through_triangle(t.p[i], t.p[(i + 1) % 3], s)) {
            best.offer(*x, *x);
        }
    }
}

// Every pair is a candidate, but a pair whose boxes are further apart than
// the best so far is skipped, and `b` sorted along x lets a run of them be
// skipped at once.
std::optional<SurfaceDistance> min_distance(const std::vector<Tri>& a,
                                            std::vector<Tri> b, double limit) {
    if (a.empty() || b.empty()) return std::nullopt;
    std::sort(b.begin(), b.end(),
              [](const Tri& l, const Tri& r) { return l.lo.x < r.lo.x; });
    Closest best{ limit * limit, {}, {} };
    for (const auto& s : a) {
        for (const auto& t : b) {
            const double dx = t.lo.x - s.hi.x;
            if (dx > 0 && dx * dx >= best.dist_sq) break;
            if (box_distance_sq(s, t) >= best.dist_sq) continue;
            closest_of_triangles(s, t, best);
        }
        if (best.found && best.dist_sq == 0) break;
    }
    if (!best.found) return std::nullopt;
    return SurfaceDistance{ std::sqrt(best.dist_sq), best.a, best.b };
}

}  // namespace

std::optional<SurfaceDistance> flat_min_distance(const FlatMesh& a,
                                                 const FlatMesh& b,
                                                 double limit) {
    return min_distance(triangles_of(a), triangles_of(b), limit);
}

FlatMesh merged_mesh(const std::vector<FlatEvalResult::Part>& parts) {
    FlatMesh out;
    for (const auto& p : parts) {
        const auto base = static_cast<std::uint32_t>(out.vertices.size());
        const auto& m = p.mesh;
        out.vertices.insert(out.vertices.end(), m.vertices.begin(),
                            m.vertices.end());
        out.normals.insert(out.normals.end(), m.normals.begin(),
                           m.normals.end());
        for (const auto i : m.indices) out.indices.push_back(base + i);
        out.triangle_node.insert(out.triangle_node.end(),
                                 m.triangle_node.begin(), m.triangle_node.end());
    }
    return out;
}

// ─── Measurement probes ──────────────────────────────────────────────
namespace {

struct ElementVerts {
    std::vector<std::uint32_t> vertex_indices;
    std::array<double, 3> bbox_min{  kInf,  kInf,  kInf };
    std::array<double, 3> bbox_max{ -kInf, -kInf, -kInf };
    bool populated = false;
};

std::unordered_map<std::uint32_t, ElementVerts>
collect_verts_for(const FlatMesh& mesh,
                  const std::vector<std::uint32_t>& wanted)
{
    std::unordered_map<std::uint32_t, ElementVerts> out;
    if (mesh.triangle_node.size() != mesh.indices.size() / 3) return out;

    std::unordered_map<std::uint32_t,
                       std::unordered_map<std::uint32_t, std::uint8_t>> seen;
    std::unordered_map<std::uint32_t, std::uint8_t> wanted_set;
    for (auto id : wanted) {
        wanted_set[id] = 1;
        out[id];   // default-construct entry so size_check is correct
    }

    const std::size_t ntri = mesh.indices.size() / 3;
    for (std::size_t t = 0; t < ntri; ++t) {
        const auto eid = mesh.triangle_node[t];
        if (!wanted_set.count(eid)) continue;
        auto& ev = out[eid];
        auto& s = seen[eid];
        for (int c = 0; c < 3; ++c) {
            const auto vi = mesh.indices[t * 3 + c];
            if (vi >= mesh.vertices.size()) continue;
            if (s.emplace(vi, 1).second) {
                ev.vertex_indices.push_back(vi);
                const auto& v = mesh.vertices[vi];
                ev.bbox_min[0] = std::min(ev.bbox_min[0], v.x);
                ev.bbox_min[1] = std::min(ev.bbox_min[1], v.y);
                ev.bbox_min[2] = std::min(ev.bbox_min[2], v.z);
                ev.bbox_max[0] = std::max(ev.bbox_max[0], v.x);
                ev.bbox_max[1] = std::max(ev.bbox_max[1], v.y);
                ev.bbox_max[2] = std::max(ev.bbox_max[2], v.z);
            }
        }
        ev.populated = true;
    }
    return out;
}

const char* kind_name(MeasureKind k) {
    switch (k) {
        case MeasureKind::Bbox:         return "bbox";
        case MeasureKind::DistanceMin:  return "min-distance";
        case MeasureKind::DistanceMean: return "mean-distance";
        case MeasureKind::DistanceMax:  return "max-distance";
    }
    return "unknown";
}

}  // namespace

MeasureResult flat_measure(const FlatMesh& mesh,
                            const std::vector<MeasureProbe>& probes) {
    MeasureResult out;
    out.items.reserve(probes.size());

    std::vector<std::uint32_t> ids;
    ids.reserve(probes.size() * 2);
    for (const auto& p : probes) {
        ids.push_back(p.element_a);
        if (p.kind != MeasureKind::Bbox) ids.push_back(p.element_b);
    }
    auto verts = collect_verts_for(mesh, ids);

    for (const auto& p : probes) {
        MeasureItem it;
        it.kind      = kind_name(p.kind);
        it.element_a = p.element_a;
        it.element_b = p.element_b;

        const auto a_it = verts.find(p.element_a);
        if (a_it == verts.end() || !a_it->second.populated) {
            it.error = "element_a produced no triangles";
            out.items.push_back(std::move(it));
            continue;
        }
        const auto& ev_a = a_it->second;

        if (p.kind == MeasureKind::Bbox) {
            it.bbox_min = ev_a.bbox_min;
            it.bbox_max = ev_a.bbox_max;
            it.size = {
                ev_a.bbox_max[0] - ev_a.bbox_min[0],
                ev_a.bbox_max[1] - ev_a.bbox_min[1],
                ev_a.bbox_max[2] - ev_a.bbox_min[2],
            };
            it.ok = true;
            out.items.push_back(std::move(it));
            continue;
        }

        const auto b_it = verts.find(p.element_b);
        if (b_it == verts.end() || !b_it->second.populated) {
            it.error = "element_b produced no triangles";
            out.items.push_back(std::move(it));
            continue;
        }
        const auto& ev_b = b_it->second;

        // Single pass over the cross-product collects min/sum/max.
        // Brute-force O(|A|*|B|); fine for the per-element scale most
        // probes operate at (rarely more than a few hundred verts).
        double best = kInf;   // vertex to vertex
        double worst = 0;
        double sum = 0;
        std::uint64_t count = 0;
        for (const auto ia : ev_a.vertex_indices) {
            const auto& va = mesh.vertices[ia];
            for (const auto ib : ev_b.vertex_indices) {
                const auto& vb = mesh.vertices[ib];
                const double dx = va.x - vb.x;
                const double dy = va.y - vb.y;
                const double dz = va.z - vb.z;
                const double d = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (d < best)  best  = d;
                if (d > worst) worst = d;
                sum += d;
                ++count;
            }
        }
        it.pair_count = count;
        switch (p.kind) {
            case MeasureKind::DistanceMin: {
                const auto d = min_distance(triangles_of(mesh, p.element_a),
                                            triangles_of(mesh, p.element_b),
                                            kInf);
                it.distance  = d ? d->distance : best;
                if (d) {
                    it.closest_a = { d->a.x, d->a.y, d->a.z };
                    it.closest_b = { d->b.x, d->b.y, d->b.z };
                }
                break;
            }
            case MeasureKind::DistanceMax:  it.distance = worst; break;
            case MeasureKind::DistanceMean:
                it.distance = (count > 0) ? sum / static_cast<double>(count) : 0;
                break;
            default: break;   // Bbox handled above
        }
        it.ok = true;
        out.items.push_back(std::move(it));
    }
    return out;
}

// ─── Hole inventory ──────────────────────────────────────────────────
namespace {

bool is_circle_extrude(const Document& doc, std::uint32_t idx) {
    if (idx >= doc.nodes.size() || doc.nodes[idx].type != NodeType::Extrude) {
        return false;
    }
    int circles = 0, others = 0;
    for (const auto& c : doc.children(idx)) {
        if (c.dead) continue;
        (c.type == NodeType::Circle ? circles : others)++;
    }
    return circles == 1 && others == 0;
}

// A cylindrical wall a circle cutter left in the material.
struct Bore {
    std::uint32_t node = 0;     // the cutter
    Vec3   axis;
    Vec3   centre;              // a point on the axis
    Vec3   edge;                // from there to a corner of the wall
    double radius = 0;
    double lo = 0, hi = 0;      // extent of the wall along the axis
    bool   notch = false;       // goes less than half way round
    bool   floor_lo = false, floor_hi = false;
};

// Two directions square to `axis` and to each other.
std::pair<Vec3, Vec3> square_to(Vec3 axis) {
    const Vec3 helper = std::fabs(axis.x) < 0.9 ? Vec3{ 1, 0, 0 }
                                                : Vec3{ 0, 1, 0 };
    const Vec3 u = axis.cross(helper).normalized();
    return { u, axis.cross(u) };
}

// Where the finished part crosses two lines along each bore, one in its
// middle and one beside its wall: `up` where one that goes along the axis
// comes out of the material.
struct Crossing { double along; bool up; };
struct Across { std::vector<Crossing> middle, side; };
std::vector<Across> crossings(const FlatMesh& mesh,
                              const std::vector<Bore>& bores) {
    std::vector<Across> out(bores.size());
    // Holes with one axis are looked up together, by their place along `u`.
    struct Line { double x, y; std::vector<Crossing>* met; };
    std::vector<std::pair<Vec3, std::vector<Line>>> groups;
    for (std::size_t i = 0; i < bores.size(); ++i) {
        const auto& b = bores[i];
        auto group = std::find_if(groups.begin(), groups.end(), [&](const auto& g) {
            return g.first.dot(b.axis) > 1 - 1e-15;
        });
        if (group == groups.end()) group = groups.insert(group, { b.axis, {} });
        const auto [u, v] = square_to(group->first);
        const double x = b.centre.dot(u), y = b.centre.dot(v);
        const double ex = b.edge.dot(u), ey = b.edge.dot(v);
        // Beside the centre and beside the corner's own line, where edges
        // of a floor like to run.
        group->second.push_back({ x + 0.0123 * b.radius, y + 0.0071 * b.radius,
                                  &out[i].middle });
        group->second.push_back({ x + 0.98 * ex - 0.0031 * ey,
                                  y + 0.98 * ey + 0.0031 * ex, &out[i].side });
    }
    for (auto& [axis, lines] : groups) {
        const auto [u, v] = square_to(axis);
        std::sort(lines.begin(), lines.end(),
                  [](const Line& l, const Line& r) { return l.x < r.x; });
        for (std::size_t t = 0; t < mesh.triangle_count(); ++t) {
            double x[3], y[3], z[3];
            for (int k = 0; k < 3; ++k) {
                const Vec3& p = mesh.vertices[mesh.indices[3 * t + k]];
                x[k] = p.dot(u); y[k] = p.dot(v); z[k] = p.dot(axis);
            }
            const double twice = (x[1] - x[0]) * (y[2] - y[0]) -
                                 (x[2] - x[0]) * (y[1] - y[0]);
            if (twice == 0) continue;
            const auto [left, right] = std::minmax({ x[0], x[1], x[2] });
            for (auto l = std::lower_bound(lines.begin(), lines.end(), left,
                     [](const Line& a, double at) { return a.x < at; });
                 l != lines.end() && l->x <= right; ++l) {
                double along = 0;
                bool inside = true;
                for (int k = 0; k < 3 && inside; ++k) {
                    const int a = (k + 1) % 3, b = (k + 2) % 3;
                    const double share = ((x[a] - l->x) * (y[b] - l->y) -
                                          (x[b] - l->x) * (y[a] - l->y)) / twice;
                    inside = share >= 0;
                    along += share * z[k];
                }
                if (inside) l->met->push_back({ along, twice > 0 });
            }
        }
    }
    return out;
}

// The stretches of [lo, hi] that a line runs outside the material.
using Stretch = std::pair<double, double>;
std::vector<Stretch> open_along(std::vector<Crossing> met, double lo, double hi) {
    std::sort(met.begin(), met.end(),
              [](const Crossing& l, const Crossing& r) { return l.along < r.along; });
    std::vector<Stretch> out;
    double from = -kInf;
    for (const auto& c : met) {
        if (c.up) {
            from = c.along;
        } else {
            out.push_back({ from, c.along });
            from = kInf;
        }
    }
    if (from < kInf) out.push_back({ from, kInf });
    for (auto& [begin, end] : out) {
        begin = std::max(begin, lo);
        end   = std::min(end, hi);
    }
    out.erase(std::remove_if(out.begin(), out.end(),
                  [](const Stretch& s) { return s.second <= s.first; }),
              out.end());
    return out;
}

// The holes a wall leaves. A solid that stands across it, put there after
// the cut, closes it or makes two of it; one that fills only the middle, as
// the post in a ring groove does, leaves it open at the side.
std::vector<Bore> open_stretches(const Bore& wall, const Across& across) {
    const double close = 1e-6 * (wall.hi - wall.lo + wall.radius);
    auto open = open_along(across.middle, wall.lo, wall.hi);
    const auto side = open_along(across.side, wall.lo, wall.hi);
    open.insert(open.end(), side.begin(), side.end());
    std::sort(open.begin(), open.end());
    std::vector<Bore> out;
    for (const auto& [lo, hi] : open) {
        if (!out.empty() && lo <= out.back().hi + close) {
            out.back().hi = std::max(out.back().hi, hi);
        } else {
            out.push_back(wall);
            out.back().lo = lo;
            out.back().hi = hi;
        }
    }
    out.erase(std::remove_if(out.begin(), out.end(),
                  [&](const Bore& b) { return b.hi - b.lo <= close; }), out.end());
    // A groove so narrow that both lines run through its post.
    if (out.empty()) return { wall };

    // An end inside the wall is a floor, and so is the cone or dome a drill
    // leaves beyond it: that begins at the wall and is deepest in the middle.
    // Material behind a gap is as far away at the wall as in the middle.
    auto beyond = [&](const std::vector<Crossing>& met, double end, bool below) {
        double nearest = kInf;
        for (const auto& c : met) {
            const double d = below ? end - c.along : c.along - end;
            if (c.up == below && d >= -close) nearest = std::min(nearest, d);
        }
        return nearest;
    };
    for (auto& b : out) {
        auto floor = [&](double end, bool below) {
            const double middle = beyond(across.middle, end, below);
            return middle <= 5 * wall.radius + close &&
                   beyond(across.side, end, below) <= 0.3 * middle + close;
        };
        b.floor_lo = b.lo > wall.lo + close || wall.floor_lo || floor(b.lo, true);
        b.floor_hi = b.hi < wall.hi - close || wall.floor_hi || floor(b.hi, false);
    }
    return out;
}

// Circle through points in a plane (Kasa's least-squares fit).
bool fit_circle(const std::vector<std::array<double, 2>>& pts,
                double& cx, double& cy, double& r) {
    double mx = 0, my = 0;
    for (const auto& p : pts) { mx += p[0]; my += p[1]; }
    mx /= static_cast<double>(pts.size());
    my /= static_cast<double>(pts.size());
    double suu = 0, suv = 0, svv = 0, suuu = 0, svvv = 0, suvv = 0, svuu = 0;
    for (const auto& p : pts) {
        const double u = p[0] - mx, v = p[1] - my;
        suu += u * u; suv += u * v; svv += v * v;
        suuu += u * u * u; svvv += v * v * v;
        suvv += u * v * v; svuu += v * u * u;
    }
    const double det = suu * svv - suv * suv;
    if (std::fabs(det) < 1e-12 * (suu + svv) * (suu + svv) || det == 0) {
        return false;
    }
    const double bu = (suuu + suvv) / 2, bv = (svvv + svuu) / 2;
    const double uc = (bu * svv - bv * suv) / det;
    const double vc = (bv * suu - bu * suv) / det;
    cx = uc + mx;
    cy = vc + my;
    r = std::sqrt(uc * uc + vc * vc +
                  (suu + svv) / static_cast<double>(pts.size()));
    return true;
}

// `tris` are the flats of one wall; `id` numbers the points of the mesh.
std::optional<Bore> read_bore(const FlatMesh& mesh,
                              const std::vector<std::uint32_t>& id,
                              const std::vector<std::uint32_t>& tris) {
    // The wall's normals are square to the axis, so the axis is the
    // direction in which they have the least.
    double m[3][3] = {};
    double total_area = 0;
    std::vector<Vec3> normals;      // as long as twice the area
    for (const auto t : tris) {
        const auto* i = &mesh.indices[3 * t];
        const Vec3& p = mesh.vertices[i[0]];
        const Vec3 n = (mesh.vertices[i[1]] - p).cross(mesh.vertices[i[2]] - p);
        normals.push_back(n);
        const double area = n.length() / 2;
        if (area <= 0) continue;
        total_area += area;
        const double v[3] = { n.x, n.y, n.z };
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) m[r][c] += v[r] * v[c] / area;
    }
    // Slivers left by the cut have no reliable normal.
    auto is_sliver = [&](const Vec3& n) {
        return n.length() < 2e-9 * total_area;
    };
    double evec[3][3], eval[3];
    jacobi_3x3(m, evec, eval);
    const auto k = std::min_element(eval, eval + 3) - eval;
    Bore bore;
    bore.axis = Vec3{ evec[0][k], evec[1][k], evec[2][k] }.normalized();
    // One sign for the axis, whichever way the eigenvector came out.
    const double big = std::fabs(bore.axis.x) >= std::fabs(bore.axis.y) &&
                       std::fabs(bore.axis.x) >= std::fabs(bore.axis.z)
        ? bore.axis.x
        : (std::fabs(bore.axis.y) >= std::fabs(bore.axis.z) ? bore.axis.y
                                                            : bore.axis.z);
    if (big < 0) bore.axis = bore.axis * -1.0;

    // The points where two flats meet are corners of the cutter, on the
    // circle. Others lie on a flat, where something else cut the wall.
    const auto [u, v] = square_to(bore.axis);
    struct Point { Vec3 normal; double x, y, along; bool corner; };
    std::map<std::uint32_t, Point> points;
    for (std::size_t i = 0; i < tris.size(); ++i) {
        if (is_sliver(normals[i])) continue;
        const Vec3 n = normals[i].normalized();
        if (std::fabs(n.dot(bore.axis)) > 1e-3) return std::nullopt;
        for (int c = 0; c < 3; ++c) {
            const auto index = mesh.indices[3 * tris[i] + c];
            const Vec3& p = mesh.vertices[index];
            const auto [at, fresh] = points.try_emplace(id[index],
                Point{ n, p.dot(u), p.dot(v), p.dot(bore.axis), false });
            if (!fresh && at->second.normal.dot(n) < 1 - 1e-8) {
                at->second.corner = true;
            }
        }
    }
    std::vector<std::array<double, 2>> corners;
    for (const auto& [i, p] : points) {
        if (p.corner) corners.push_back({ p.x, p.y });
    }
    double cx = 0, cy = 0;
    if (corners.size() < 3 || !fit_circle(corners, cx, cy, bore.radius)) {
        return std::nullopt;
    }
    bore.centre = u * cx + v * cy;

    // The wall stands on the lines the cutter's corners drew: where round
    // the axis each is, and how far along it the wall reaches.
    struct Line { double angle, lo, hi; };
    std::vector<Line> lines;
    const double pi = std::acos(-1.0);
    constexpr double kSameLine = 1e-6;
    for (const auto& [i, p] : points) {
        const double d = std::hypot(p.x - cx, p.y - cy);
        // Half way along a side, a hexagon is this much nearer the axis.
        if (d > bore.radius * (1 + 1e-6) || d < bore.radius * 0.86) {
            return std::nullopt;
        }
        if (d < bore.radius * (1 - 1e-6)) continue;
        double angle = std::atan2(p.y - cy, p.x - cx);
        if (angle > pi - kSameLine) angle -= 2 * pi;
        lines.push_back({ angle, p.along, p.along });
    }
    std::sort(lines.begin(), lines.end(),
              [](const Line& l, const Line& r) { return l.angle < r.angle; });
    std::size_t n = 0;
    for (const auto& l : lines) {
        if (n > 0 && l.angle - lines[n - 1].angle < kSameLine) {
            lines[n - 1].lo = std::min(lines[n - 1].lo, l.lo);
            lines[n - 1].hi = std::max(lines[n - 1].hi, l.hi);
        } else {
            lines[n++] = l;
        }
    }
    if (n == 0) return std::nullopt;
    lines.resize(n);
    const double at = lines.front().angle;
    bore.edge = (u * std::cos(at) + v * std::sin(at)) * bore.radius;
    double widest = lines.front().angle + 2 * pi - lines.back().angle;
    for (std::size_t i = 1; i < n; ++i) {
        widest = std::max(widest, lines[i].angle - lines[i - 1].angle);
    }
    bore.notch = widest > pi - kSameLine;
    // A mouth cut at a slant reaches further along some lines than others.
    // The middle one is where the axis meets it.
    auto middle = [&](double Line::* end) {
        std::vector<double> ends;
        for (const auto& l : lines) ends.push_back(l.*end);
        std::sort(ends.begin(), ends.end());
        return (ends[(n - 1) / 2] + ends[n / 2]) / 2;
    };
    bore.lo = middle(&Line::lo);
    bore.hi = middle(&Line::hi);
    return bore;
}

std::string axis_label(Vec3 a) {
    if (std::fabs(a.x) > 1 - 1e-9) return "x";
    if (std::fabs(a.y) > 1 - 1e-9) return "y";
    if (std::fabs(a.z) > 1 - 1e-9) return "z";
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.3f %.3f %.3f", a.x, a.y, a.z);
    return buf;
}

}  // namespace

HoleReport flat_holes(const Document& doc, const FlatEvalResult& result) {
    HoleReport out;
    for (const auto& part : result.parts) {
        const auto& mesh = part.mesh;
        const auto ntri = static_cast<std::uint32_t>(mesh.triangle_count());
        if (mesh.triangle_node.size() != ntri) continue;
        const auto id = weld(mesh);

        // Join the flats of each circle cutter into walls. Seen from inside
        // a hole its flats lean towards each other. The floor stands square
        // to them, and where two holes run into each other the wall bends
        // the other way: neither is part of the wall.
        auto unit_normal = [&](std::uint32_t t) {
            const auto* i = &mesh.indices[3 * t];
            const Vec3& p = mesh.vertices[i[0]];
            return (mesh.vertices[i[1]] - p)
                .cross(mesh.vertices[i[2]] - p).normalized();
        };
        constexpr double kFlat = 1 - 1e-9;
        Shells shells;
        shells.parent.resize(ntri);
        struct Side { std::uint32_t tri, opposite; };
        std::map<std::pair<std::uint32_t, std::uint64_t>, Side> first;
        std::vector<std::uint32_t> cut;
        struct Floor { std::uint32_t wall, floor; };
        std::vector<Floor> floors;
        std::unordered_set<std::uint32_t> bent;     // beside a flat that leans
        std::unordered_map<std::uint32_t, bool> cutter;
        for (std::uint32_t t = 0; t < ntri; ++t) {
            shells.parent[t] = t;
            const auto node = mesh.triangle_node[t];
            auto it = cutter.find(node);
            if (it == cutter.end()) {
                it = cutter.emplace(node, is_circle_extrude(doc, node)).first;
            }
            if (!it->second) continue;
            cut.push_back(t);
            for (int k = 0; k < 3; ++k) {
                const auto a = mesh.indices[3 * t + k];
                const auto key = edge_key(id[a], id[mesh.indices[3 * t + (k + 1) % 3]]);
                const Side side{ t, mesh.indices[3 * t + (k + 2) % 3] };
                const auto [slot, fresh] =
                    first.emplace(std::pair{ node, key }, side);
                if (fresh) continue;
                const auto other = slot->second.tri;
                const Vec3 n = unit_normal(other);
                const double turn = n.dot(unit_normal(t));
                const bool leans = n.dot(mesh.vertices[side.opposite] -
                                         mesh.vertices[a]) > 0;
                if (turn > kFlat) {
                    shells.unite(other, t);
                } else if (leans && turn > 0.1) {
                    shells.unite(other, t);
                    bent.insert(t);
                } else if (leans && std::fabs(turn) < 1e-3) {
                    floors.push_back({ other, t });
                    floors.push_back({ t, other });
                }
            }
        }
        std::map<std::uint32_t, std::vector<std::uint32_t>> surfaces;
        std::unordered_set<std::uint32_t> walls;
        for (const auto t : bent) walls.insert(shells.find(t));
        for (const auto t : cut) {
            const auto root = shells.find(t);
            if (walls.count(root)) surfaces[root].push_back(t);
        }
        std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> floors_of;
        for (const auto& f : floors) floors_of[shells.find(f.wall)].push_back(f.floor);

        // One hole for each wall: a cutter that crosses a cavity leaves
        // two, each as deep as the material it went through.
        std::vector<Bore> bores;
        std::set<std::uint32_t> unread;
        for (const auto& [root, tris] : surfaces) {
            auto bore = read_bore(mesh, id, tris);
            if (!bore) {
                unread.insert(mesh.triangle_node[root]);
                continue;
            }
            if (bore->notch) continue;
            bore->node = mesh.triangle_node[root];
            for (const auto t : floors_of[root]) {
                (mesh.vertices[mesh.indices[3 * t]].dot(bore->axis) <
                         (bore->lo + bore->hi) / 2
                     ? bore->floor_lo : bore->floor_hi) = true;
            }
            bores.push_back(*bore);
        }

        out.unread += unread.size();

        std::vector<Bore> found;
        const auto across = crossings(mesh, bores);
        for (std::size_t i = 0; i < bores.size(); ++i) {
            for (const auto& b : open_stretches(bores[i], across[i])) found.push_back(b);
        }

        const auto first_entry = out.entries.size();
        for (const auto& b : found) {
            HoleEntry e;
            e.node_id   = b.node;
            e.part_name = part.name;
            e.diameter  = 2 * b.radius;
            e.depth     = b.hi - b.lo;
            e.through   = !b.floor_lo && !b.floor_hi;
            e.closed    = b.floor_lo && b.floor_hi;
            e.axis      = axis_label(b.axis);
            // The mouth: the open end, the upper one if both are open.
            const double mouth = (b.floor_hi && !b.floor_lo) ? b.lo : b.hi;
            const Vec3 at = b.centre + b.axis * mouth;
            // Without the rounding errors, which would decide the order below.
            auto clean = [](double v) { return std::round(v * 1e9) / 1e9 + 0.0; };
            e.at = { clean(at.x), clean(at.y), clean(at.z) };
            out.entries.push_back(std::move(e));
        }
        std::sort(out.entries.begin() + static_cast<std::ptrdiff_t>(first_entry),
                  out.entries.end(),
                  [](const HoleEntry& l, const HoleEntry& r) {
                      return l.at < r.at;
                  });
    }
    return out;
}

// ─── Cross-section ───────────────────────────────────────────────────
namespace {

// An outline without the points on its straight sides, where the plane
// crossed the edges between the triangles of a flat face.
std::vector<std::array<double, 2>> corners(const manifold::SimplePolygon& loop) {
    std::vector<std::array<double, 2>> out;
    if (loop.empty()) return out;
    // The point furthest out is a corner.
    const auto first = std::max_element(loop.begin(), loop.end(),
        [](const auto& l, const auto& r) {
            return std::pair(l.x, l.y) < std::pair(r.x, r.y);
        }) - loop.begin();
    auto last = loop[static_cast<std::size_t>(first)];
    out.push_back({ last.x, last.y });
    for (std::size_t i = 1; i < loop.size(); ++i) {
        const auto at   = static_cast<std::size_t>(first) + i;
        const auto& p   = loop[at % loop.size()];
        const auto& q   = loop[(at + 1) % loop.size()];
        const double ax = p.x - last.x, ay = p.y - last.y;
        const double bx = q.x - p.x, by = q.y - p.y;
        if (std::fabs(ax * by - ay * bx) <=
            1e-6 * std::hypot(ax, ay) * std::hypot(bx, by)) continue;
        out.push_back({ p.x, p.y });
        last = p;
    }
    return out;
}

}  // namespace

SectionResult flat_section(const FlatMesh& mesh, std::string_view plane,
                           double at) {
    SectionResult out;
    // Rotate the part so that the two axes drawn become x and y; Manifold
    // slices at a height in z.
    manifold::mat3x4 turn;
    double height = at;
    if (plane == "xy") {
        turn = manifold::mat3x4({ 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0, 0, 0 });
    } else if (plane == "xz") {
        turn = manifold::mat3x4({ 1, 0, 0 }, { 0, 0, -1 }, { 0, 1, 0 }, { 0, 0, 0 });
        height = -at;
    } else if (plane == "yz") {
        turn = manifold::mat3x4({ 0, 0, 1 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 0 });
    } else {
        out.error = "plane must be xy, xz or yz";
        return out;
    }
    if (mesh.indices.empty()) return out;
    try {
        const auto solid = detail::to_manifold(mesh);
        if (solid.Status() != manifold::Manifold::Error::NoError) {
            out.error = "the part is not a closed solid";
            return out;
        }
        for (const auto& loop : solid.Transform(turn).Slice(height)) {
            SectionOutline o;
            o.min = {  kInf,  kInf };
            o.max = { -kInf, -kInf };
            for (std::size_t i = 0; i < loop.size(); ++i) {
                const auto& p = loop[i];
                const auto& q = loop[(i + 1) % loop.size()];
                o.area += (p.x * q.y - q.x * p.y) / 2;
                o.min = { std::min(o.min[0], p.x), std::min(o.min[1], p.y) };
                o.max = { std::max(o.max[0], p.x), std::max(o.max[1], p.y) };
            }
            o.points = corners(loop);
            out.outlines.push_back(std::move(o));
        }
    } catch (const std::exception& e) {
        out.error = e.what();
    }
    return out;
}

// ─── Wall-thickness analysis ─────────────────────────────────────────
namespace {

// Ray-triangle intersection (Möller–Trumbore). Returns the ray-
// parameter t (distance along the unit-length ray) of the closest
// hit, or a negative number on miss. Backface hits are returned too —
// the caller decides whether to filter; we want them because the
// inward ray naturally hits the *back side* of the opposite wall.
double ray_triangle_distance(double rx, double ry, double rz,
                              double dx, double dy, double dz,
                              double v0x, double v0y, double v0z,
                              double v1x, double v1y, double v1z,
                              double v2x, double v2y, double v2z) {
    const double e1x = v1x - v0x, e1y = v1y - v0y, e1z = v1z - v0z;
    const double e2x = v2x - v0x, e2y = v2y - v0y, e2z = v2z - v0z;
    // h = d × e2
    const double hx = dy * e2z - dz * e2y;
    const double hy = dz * e2x - dx * e2z;
    const double hz = dx * e2y - dy * e2x;
    const double a  = e1x * hx + e1y * hy + e1z * hz;
    // Edge-on, whatever the size of the triangle.
    if (a * a < 1e-18 * (e1x * e1x + e1y * e1y + e1z * e1z) *
                        (e2x * e2x + e2y * e2y + e2z * e2z)) {
        return -1;
    }
    const double f = 1.0 / a;
    const double sx = rx - v0x, sy = ry - v0y, sz = rz - v0z;
    // The slack lets a ray through the seam of two triangles hit one.
    constexpr double kSlack = 1e-9;
    const double u = f * (sx * hx + sy * hy + sz * hz);
    if (u < -kSlack || u > 1 + kSlack) return -1;
    const double qx = sy * e1z - sz * e1y;
    const double qy = sz * e1x - sx * e1z;
    const double qz = sx * e1y - sy * e1x;
    const double v = f * (dx * qx + dy * qy + dz * qz);
    if (v < -kSlack || u + v > 1 + kSlack) return -1;
    const double t = f * (e2x * qx + e2y * qy + e2z * qz);
    return t;   // negative iff hit is behind the ray origin
}

}  // namespace

WallThicknessReport flat_wall_thickness(const FlatMesh& mesh,
                                          const WallThicknessOptions& opts) {
    WallThicknessReport out;
    const auto tris = triangles_of(mesh);
    if (tris.empty()) return out;

    // Rays start at the middle of each triangle and just inside each of
    // its corners, and run into the solid square to the triangle. A flat
    // wall has vertices only at its corners, where a normal averaged over
    // the faces that meet there would point along the wall, not through it.
    constexpr int kPerTriangle = 4;
    constexpr double kInset = 0.02;
    const std::size_t rays = tris.size() * kPerTriangle;
    const std::size_t step = opts.max_samples == 0
        ? 1 : (rays + opts.max_samples - 1) / opts.max_samples;

    std::vector<WallThicknessSample> hits;
    for (std::size_t r = 0; r < rays; r += step) {
        const std::size_t t = r / kPerTriangle;
        const auto& tri = tris[t];
        const Vec3 normal = (tri.p[1] - tri.p[0]).cross(tri.p[2] - tri.p[0]);
        const double twice_area = normal.length();
        if (twice_area <= 0) continue;
        const Vec3 d = normal * (-1 / twice_area);
        const Vec3 centre = (tri.p[0] + tri.p[1] + tri.p[2]) / 3;
        const int k = static_cast<int>(r % kPerTriangle);
        const Vec3 from = k == 3
            ? centre : tri.p[k] + (centre - tri.p[k]) * kInset;
        ++out.samples;

        double best = kInf;
        for (std::size_t o = 0; o < tris.size(); ++o) {
            if (o == t) continue;
            const auto& q = tris[o].p;
            const double dist = ray_triangle_distance(
                from.x, from.y, from.z, d.x, d.y, d.z,
                q[0].x, q[0].y, q[0].z, q[1].x, q[1].y, q[1].z,
                q[2].x, q[2].y, q[2].z);
            if (dist >= opts.min_thickness_mm && dist < best) best = dist;
        }
        if (best == kInf) {
            ++out.samples_with_no_hit;
            continue;
        }
        ++out.samples_with_hit;
        hits.push_back({ { from.x, from.y, from.z }, best,
                         t < mesh.triangle_node.size() ? mesh.triangle_node[t]
                                                       : NO_NODE });
    }

    if (hits.empty()) return out;
    std::stable_sort(hits.begin(), hits.end(),
                     [](const auto& l, const auto& r) {
                         return l.thickness_mm < r.thickness_mm;
                     });
    auto pct = [&](double p) {
        return hits[static_cast<std::size_t>(
                        p * static_cast<double>(hits.size() - 1))]
            .thickness_mm;
    };
    out.min_mm    = hits.front().thickness_mm;
    out.p1_mm     = pct(0.01);
    out.p10_mm    = pct(0.10);
    out.median_mm = pct(0.50);
    out.max_mm    = hits.back().thickness_mm;
    for (const auto& h : hits) out.mean_mm += h.thickness_mm;
    out.mean_mm /= static_cast<double>(hits.size());
    hits.resize(std::min<std::size_t>(hits.size(), opts.hotspot_count));
    out.hotspots = std::move(hits);
    return out;
}

}  // namespace cadml::engine
