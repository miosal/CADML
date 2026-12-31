// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#pragma once

#include <cadml/engine/flat_evaluator.hpp>

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cadml::engine {

// ── Mass properties (volume / surface / COM / inertia) ────────────────
//
// Computed from triangle data via the divergence theorem and the
// Mirtich (1996) closed-form integration. The numbers mean something only
// when `is_watertight` is true.
struct MassProperties {
    double volume_mm3        = 0;   // signed; sign reflects winding
    double surface_area_mm2  = 0;
    std::array<double, 3> center_of_mass{ 0, 0, 0 };

    // Inertia tensor (symmetric, 3×3) about the *origin* of the
    // mesh's local frame, row-major. Units:
    //   - When `density_kg_per_m3 == 0` (the geometry-only path), the
    //     tensor is the pure ∫(...) mm⁵ integral — i.e. mass-density
    //     has not been folded in. These are mm⁵ geometric moments.
    //   - When `density_kg_per_m3 > 0`, the integrals are multiplied
    //     by ρ in kg/mm³ so the result is in kg · mm².
    // `inertia_com` is the same tensor parallel-axis-shifted to the
    // centre of mass, in the same units.
    std::array<double, 9> inertia_origin{};   // row-major
    std::array<double, 9> inertia_com{};      // row-major (parallel-axis shifted)

    // Density × volume. When `density_kg_per_m3` is 0 (the default in
    // `flat_mass_properties`), `mass_kg = 0` and the caller is
    // expected to apply density externally.
    double density_kg_per_m3 = 0;
    double mass_kg           = 0;

    // The surface is closed and faces outwards: every edge joins two
    // triangles and the volume is positive.
    bool is_watertight       = false;
    std::uint64_t degenerate_triangles = 0;
};

// `unit_to_mm` is the linear scale factor from the document's units
// to millimetres (see `cadml::units_to_mm_scale`). Defaults to 1.0
// — the historical assumption that the FlatMesh is already in mm.
// Pass the correct scale for `units in` / `units m` etc. to get
// real-unit volume / mass / inertia. The output fields keep their
// `_mm3` / `_mm2` / kg·mm² suffixes; they describe the physical
// unit, not the document's authoring unit.
MassProperties flat_mass_properties(const FlatMesh& mesh,
                                     double density_kg_per_m3 = 0,
                                     double unit_to_mm = 1.0);

// ── Bounding shapes ──────────────────────────────────────────────────
struct BoundingShapes {
    // Axis-aligned bounding box in the local frame.
    std::array<double, 3> aabb_min{ 0, 0, 0 };
    std::array<double, 3> aabb_max{ 0, 0, 0 };

    // **Principal-axes box**: PCA-aligned box whose axes are the
    // covariance eigenvectors. This is NOT the minimum-volume
    // oriented bounding box (OBB) — for an asymmetric mass
    // distribution the PCA axes point along the principal moments,
    // not the tightest enclosure, and the resulting box can exceed
    // the AABB. We deliberately don't call this "OBB" to avoid the
    // false promise; a rotating-calipers / Klee min-OBB would be a
    // separate refactor.
    //
    // `principal_box_axes` rows are the principal axes (unit
    // vectors); `principal_box_extents` are the half-widths in each
    // axis; `principal_box_center` is the centre point.
    std::array<double, 9> principal_box_axes{};
    std::array<double, 3> principal_box_extents{ 0, 0, 0 };
    std::array<double, 3> principal_box_center{ 0, 0, 0 };
    double                principal_box_volume_mm3 = 0;

    // Ritter's bounding sphere (small, fast, 5–10 % larger than the
    // optimal Welzl sphere). Sufficient for shipping volume / fixture
    // selection; use a tighter algorithm for collision.
    std::array<double, 3> sphere_center{ 0, 0, 0 };
    double                sphere_radius = 0;

    // Bounding cylinder per principal axis (X / Y / Z). For each axis:
    //   - cyl_axis_point[k]: the (x, y, z) point on the AABB midline
    //     orthogonal to axis k — i.e., the cylinder's axis runs
    //     parallel to axis k and passes through this point.
    //   - cyl_radius[k]: max distance from the axis line to any vertex.
    //   - cyl_height[k]: mirrors the AABB extent on axis k.
    //   - cyl_volume[k]: π · cyl_radius² · cyl_height.
    // The axis is anchored on the AABB MIDLINE (not the part's
    // centroid) so the {radius, height, axis-point} triplet fully
    // describes the cylinder in world coordinates.
    std::array<double, 3> cyl_radius{ 0, 0, 0 };   // [x_axis, y_axis, z_axis]
    std::array<double, 3> cyl_height{ 0, 0, 0 };
    std::array<double, 3> cyl_volume{ 0, 0, 0 };
    std::array<std::array<double, 3>, 3> cyl_axis_point{};   // [axis][xyz]
};

BoundingShapes flat_bounds(const FlatMesh& mesh);

// ── Per-element topology breakdown ───────────────────────────────────
//
// One entry per Document Node that contributed at least one triangle
// to `mesh`. Triangles' `triangle_node` are the keys. Every number is in
// the document's units, the fields named `_mm` too.
struct FlatTopology {
    std::uint64_t triangles    = 0;     // whole-mesh aggregates
    std::uint64_t vertices     = 0;
    double        volume_mm3   = 0;
    double        surface_area_mm2 = 0;
    std::array<double, 3> bbox_min{ 0, 0, 0 };
    std::array<double, 3> bbox_max{ 0, 0, 0 };

    struct Element {
        std::uint32_t node_id       = 0;
        std::string   tag;            // "extrude", "circle", ...
        std::string   name;           // <... name="X"> when set
        std::uint64_t triangles     = 0;
        // Area of the faces this element left on the part. (There is
        // no volume here: the faces of one element are not a closed
        // surface, so they enclose none.)
        double        surface_area_mm2 = 0;
        std::array<double, 3> bbox_min{ 0, 0, 0 };
        std::array<double, 3> bbox_max{ 0, 0, 0 };
    };
    std::vector<Element> elements;
};

FlatTopology flat_topology(const FlatMesh& mesh, const Document& doc);

// ── Topology adjacency / manifold check ──────────────────────────────
//
// Vertices at the same position count as one, so a mesh that repeats a
// vertex along a sharp edge is still closed.
//
// Watertight ⇔ along every edge as many triangles run one way as the
// other. Manifold ⇔ no edge is shared by three or more.
struct TopologyAdjacency {
    bool          watertight       = false;
    bool          manifold         = false;
    std::uint32_t shell_count      = 0;   // connected surfaces
    // Separate pieces of material: the closed shells that enclose volume.
    // A cavity is a shell too, but its volume is negative. Pieces that meet
    // only along an edge are separate. Zero unless watertight.
    std::uint32_t body_count       = 0;
    // A place on the first sheet of no thickness, which a union leaves
    // where two solids meet face to face and rounding keeps them apart.
    std::optional<std::array<double, 3>> sheet_at;
    double        volume           = 0;   // signed; negative = inside out
    double        area             = 0;
    std::uint64_t boundary_edges   = 0;   // edges that leave it open
    std::uint64_t non_manifold_edges = 0;
    double        min_edge_len_mm  = 0;
    double        max_edge_len_mm  = 0;
    int           genus_estimate   = 0;   // -1 when not computable
};

TopologyAdjacency flat_topology_adjacency(const FlatMesh& mesh);


// ── File-to-file diff ────────────────────────────────────────────────
struct DiffEntry {
    std::string part;
    bool   in_a = false;
    bool   in_b = false;
    double volume_a   = 0;
    double volume_b   = 0;
    // The volume that is in one of the two and not in the other: zero
    // only for the same solid in the same place. Measured when the part
    // is in both and `comparable`: both are closed solids.
    double differing_volume = 0;
    bool   comparable = false;
};

struct DiffReport {
    std::vector<DiffEntry> entries;          // alphabetical by part name
    double total_volume_a = 0;
    double total_volume_b = 0;
};

DiffReport flat_diff(const FlatEvalResult& a, const FlatEvalResult& b);

// ── Surface distance ─────────────────────────────────────────────────
//
// The shortest distance between the surfaces of two meshes and the two
// points it joins: zero where they touch or cross. Nothing when either
// mesh is empty or they are further apart than `limit`.
struct SurfaceDistance {
    double distance = 0;
    Vec3   a;
    Vec3   b;
};

std::optional<SurfaceDistance> flat_min_distance(
    const FlatMesh& a, const FlatMesh& b,
    double limit = std::numeric_limits<double>::infinity());

// ── Measurement probes (bbox + element-pair distances) ───────────────
//
// Element-keyed probes against a FlatMesh. An element is the set of
// triangles that one source node produced (`FlatMesh::triangle_node`);
// cadmltopo lists the ids. To measure between elements of different
// parts, pass `merged_mesh` of those parts.
enum class MeasureKind {
    Bbox,            // axis-aligned bbox of one element's triangles
    DistanceMin,     // shortest distance between the two surfaces
    DistanceMean,    // arithmetic mean of all pairwise vertex distances
    DistanceMax,     // max vertex-to-vertex distance (diameter of pair)
};

struct MeasureProbe {
    MeasureKind kind;
    std::uint32_t element_a = 0;
    std::uint32_t element_b = 0;        // ignored for Bbox
};

struct MeasureItem {
    std::string kind;
    std::uint32_t element_a = 0;
    std::uint32_t element_b = 0;
    bool ok = false;
    std::string error;

    // Bbox outputs.
    std::array<double, 3> bbox_min{ 0, 0, 0 };
    std::array<double, 3> bbox_max{ 0, 0, 0 };
    std::array<double, 3> size{ 0, 0, 0 };

    // Distance outputs.
    double distance = 0;            // min/mean/max depending on kind
    // DistanceMin: the two points that are that far apart.
    std::array<double, 3> closest_a{ 0, 0, 0 };
    std::array<double, 3> closest_b{ 0, 0, 0 };
    std::uint64_t pair_count = 0;   // |A| * |B| (DistanceMean / DistanceMax)
};

struct [[nodiscard]] MeasureResult {
    std::vector<MeasureItem> items;
};

MeasureResult flat_measure(const FlatMesh& mesh,
                            const std::vector<MeasureProbe>& probes);

// Every part's triangles in one mesh, attribution kept.
FlatMesh merged_mesh(const std::vector<FlatEvalResult::Part>& parts);

// ── Hole inventory ───────────────────────────────────────────────────
//
// The round holes found in the finished parts: every cylindrical wall
// that an extruded `<circle>` cut, wherever the cutter was written (in
// the part, in a def, in a pattern), once per wall it left. A cutter that
// crosses a cavity leaves two. Measured on the mesh along the axis, so
// the depth is the material the hole goes through, not the length of the
// cutter.
//
// Not found: holes drawn into a 2D profile, revolved bores, holes under a
// non-uniform scale, and notches: walls that go less than half way round
// the axis.
struct HoleEntry {
    std::uint32_t node_id = 0;        // the cutting <extrude>
    std::string   part_name;
    double        diameter = 0;
    double        depth    = 0;
    // No floor: open at both ends. A blind hole has one floor.
    bool          through  = false;
    bool          closed   = false;   // a cavity: a floor at both ends
    std::string   axis;               // "x" / "y" / "z", or a vector
    // Where the axis meets the mouth; the upper floor if there is none.
    std::array<double, 3> at{ 0, 0, 0 };
};

struct HoleReport {
    std::vector<HoleEntry> entries;   // by part, then by position
    // Extruded `<circle>`s that cut something a cylinder does not fit, which
    // is not listed.
    std::size_t            unread = 0;
};

HoleReport flat_holes(const Document& doc, const FlatEvalResult& result);

// ── Cross-section ────────────────────────────────────────────────────
//
// The outlines of a part where a plane cuts it. `plane` names the two
// axes drawn, in order: "xy" cuts at z = `at`, "xz" at y, "yz" at x.
// Outer outlines run anticlockwise and have a positive area; the outline
// of a hole runs clockwise and has a negative one.
struct SectionOutline {
    std::vector<std::array<double, 2>> points;
    double area = 0;
    std::array<double, 2> min{ 0, 0 };
    std::array<double, 2> max{ 0, 0 };
};

struct [[nodiscard]] SectionResult {
    std::vector<SectionOutline> outlines;
    std::string error;                // the part is not a closed solid
    [[nodiscard]] bool ok() const { return error.empty(); }
};

SectionResult flat_section(const FlatMesh& mesh, std::string_view plane,
                           double at);

// ── Wall-thickness analysis ──────────────────────────────────────────
//
// How far it is through the material, measured square to the surface:
// from the middle of every triangle and from just inside each of its
// corners a ray runs into the solid until it comes out again. The
// smallest of those lengths is the thinnest wall that was sampled.
//
// A wall is missed when no ray starts on the part of it that is thin: two
// large flat faces that pass close to each other only over a small patch
// away from their corners and middles. Where two faces meet at a sharp
// angle the thickness goes to zero at the edge, and the samples nearest
// the edge report small values that are true and of no interest.
//
// Every ray is tested against every triangle.
struct WallThicknessOptions {
    // Hits nearer than this are faces that touch the one the ray starts
    // on, not a wall. In the units of the mesh.
    double min_thickness_mm = 1e-4;

    // At most this many rays, spread evenly over the triangles. 0: all
    // four of every triangle.
    std::uint32_t max_samples = 0;

    // Fill WallThicknessReport::hotspots with this many of the thinnest
    // samples.
    std::uint32_t hotspot_count = 0;
};

struct WallThicknessSample {
    std::array<double, 3> xyz{0,0,0};       // where the ray starts
    double                thickness_mm = 0;
    std::uint32_t         node_id      = 0;   // owning element (NO_NODE if unknown)
};

struct WallThicknessReport {
    std::uint64_t samples            = 0;   // rays cast
    std::uint64_t samples_with_hit   = 0;
    std::uint64_t samples_with_no_hit = 0;  // open, or next to a sharp edge
    double min_mm   = 0;
    double p1_mm    = 0;     // 1st percentile (thinnest 1 % of samples)
    double p10_mm   = 0;
    double median_mm = 0;
    double mean_mm  = 0;
    double max_mm   = 0;

    // The thinnest samples, thinnest first.
    std::vector<WallThicknessSample> hotspots;
};

WallThicknessReport flat_wall_thickness(const FlatMesh& mesh,
                                         const WallThicknessOptions& opts = {});

}  // namespace cadml::engine
