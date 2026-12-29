// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/engine/flat_analysis.hpp>
#include <cadml/engine/flat_evaluator.hpp>

#include <cadml/compile/bundler.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using cadml::compile::compile_string;
using cadml::engine::evaluate_flat;
using cadml::engine::flat_bounds;
using cadml::engine::flat_diff;
using cadml::engine::flat_mass_properties;
using cadml::engine::flat_measure;
using cadml::engine::flat_topology;
using cadml::engine::FlatEvalResult;
using cadml::engine::MeasureKind;
using cadml::engine::MeasureProbe;

namespace {

FlatEvalResult eval(std::string_view src) {
    auto cr = compile_string(src);
    if (!cr.ok()) {
        FlatEvalResult er;
        for (const auto& e : cr.errors)
            er.errors.push_back({ e.message, cadml::SourceRange{} });
        return er;
    }
    return evaluate_flat(cr.document);
}

constexpr double kPi = 3.14159265358979323846;

}  // namespace

// ── Mass properties ──────────────────────────────────────────────────

TEST(FlatMass, CubeVolumeMatchesAnalytic) {
    // 10 mm cube centred at the origin, extruded in +Z.
    auto er = eval(
        "version 0.1\n<part name=\"cube\">"
        "<extrude height=\"10\"><rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/></extrude>"
        "</part>");
    ASSERT_TRUE(er.ok()) << (er.errors.empty() ? "" : er.errors[0].message);
    ASSERT_EQ(er.parts.size(), 1u);

    auto mp = flat_mass_properties(er.parts[0].mesh);
    EXPECT_NEAR(mp.volume_mm3, 1000.0, 1e-6);
    EXPECT_NEAR(mp.surface_area_mm2, 600.0, 1e-6);
    // Centre of mass at (5, 5, 5).
    EXPECT_NEAR(mp.center_of_mass[0], 5.0, 1e-6);
    EXPECT_NEAR(mp.center_of_mass[1], 5.0, 1e-6);
    EXPECT_NEAR(mp.center_of_mass[2], 5.0, 1e-6);
    EXPECT_TRUE(mp.is_watertight);
}

TEST(FlatMass, CubeInertiaMatchesAnalytic) {
    // 10 mm cube at origin (corner at 0,0,0). Inertia tensor about the
    // origin (NOT the centre) for a uniform-density cube of side a is:
    //   Ixx = (2/3)*M*a^2 - M*a*(yc + zc)
    // Easier: derive each diagonal directly from the volume integrals.
    //   integral (y^2+z^2) dV over [0,a]^3 = a^3 * (a^2/3 + a^2/3) = (2/3)a^5
    // For a=10, density=1: I = (2/3) * 100000 = 66666.667.
    auto er = eval(
        "version 0.1\n<part name=\"cube\">"
        "<extrude height=\"10\"><rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/></extrude>"
        "</part>");
    ASSERT_TRUE(er.ok());
    auto mp = flat_mass_properties(er.parts[0].mesh);
    EXPECT_NEAR(mp.inertia_origin[0], 66666.6667, 1e-2);  // Ixx
    EXPECT_NEAR(mp.inertia_origin[4], 66666.6667, 1e-2);  // Iyy
    EXPECT_NEAR(mp.inertia_origin[8], 66666.6667, 1e-2);  // Izz
    // Off-diagonals: Ixy = -integral(xy dV) = -(a^2/2)*(a^2/2)*a = -25000.
    EXPECT_NEAR(mp.inertia_origin[1], -25000.0, 1e-2);
    EXPECT_NEAR(mp.inertia_origin[2], -25000.0, 1e-2);
    EXPECT_NEAR(mp.inertia_origin[5], -25000.0, 1e-2);
}

TEST(FlatMass, DensityYieldsMass) {
    // 10x10x10 cube, density 1000 kg/m^3 (water): mass = 0.001 kg = 1 g.
    auto er = eval(
        "version 0.1\n<part>"
        "<extrude height=\"10\"><rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/></extrude>"
        "</part>");
    auto mp = flat_mass_properties(er.parts[0].mesh, 1000.0);
    EXPECT_NEAR(mp.mass_kg, 0.001, 1e-9);
}

TEST(FlatMass, InertiaComMatchesParallelAxisShift) {
    // Same 10 mm cube at the origin (corner at 0,0,0). With density
    // 1000 kg/m^3 the mass is 0.001 kg and the centre of mass is at
    // (5, 5, 5) mm. For a uniform-density cube of side a the COM
    // inertia diagonal is M·(a² + a²)/12:
    //     Ixx_com = 0.001 · (100 + 100) / 12 ≈ 1.667e-5 kg·mm².
    // The parallel-axis shift between the two tensors is M·(cy² + cz²)
    // along each diagonal — verify the relationship explicitly so a
    // regression in either branch shows up.
    auto er = eval(
        "version 0.1\n<part>"
        "<extrude height=\"10\"><rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/></extrude>"
        "</part>");
    auto mp = flat_mass_properties(er.parts[0].mesh, 1000.0);
    ASSERT_NEAR(mp.mass_kg, 0.001, 1e-9);

    const double Ixx_com_expected = mp.mass_kg * (10.0 * 10.0 + 10.0 * 10.0) / 12.0;
    EXPECT_NEAR(mp.inertia_com[0], Ixx_com_expected, 1e-6);
    EXPECT_NEAR(mp.inertia_com[4], Ixx_com_expected, 1e-6);
    EXPECT_NEAR(mp.inertia_com[8], Ixx_com_expected, 1e-6);
    // Off-diagonals at the COM should be zero (cube is symmetric).
    EXPECT_NEAR(mp.inertia_com[1], 0.0, 1e-6);
    EXPECT_NEAR(mp.inertia_com[2], 0.0, 1e-6);
    EXPECT_NEAR(mp.inertia_com[5], 0.0, 1e-6);

    // Parallel-axis identity: I_origin[xx] - I_com[xx] == M * (cy² + cz²).
    const double cy = mp.center_of_mass[1];
    const double cz = mp.center_of_mass[2];
    EXPECT_NEAR(mp.inertia_origin[0] - mp.inertia_com[0],
                mp.mass_kg * (cy * cy + cz * cz), 1e-6);
}

TEST(FlatMass, InertiaWithoutDensityIsGeometricMm5) {
    // Same 10 mm cube, no density. The inertia integral is then a pure
    // mm⁵ geometric moment, not kg·mm². Verify by checking it matches
    // the analytic ∫(y² + z²) dV = (2/3)·a⁵ = 66666.67 mm⁵.
    auto er = eval(
        "version 0.1\n<part>"
        "<extrude height=\"10\"><rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/></extrude>"
        "</part>");
    auto mp = flat_mass_properties(er.parts[0].mesh);
    EXPECT_NEAR(mp.inertia_origin[0], 66666.6667, 1e-2);
    EXPECT_DOUBLE_EQ(mp.mass_kg, 0.0);
    // COM inertia diagonal for a unit-density 10-cube about its centre:
    //   ∫(y² + z²) dV over centred [-5,5]³ = 2 * a · (a³/12) · a = (a⁵)/6
    //                                      = 100000/6 ≈ 16666.67 mm⁵.
    EXPECT_NEAR(mp.inertia_com[0], 16666.6667, 1e-2);
}

// ── Bounding shapes ──────────────────────────────────────────────────

TEST(FlatBounds, CubeAabbAndObbAgree) {
    // Cube → AABB and OBB extents should match (axes are X/Y/Z up to
    // permutation/sign).
    auto er = eval(
        "version 0.1\n<part>"
        "<extrude height=\"10\"><rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/></extrude>"
        "</part>");
    auto b = flat_bounds(er.parts[0].mesh);
    EXPECT_NEAR(b.aabb_min[0],  0.0, 1e-6);
    EXPECT_NEAR(b.aabb_max[0], 10.0, 1e-6);
    EXPECT_NEAR(b.aabb_max[1] - b.aabb_min[1], 10.0, 1e-6);
    EXPECT_NEAR(b.aabb_max[2] - b.aabb_min[2], 10.0, 1e-6);
    // Each OBB extent is 5 (half-width) for a 10-cube.
    for (int k = 0; k < 3; ++k) EXPECT_NEAR(b.principal_box_extents[k], 5.0, 1e-3);
    // Sphere radius >= half body diagonal = 5*sqrt(3) ≈ 8.66.
    EXPECT_GT(b.sphere_radius, 8.5);
    EXPECT_LT(b.sphere_radius, 10.0);   // Ritter loose by <15%
}

TEST(FlatBounds, SmallScaleLongBoxOBBLongestAxisAlignsWithLongDimension) {
    // The old jacobi_3x3 used absolute 1e-12 / 1e-15 thresholds.
    // For a part whose extents are well below 1 mm the covariance
    // entries are O(extents²) — too small to clear the absolute
    // threshold, so the sweep quit immediately with near-identity
    // eigenvectors and the OBB axes were nonsense.
    //
    // Scale-relative thresholds (Frobenius-norm fraction) keep the
    // decomposition correct at any scale. Verify by extruding a
    // long, thin block at sub-millimetre scale and checking that
    // the OBB's largest extent does indeed match the long axis.
    auto er = eval(
        "version 0.1\n<part>"
        "<extrude height=\"0.1\">"
        "<rect x=\"0\" y=\"0\" width=\"1\" height=\"0.1\"/>"
        "</extrude></part>");
    ASSERT_TRUE(er.ok());
    auto b = flat_bounds(er.parts[0].mesh);
    // OBB extents should be sorted longest-first by the new jacobi.
    EXPECT_GE(b.principal_box_extents[0], b.principal_box_extents[1]);
    EXPECT_GE(b.principal_box_extents[1], b.principal_box_extents[2]);
    // The long extent (half-width) must be ~0.5 mm to within
    // tessellation tolerance.
    EXPECT_NEAR(b.principal_box_extents[0], 0.5, 5e-3);
}

TEST(FlatBounds, CylinderHasMinimalRadiusAlongOwnAxis) {
    // Cylinder extruded along +Z, radius 5, height 20. The Z-axis
    // bounding cylinder should have radius 5 and height 20; X and Y
    // axis cylinders should be much larger.
    auto er = eval(
        "version 0.1\n<part>"
        "<extrude height=\"20\"><circle r=\"5\"/></extrude>"
        "</part>");
    auto b = flat_bounds(er.parts[0].mesh);
    EXPECT_NEAR(b.cyl_radius[2], 5.0, 0.05);   // tessellation tolerance
    EXPECT_NEAR(b.cyl_height[2], 20.0, 1e-6);
    EXPECT_GT(b.cyl_radius[0], b.cyl_radius[2]);
    EXPECT_GT(b.cyl_radius[1], b.cyl_radius[2]);
}

// ── Topology ─────────────────────────────────────────────────────────

TEST(FlatTopology, CubeAggregatesMatchAnalytic) {
    auto er = eval(
        "version 0.1\n<part>"
        "<extrude height=\"10\"><rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/></extrude>"
        "</part>");
    auto cr = compile_string(
        "version 0.1\n<part>"
        "<extrude height=\"10\"><rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/></extrude>"
        "</part>");
    ASSERT_TRUE(cr.ok());
    auto t = flat_topology(er.parts[0].mesh, cr.document);
    EXPECT_GT(t.triangles, 0u);
    EXPECT_NEAR(t.volume_mm3, 1000.0, 1e-6);
    EXPECT_NEAR(t.surface_area_mm2, 600.0, 1e-6);
    EXPECT_FALSE(t.elements.empty());
    // The single extrude is the only contributor.
    bool saw_extrude = false;
    for (const auto& e : t.elements) {
        if (e.tag == "extrude") {
            saw_extrude = true;
            EXPECT_NEAR(e.surface_area_mm2, 600.0, 1e-6);
        }
    }
    EXPECT_TRUE(saw_extrude);
}

// ── Diff ─────────────────────────────────────────────────────────────

TEST(FlatDiff, IdenticalDocumentsAreAllEqual) {
    constexpr const char* src =
        "version 0.1\n<part name=\"a\">"
        "<extrude height=\"10\"><rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/></extrude>"
        "</part>";
    auto a = eval(src);
    auto b = eval(src);
    auto d = flat_diff(a, b);
    ASSERT_EQ(d.entries.size(), 1u);
    EXPECT_TRUE(d.entries[0].in_a);
    EXPECT_TRUE(d.entries[0].in_b);
    EXPECT_NEAR(d.entries[0].volume_a, d.entries[0].volume_b, 1e-9);
}

TEST(FlatDiff, TheSameVolumeInAnotherPlaceDiffers) {
    auto block = [](const char* w, const char* h) {
        return eval(std::string("version 0.4\n<part name=\"p\"><extrude height=\"10\">"
                    "<rect x=\"0\" y=\"0\" width=\"") + w + "\" height=\"" + h +
                    "\"/></extrude></part>");
    };
    const auto a = block("40", "30");
    const auto same = flat_diff(a, a);
    EXPECT_TRUE(same.entries[0].comparable);
    EXPECT_EQ(same.entries[0].differing_volume, 0.0);

    // 40 x 30 against 30 x 40: they share 30 x 30.
    const auto turned = flat_diff(a, block("30", "40"));
    EXPECT_NEAR(turned.entries[0].volume_a, turned.entries[0].volume_b, 1e-9);
    EXPECT_TRUE(turned.entries[0].comparable);
    EXPECT_NEAR(turned.entries[0].differing_volume, 6000.0, 1e-6);

    auto open = block("30", "40");
    open.parts[0].mesh.indices.resize(open.parts[0].mesh.indices.size() - 3);
    EXPECT_FALSE(flat_diff(a, open).entries[0].comparable);
}

TEST(FlatDiff, AddedAndRemovedPartsTracked) {
    auto a = eval(
        "version 0.1\n"
        "<part name=\"only-in-a\"><extrude height=\"5\"><rect x=\"0\" y=\"0\" width=\"5\" height=\"5\"/></extrude></part>"
        "<part name=\"shared\"><extrude height=\"3\"><rect x=\"0\" y=\"0\" width=\"3\" height=\"3\"/></extrude></part>");
    auto b = eval(
        "version 0.1\n"
        "<part name=\"only-in-b\"><extrude height=\"7\"><rect x=\"0\" y=\"0\" width=\"7\" height=\"7\"/></extrude></part>"
        "<part name=\"shared\"><extrude height=\"3\"><rect x=\"0\" y=\"0\" width=\"3\" height=\"3\"/></extrude></part>");
    auto d = flat_diff(a, b);
    int added = 0, removed = 0, both = 0;
    for (const auto& e : d.entries) {
        if (e.in_a && !e.in_b)      ++removed;
        else if (!e.in_a && e.in_b) ++added;
        else                        ++both;
    }
    EXPECT_EQ(added,   1);
    EXPECT_EQ(removed, 1);
    EXPECT_EQ(both,    1);
}

TEST(FlatDiff, ResizeShowsVolumeDelta) {
    auto a = eval(
        "version 0.1\n<part name=\"box\">"
        "<extrude height=\"10\"><rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/></extrude>"
        "</part>");
    auto b = eval(
        "version 0.1\n<part name=\"box\">"
        "<extrude height=\"20\"><rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/></extrude>"
        "</part>");
    auto d = flat_diff(a, b);
    ASSERT_EQ(d.entries.size(), 1u);
    EXPECT_NEAR(d.entries[0].volume_a, 1000.0, 1e-6);
    EXPECT_NEAR(d.entries[0].volume_b, 2000.0, 1e-6);
}

// ── Hole inventory ───────────────────────────────────────────────────

namespace {

cadml::engine::HoleReport holes(std::string_view src) {
    auto cr = compile_string(src);
    EXPECT_TRUE(cr.ok()) << (cr.errors.empty() ? "" : cr.errors[0].message);
    auto er = evaluate_flat(cr.document);
    EXPECT_TRUE(er.ok()) << (er.errors.empty() ? "" : er.errors[0].message);
    return cadml::engine::flat_holes(cr.document, er);
}

}  // namespace

TEST(FlatHoles, DepthIsTheMaterialNotTheCutter) {
    // A 7 long cutter through a 5 thick plate.
    auto rep = holes(
        "version 0.1\n"
        "<part name=\"box\"><difference>"
        "  <extrude height=\"5\"><rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/></extrude>"
        "  <group transform=\"translate(5, 5, -1)\">"
        "    <extrude height=\"7\"><circle r=\"1\"/></extrude>"
        "  </group>"
        "</difference></part>");
    ASSERT_EQ(rep.entries.size(), 1u);
    const auto& h = rep.entries[0];
    EXPECT_EQ(h.part_name, "box");
    EXPECT_NEAR(h.diameter, 2.0, 1e-6);
    EXPECT_NEAR(h.depth, 5.0, 1e-6);
    EXPECT_TRUE(h.through);
    EXPECT_EQ(h.axis, "z");
    EXPECT_NEAR(h.at[0], 5.0, 1e-6);
    EXPECT_NEAR(h.at[1], 5.0, 1e-6);
    EXPECT_NEAR(h.at[2], 5.0, 1e-6);
}

TEST(FlatHoles, BlindHoleHasAFloorAndItsMouthIsTheOpenEnd) {
    // The cutter starts 2 above the bottom of a 5 thick plate.
    auto rep = holes(
        "version 0.1\n"
        "<part><difference>"
        "  <extrude height=\"5\"><rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/></extrude>"
        "  <group transform=\"translate(5, 5, 2)\">"
        "    <extrude height=\"5\"><circle r=\"1.5\"/></extrude>"
        "  </group>"
        "</difference></part>");
    ASSERT_EQ(rep.entries.size(), 1u);
    EXPECT_NEAR(rep.entries[0].diameter, 3.0, 1e-6);
    EXPECT_NEAR(rep.entries[0].depth, 3.0, 1e-6);
    EXPECT_FALSE(rep.entries[0].through);
    EXPECT_NEAR(rep.entries[0].at[2], 5.0, 1e-6);
}

TEST(FlatHoles, HolesCutByDefInstancesAreEachCounted) {
    // One def used twice, once with its radius overridden.
    auto rep = holes(
        "version 0.3\n"
        "<def name=\"hole\">"
        "  <param name=\"r\" value=\"1\"/>"
        "  <group transform=\"translate(0,0,-1)\">"
        "    <extrude height=\"7\"><circle r=\"{r}\"/></extrude></group>"
        "</def>"
        "<part name=\"plate\"><difference>"
        "  <extrude height=\"5\"><rect x=\"0\" y=\"0\" width=\"30\" height=\"10\"/></extrude>"
        "  <group transform=\"translate(5,5,0)\"><hole/></group>"
        "  <group transform=\"translate(20,5,0)\"><hole r=\"3\"/></group>"
        "</difference></part>");
    ASSERT_EQ(rep.entries.size(), 2u);
    EXPECT_NEAR(rep.entries[0].diameter, 2.0, 1e-6);
    EXPECT_NEAR(rep.entries[0].at[0], 5.0, 1e-6);
    EXPECT_NEAR(rep.entries[1].diameter, 6.0, 1e-6);
    EXPECT_NEAR(rep.entries[1].at[0], 20.0, 1e-6);
    for (const auto& h : rep.entries) {
        EXPECT_NEAR(h.depth, 5.0, 1e-6);
        EXPECT_TRUE(h.through);
    }
}

TEST(FlatHoles, HoleAcrossACavityIsOneHoleForEachWall) {
    // A cross hole through both 2 thick walls of a hollow box.
    auto rep = holes(
        "version 0.1\n"
        "<part><difference>"
        "  <extrude height=\"10\"><rect x=\"0\" y=\"0\" width=\"20\" height=\"10\"/></extrude>"
        "  <group transform=\"translate(2, 2, 2)\">"
        "    <extrude height=\"10\"><rect x=\"0\" y=\"0\" width=\"16\" height=\"6\"/></extrude></group>"
        "  <group transform=\"translate(-5, 5, 5) rotate(90, 0, 1, 0)\">"
        "    <extrude height=\"30\"><circle r=\"1\"/></extrude></group>"
        "</difference></part>");
    ASSERT_EQ(rep.entries.size(), 2u);
    for (const auto& h : rep.entries) {
        EXPECT_EQ(h.axis, "x");
        EXPECT_NEAR(h.depth, 2.0, 1e-6);
        EXPECT_TRUE(h.through);
    }
    EXPECT_NEAR(rep.entries[0].at[0], 2.0, 1e-6);
    EXPECT_NEAR(rep.entries[1].at[0], 20.0, 1e-6);
}

TEST(FlatHoles, ANotchInAnEdgeIsNotAHole) {
    // The cutter stands on the edge of the plate: half of it cuts.
    auto rep = holes(
        "version 0.4\n<part name=\"p\"><difference>"
        "<extrude height=\"10\"><rect width=\"40\" height=\"30\"/></extrude>"
        "<group transform=\"translate(0, 10, -1)\">"
        "<extrude height=\"12\"><circle r=\"2\"/></extrude></group>"
        "<group transform=\"translate(1.5, 20, -1)\">"
        "<extrude height=\"12\"><circle r=\"2\"/></extrude></group>"
        "</difference></part>");
    // The second one is three quarters inside the plate and still a hole.
    ASSERT_EQ(rep.entries.size(), 1u);
    EXPECT_NEAR(rep.entries[0].at[1], 20.0, 1e-6);
}

TEST(FlatHoles, ASlantedHoleIsMeasuredAlongItsAxis) {
    // 30 degrees from upright through a 10 thick plate: 10 / cos 30.
    auto rep = holes(
        "version 0.4\n<part name=\"p\"><difference>"
        "<extrude height=\"10\"><rect width=\"40\" height=\"30\"/></extrude>"
        "<group transform=\"translate(20, 15, 5) rotate(30, 0, 1, 0) translate(0, 0, -20)\">"
        "<extrude height=\"40\"><circle r=\"2\"/></extrude></group>"
        "</difference></part>");
    ASSERT_EQ(rep.entries.size(), 1u);
    const auto& h = rep.entries[0];
    EXPECT_NEAR(h.depth, 10 / std::cos(std::acos(-1.0) / 6), 1e-6);
    EXPECT_TRUE(h.through);
    // The mouth is where the axis leaves the top face.
    EXPECT_NEAR(h.at[2], 10.0, 1e-6);
    EXPECT_NEAR(h.at[0], 20 + 5 * std::tan(std::acos(-1.0) / 6), 1e-6);
    EXPECT_NEAR(h.at[1], 15.0, 1e-6);
}

TEST(FlatHoles, PatternedHolesKeepTheirAxis) {
    auto rep = holes(
        "version 0.1\n<part>"
        "<difference>"
        "  <group transform=\"translate(0, 0, -5)\">"
        "  <extrude height=\"10\"><rect x=\"-20\" y=\"0\" width=\"40\" height=\"10\"/></extrude>"
        "  </group>"
        "  <pattern type=\"circular\" count=\"4\" axis=\"y\">"
        "    <group transform=\"translate(15, -1, 0) rotate(-90, 1, 0, 0)\">"
        "      <extrude height=\"12\"><circle r=\"1\"/></extrude>"
        "    </group>"
        "  </pattern>"
        "</difference>"
        "</part>");
    // Of the four places the pattern puts the cutter, two are inside the
    // plate.
    ASSERT_EQ(rep.entries.size(), 2u);
    for (const auto& e : rep.entries) {
        EXPECT_EQ(e.axis, "y");
        EXPECT_NEAR(e.depth, 10.0, 1e-6);
    }
}

TEST(FlatHoles, PinsAndBodiesAreNotHoles) {
    // The cylinder the hole is drilled into, and a pin added to it.
    auto rep = holes(
        "version 0.1\n<part>"
        "<difference>"
        "  <union>"
        "    <extrude height=\"10\"><circle r=\"5\"/></extrude>"
        "    <group transform=\"translate(3,0,0)\">"
        "      <extrude height=\"15\"><circle r=\"0.5\"/></extrude></group>"
        "  </union>"
        "  <extrude height=\"10\"><circle r=\"1\"/></extrude>"
        "</difference>"
        "</part>");
    ASSERT_EQ(rep.entries.size(), 1u);
    EXPECT_NEAR(rep.entries[0].diameter, 2.0, 1e-6);
}

// A 10 thick plate with `cutters` taken out.
cadml::engine::HoleReport holes_of(const std::string& cutters,
                                   const std::string& defs = "") {
    return holes("version 0.4\n" + defs + "<part name=\"p\"><difference>"
        "<extrude height=\"10\"><rect x=\"-20\" y=\"-20\" width=\"40\""
        " height=\"40\"/></extrude>" + cutters + "</difference></part>");
}

TEST(FlatHoles, ACountersunkHoleIsListed) {
    const auto rep = holes_of(
        "<group transform=\"translate(0, 0, -1)\"><extrude height=\"12\">"
        "<circle r=\"2.25\"/></extrude></group>"
        "<group transform=\"translate(0, 0, 7.75)\"><revolve axis=\"z\">"
        "<path d=\"M 0,0 L 2.25,0 5.5,3.25 0,3.25 Z\"/></revolve></group>");
    ASSERT_EQ(rep.entries.size(), 1u);
    EXPECT_EQ(rep.unread, 0u);
    EXPECT_TRUE(rep.entries[0].through);
    EXPECT_NEAR(rep.entries[0].diameter, 4.5, 1e-9);
    EXPECT_NEAR(rep.entries[0].depth, 7.75, 0.005);
}

const char* const kDrill =
    "<def name=\"drill\"><param name=\"r\" value=\"1\"/>"
    "<param name=\"len\" value=\"1\"/>"
    "<extrude height=\"{len}\"><circle r=\"{r}\"/></extrude></def>";

TEST(FlatHoles, OneDefForABoreAndItsCounterbore) {
    const auto rep = holes_of(
        "<group transform=\"translate(0, 0, -1)\"><drill r=\"1.5\" len=\"12\"/>"
        "</group><group transform=\"translate(0, 0, 8)\"><drill r=\"3\""
        " len=\"3\"/></group>", kDrill);
    ASSERT_EQ(rep.entries.size(), 2u);
    EXPECT_NEAR(rep.entries[0].diameter, 3, 1e-9);
    EXPECT_NEAR(rep.entries[0].depth, 8, 1e-9);
    EXPECT_TRUE(rep.entries[0].through);
    EXPECT_NEAR(rep.entries[1].diameter, 6, 1e-9);
    EXPECT_NEAR(rep.entries[1].depth, 2, 1e-9);
    EXPECT_FALSE(rep.entries[1].through);
}

TEST(FlatHoles, OneDefForABossAndTheHoleThroughIt) {
    const auto rep = holes(
        std::string("version 0.4\n") + kDrill +
        "<part name=\"p\"><difference><drill r=\"4\" len=\"10\"/>"
        "<group transform=\"translate(0, 0, -1)\"><drill r=\"2\" len=\"12\"/>"
        "</group></difference></part>");
    ASSERT_EQ(rep.entries.size(), 1u);
    EXPECT_NEAR(rep.entries[0].diameter, 4, 1e-9);
    EXPECT_TRUE(rep.entries[0].through);
    EXPECT_EQ(rep.unread, 0u);
}

TEST(FlatHoles, HolesOfOneDefThatCrossAreNotOneWall) {
    const auto rep = holes_of(
        "<group transform=\"translate(0, 0, -1)\"><drill r=\"3\" len=\"12\"/>"
        "</group><group transform=\"translate(-21, 0, 5) rotate(90, 0, 1, 0)\">"
        "<drill r=\"2\" len=\"42\"/></group>", kDrill);
    ASSERT_EQ(rep.entries.size(), 3u);
    EXPECT_EQ(rep.entries[0].axis, "x");
    EXPECT_EQ(rep.entries[1].axis, "z");
    EXPECT_EQ(rep.entries[2].axis, "x");
    EXPECT_NEAR(rep.entries[1].depth, 10, 1e-9);
}

TEST(FlatHoles, AHoleCrossedByAnotherCutIsListed) {
    const std::string down =
        "<group transform=\"translate(0, 0, -1)\"><extrude height=\"12\">"
        "<circle r=\"2\"/></extrude></group>";
    const std::string drill_across =
        "<group transform=\"translate(-40, 0, 5) rotate(90, 0, 1, 0)\">"
        "<extrude height=\"80\"><circle r=\"1\"/></extrude></group>";
    const std::string slot =
        "<group transform=\"translate(-40, -0.5, 4)\"><extrude height=\"2\">"
        "<rect width=\"80\" height=\"1\"/></extrude></group>";
    for (const auto& across : { drill_across, slot }) {
        const auto rep = holes_of(down + across);
        int found = 0;
        for (const auto& h : rep.entries) {
            if (h.axis != "z") continue;
            ++found;
            EXPECT_NEAR(h.diameter, 4, 1e-9);
            EXPECT_NEAR(h.depth, 10, 1e-9);
            EXPECT_TRUE(h.through);
        }
        EXPECT_EQ(found, 1) << across;
        EXPECT_EQ(rep.unread, 0u);
    }
    // A wider one leaves two holes, above and below it.
    const auto wide = holes_of(down +
        "<group transform=\"translate(-40, 0, 5) rotate(90, 0, 1, 0)\">"
        "<extrude height=\"80\"><circle r=\"3\"/></extrude></group>");
    EXPECT_EQ(wide.entries.size(), 3u);
    EXPECT_EQ(wide.unread, 0u);
}

TEST(FlatHoles, WhatIsNotRoundIsCounted) {
    const auto rep = holes_of(
        "<group transform=\"scale(1, 2, 1)\"><group transform=\"translate(0, 0, -1)\">"
        "<extrude height=\"12\"><circle r=\"3\"/></extrude></group></group>");
    EXPECT_TRUE(rep.entries.empty());
    EXPECT_EQ(rep.unread, 1u);
}

TEST(FlatHoles, WhatAnotherSolidClosesIsNotThrough) {
    const auto drilled = [](const std::string& added) {
        return holes("version 0.4\n<part name=\"p\"><difference>"
            "<extrude height=\"10\"><rect width=\"60\" height=\"40\"/></extrude>"
            "<group transform=\"translate(30, 20, -1)\">"
            "<extrude height=\"12\"><circle r=\"3\"/></extrude></group>"
            "</difference>" + added + "</part>").entries;
    };
    // A plug in the middle, wider than the hole or just as wide.
    for (const std::string plug : {
            "<rect x=\"25\" y=\"15\" width=\"10\" height=\"10\"/>",
            "<circle cx=\"30\" cy=\"20\" r=\"3\"/>" }) {
        const auto two = drilled("<group transform=\"translate(0, 0, 2)\">"
                                 "<extrude height=\"3\">" + plug + "</extrude></group>");
        ASSERT_EQ(two.size(), 2u) << plug;
        EXPECT_NEAR(two[0].depth, 2, 1e-6);
        EXPECT_NEAR(two[0].at[2], 0, 1e-6);
        EXPECT_NEAR(two[1].depth, 5, 1e-6);
        EXPECT_NEAR(two[1].at[2], 10, 1e-6);
        for (const auto& h : two) EXPECT_FALSE(h.through || h.closed);
    }
    // A plate under it closes one end; a rib beside its middle does not.
    const auto plate = drilled("<group transform=\"translate(0, 0, -2)\">"
        "<extrude height=\"2\"><rect width=\"60\" height=\"40\"/></extrude></group>");
    ASSERT_EQ(plate.size(), 1u);
    EXPECT_FALSE(plate[0].through);
    EXPECT_NEAR(plate[0].at[2], 10, 1e-6);
    const auto rib = drilled("<group transform=\"translate(0, 0, 10)\">"
        "<extrude height=\"5\"><rect width=\"60\" height=\"18\"/></extrude></group>");
    ASSERT_EQ(rib.size(), 1u);
    EXPECT_TRUE(rib[0].through);
}

TEST(FlatHoles, APostInAPocketLeavesItOpenAtTheSide) {
    const auto pocket = [](const std::string& post_in_cutter,
                           const std::string& post_added) {
        return holes("version 0.4\n<part name=\"p\"><difference>"
            "<extrude height=\"10\"><rect width=\"40\" height=\"40\"/></extrude>"
            "<group transform=\"translate(20, 20, 2)\"><difference>"
            "<extrude height=\"9\"><circle r=\"5\"/></extrude>" + post_in_cutter +
            "</difference></group></difference>" + post_added + "</part>").entries;
    };
    const auto post = [](double r, double height) {
        return "<group transform=\"translate(20, 20, 1)\"><extrude height=\"" +
               std::to_string(height - 1) + "\"><circle r=\"" +
               std::to_string(r) + "\"/></extrude></group>";
    };
    for (const auto& found : {
            pocket("<extrude height=\"9\"><circle r=\"3\"/></extrude>", ""),
            pocket("<extrude height=\"9\"><circle r=\"4.6\"/></extrude>", ""),
            pocket("<extrude height=\"9\"><circle r=\"4.95\"/></extrude>", ""),
            pocket("", post(1, 10)), pocket("", post(1, 7)), pocket("", post(4, 12)) }) {
        ASSERT_EQ(found.size(), 1u);
        EXPECT_NEAR(found[0].diameter, 10, 1e-6);
        EXPECT_NEAR(found[0].depth, 8, 1e-6);
        EXPECT_FALSE(found[0].through || found[0].closed);
        EXPECT_NEAR(found[0].at[2], 10, 1e-6);
    }
}

TEST(FlatHoles, ADrillPointIsAFloor) {
    const auto drilled = [](double plate, const std::string& tip) {
        return holes("version 0.4\n<part name=\"p\"><difference>"
            "<extrude height=\"" + std::to_string(plate) + "\">"
            "<rect width=\"40\" height=\"40\"/></extrude>"
            "<group transform=\"translate(20, 20, 0)\"><union>"
            "<group transform=\"translate(0, 0, 3)\">"
            "<extrude height=\"20\"><circle r=\"3\"/></extrude></group>"
            "<revolve axis=\"z\"><path d=\"" + tip + "\"/></revolve>"
            "</union></group></difference></part>").entries;
    };
    const auto blind = drilled(10, "M 0,1 L 3,3 0,4 Z");
    ASSERT_EQ(blind.size(), 1u);
    EXPECT_FALSE(blind[0].through || blind[0].closed);
    EXPECT_NEAR(blind[0].at[2], 10, 1e-6);
    // The same cone cut off by the underside, and one down to a pilot hole.
    for (const std::string tip : { "M 0,-1 L 3,3 0,4 Z",
                                   "M 0,-1 L 1,-1 1,1 3,3 0,4 Z" }) {
        const auto open = drilled(10, tip);
        ASSERT_EQ(open.size(), 1u) << tip;
        EXPECT_TRUE(open[0].through) << tip;
    }
}

TEST(FlatHoles, AHoleThatEndsOnAGapIsThrough) {
    const auto rep = holes("version 0.4\n<part name=\"p\"><difference>"
        "<extrude height=\"10\"><rect width=\"40\" height=\"40\"/></extrude>"
        "<group transform=\"translate(10, 10, 4)\">"
        "<extrude height=\"1\"><rect width=\"20\" height=\"20\"/></extrude></group>"
        "<group transform=\"translate(20, 20, 4.5)\">"
        "<extrude height=\"9\"><circle r=\"4\"/></extrude></group>"
        "</difference></part>");
    ASSERT_EQ(rep.entries.size(), 1u);
    EXPECT_TRUE(rep.entries[0].through);
    EXPECT_NEAR(rep.entries[0].depth, 5, 1e-6);
}

TEST(FlatHoles, ACavityHasNoMouth) {
    const auto rep = holes("version 0.4\n<part name=\"p\"><difference>"
        "<extrude height=\"10\"><rect width=\"60\" height=\"40\"/></extrude>"
        "<group transform=\"translate(30, 20, 2)\">"
        "<extrude height=\"6\"><circle r=\"3\"/></extrude></group>"
        "</difference></part>");
    ASSERT_EQ(rep.entries.size(), 1u);
    EXPECT_TRUE(rep.entries[0].closed);
    EXPECT_FALSE(rep.entries[0].through);
    EXPECT_NEAR(rep.entries[0].depth, 6, 1e-6);
}

TEST(FlatHoles, PartWithoutHolesHasNone) {
    auto rep = holes(
        "version 0.1\n<part><extrude height=\"1\">"
        "<rect x=\"0\" y=\"0\" width=\"1\" height=\"1\"/></extrude></part>");
    EXPECT_TRUE(rep.entries.empty());
}

// ── Wall thickness ───────────────────────────────────────────────────

TEST(FlatWalls, HollowBoxThicknessMatchesWall) {
    // 20x20x20 outer box minus a 16x16x16 inner box (centred). Walls
    // are 2 mm on every face. Median thickness should land near 2.
    auto er = eval(
        "version 0.1\n<part>"
        "<difference>"
        "  <extrude height=\"20\"><rect x=\"0\" y=\"0\" width=\"20\" height=\"20\"/></extrude>"
        "  <group transform=\"translate(2, 2, 2)\">"
        "    <extrude height=\"16\"><rect x=\"0\" y=\"0\" width=\"16\" height=\"16\"/></extrude>"
        "  </group>"
        "</difference>"
        "</part>");
    ASSERT_TRUE(er.ok());
    auto r = cadml::engine::flat_wall_thickness(er.parts[0].mesh);
    EXPECT_EQ(r.samples_with_no_hit, 0u);
    EXPECT_NEAR(r.min_mm, 2.0, 1e-9);
    EXPECT_LT(r.max_mm, 30.0);
}

TEST(FlatWallThickness, ARayThroughASeamStillHits) {
    for (const std::string segments : { "16", "40", "64" }) {
        for (const std::string turn : { "0, 0, 0, 1", "30, 1, 2, 0.5" }) {
            const auto er = eval(
                "version 0.4\n<part name=\"p\"><group transform=\"rotate(" +
                turn + ")\"><extrude height=\"10\"><circle r=\"5\" segments=\"" +
                segments + "\"/></extrude></group></part>");
            ASSERT_TRUE(er.ok());
            const auto r = cadml::engine::flat_wall_thickness(er.parts[0].mesh);
            EXPECT_EQ(r.samples_with_no_hit, 0u) << segments << " " << turn;
        }
    }
}

TEST(FlatWallThickness, ACubeIsAsThickAsItsSide) {
    auto er = eval(
        "version 0.4\n<part name=\"p\"><extrude height=\"10\">"
        "<rect width=\"10\" height=\"10\"/></extrude></part>");
    ASSERT_TRUE(er.ok());
    const auto r = cadml::engine::flat_wall_thickness(er.parts[0].mesh);
    EXPECT_EQ(r.samples, 48u);
    EXPECT_EQ(r.samples_with_hit, 48u);
    EXPECT_NEAR(r.min_mm, 10.0, 1e-9);
    EXPECT_NEAR(r.max_mm, 10.0, 1e-9);
}

TEST(FlatWallThickness, FindsAThinWebBetweenTwoFlatFaces) {
    // Two pockets 0.3 apart. The web has vertices only at its corners.
    auto er = eval(
        "version 0.4\n<part name=\"p\"><difference>"
        "<extrude height=\"10\"><rect width=\"40\" height=\"30\"/></extrude>"
        "<group transform=\"translate(5,5,-1)\"><extrude height=\"12\">"
        "<rect width=\"10\" height=\"20\"/></extrude></group>"
        "<group transform=\"translate(15.3,5,-1)\"><extrude height=\"12\">"
        "<rect width=\"10\" height=\"20\"/></extrude></group>"
        "</difference></part>");
    ASSERT_TRUE(er.ok());
    cadml::engine::WallThicknessOptions opts;
    opts.hotspot_count = 1;
    const auto r = cadml::engine::flat_wall_thickness(er.parts[0].mesh, opts);
    EXPECT_NEAR(r.min_mm, 0.3, 1e-9);
    ASSERT_EQ(r.hotspots.size(), 1u);
    EXPECT_GT(r.hotspots[0].xyz[0], 14.99);
    EXPECT_LT(r.hotspots[0].xyz[0], 15.31);

    opts.max_samples = 10;
    EXPECT_LE(cadml::engine::flat_wall_thickness(er.parts[0].mesh, opts).samples,
              10u);
}

TEST(FlatWallThickness, AnOpenMeshHasRaysThatMeetNothing) {
    auto er = eval(
        "version 0.4\n<part name=\"p\"><extrude height=\"10\">"
        "<rect width=\"10\" height=\"10\"/></extrude></part>");
    auto mesh = er.parts[0].mesh;
    mesh.indices.resize(mesh.indices.size() - 3);
    EXPECT_GT(cadml::engine::flat_wall_thickness(mesh).samples_with_no_hit, 0u);
    EXPECT_EQ(cadml::engine::flat_wall_thickness(cadml::engine::FlatMesh{}).samples, 0u);
}

TEST(FlatBounds, ObbDoesNotExceedAabb) {
    // L-bracket profile — the canonical asymmetric distribution where
    // PCA finds 45°-rotated max-variance axes whose projected extents
    // exceed the AABB. The post-fix code clamps OBB to AABB whenever
    // PCA inflates, so this invariant should hold for every input.
    auto er = eval(
        "version 0.1\n<part>"
        "<extrude height=\"6\">"
        "<path d=\"M 0,0 L 40,0 40,8 8,8 8,40 0,40 Z\"/>"
        "</extrude>"
        "</part>");
    ASSERT_TRUE(er.ok());
    auto b = cadml::engine::flat_bounds(er.parts[0].mesh);
    const double aabb_vol =
        (b.aabb_max[0] - b.aabb_min[0]) *
        (b.aabb_max[1] - b.aabb_min[1]) *
        (b.aabb_max[2] - b.aabb_min[2]);
    EXPECT_LE(b.principal_box_volume_mm3, aabb_vol + 1e-6);
}

// ───────── Parity coverage ported from the retired cadml::analysis ──────
//
// The standalone cadml::analysis library (topology + measure) was a 0.1-era
// duplicate of what flat_analysis now provides; it and its tests were
// removed. These cases reproduce what its suite checked, so flat_analysis
// demonstrably encompasses the old coverage:
//   old Topology.EmptyMeshReturnsZeroSummary     -> TopologyEmptyMeshReturnsZero
//   old Topology.ExtrudedCubeAggregatesMatch...  -> (already) FlatTopology.CubeAggregatesMatchAnalytic
//   old Topology.UnionOfTwoBoxesGivesTwoElements -> TopologyUnionGivesTwoElements
//   old Topology.ElementSourceRangeMatchesParser -> TopologyElementMapsToSourceNode
//   old Measure.BboxOfCubeExtrudeMatches         -> MeasureElementBbox
//   old Measure.DistanceBetweenTwoBoxesMatches   -> MeasureElementDistance
//   old Measure.MissingElementReturnsError       -> MeasureMissingElementErrors

TEST(FlatTopology, TopologyEmptyMeshReturnsZero) {
    cadml::engine::FlatMesh empty;
    cadml::Document doc;
    const auto t = flat_topology(empty, doc);
    EXPECT_EQ(t.triangles, 0u);
    EXPECT_EQ(t.vertices, 0u);
    EXPECT_EQ(t.volume_mm3, 0.0);
    EXPECT_TRUE(t.elements.empty());
}

TEST(FlatTopology, TopologyUnionGivesTwoElements) {
    // Two disjoint 5mm boxes (the second translated +10 in x). The per-
    // element breakdown must show both extrudes, each 125 mm^3, summing
    // to the whole-mesh 250 mm^3 — i.e. source attribution survives a
    // boolean union.
    auto cr = compile_string(
        "version 0.1\n<part name=\"pair\"><union>"
        "<extrude height=\"5\"><rect x=\"0\" y=\"0\" width=\"5\" height=\"5\"/></extrude>"
        "<group transform=\"translate(10, 0, 0)\">"
        "<extrude height=\"5\"><rect x=\"0\" y=\"0\" width=\"5\" height=\"5\"/></extrude>"
        "</group></union></part>");
    ASSERT_TRUE(cr.ok()) << (cr.errors.empty() ? "" : cr.errors[0].message);
    auto er = evaluate_flat(cr.document);
    ASSERT_TRUE(er.ok());
    ASSERT_FALSE(er.parts.empty());
    const auto t = flat_topology(er.parts[0].mesh, cr.document);
    EXPECT_NEAR(t.volume_mm3, 250.0, 1e-6);

    int extrudes = 0;
    double per_element_sum = 0;
    for (const auto& e : t.elements) {
        per_element_sum += e.surface_area_mm2;
        if (e.tag == "extrude") {
            ++extrudes;
            EXPECT_NEAR(e.surface_area_mm2, 150.0, 1e-6);
        }
    }
    EXPECT_EQ(extrudes, 2);
    EXPECT_NEAR(per_element_sum, t.surface_area_mm2, 1e-6);
}

TEST(FlatTopology, TopologyElementMapsToSourceNode) {
    // The old per-element result pre-joined a SourceRange; flat_topology
    // carries node_id, and the source is recovered by indexing the
    // Document. Verify that join lands on the right node.
    auto cr = compile_string(
        "version 0.1\n<part name=\"p\"><extrude height=\"5\">"
        "<rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/></extrude></part>");
    ASSERT_TRUE(cr.ok());
    auto er = evaluate_flat(cr.document);
    ASSERT_TRUE(er.ok());
    ASSERT_FALSE(er.parts.empty());
    const auto t = flat_topology(er.parts[0].mesh, cr.document);

    bool checked = false;
    for (const auto& e : t.elements) {
        if (e.tag != "extrude") continue;
        ASSERT_LT(e.node_id, cr.document.nodes.size());
        EXPECT_EQ(cr.document.nodes[e.node_id].type, cadml::NodeType::Extrude);
        checked = true;
    }
    EXPECT_TRUE(checked);
}

TEST(FlatMeasure, MeasureElementBbox) {
    auto cr = compile_string(
        "version 0.1\n<part name=\"cube\"><extrude height=\"10\">"
        "<rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/></extrude></part>");
    ASSERT_TRUE(cr.ok());
    auto er = evaluate_flat(cr.document);
    ASSERT_TRUE(er.ok());
    ASSERT_FALSE(er.parts.empty());
    const auto& mesh = er.parts[0].mesh;

    const auto t = flat_topology(mesh, cr.document);
    std::uint32_t extrude_id = 0;
    bool found = false;
    for (const auto& e : t.elements)
        if (e.tag == "extrude") { extrude_id = e.node_id; found = true; break; }
    ASSERT_TRUE(found);

    const std::vector<MeasureProbe> probes = {
        { MeasureKind::Bbox, extrude_id, 0 }
    };
    const auto r = flat_measure(mesh, probes);
    ASSERT_EQ(r.items.size(), 1u);
    ASSERT_TRUE(r.items[0].ok) << r.items[0].error;
    EXPECT_NEAR(r.items[0].size[0], 10.0, 1e-6);
    EXPECT_NEAR(r.items[0].size[1], 10.0, 1e-6);
    EXPECT_NEAR(r.items[0].size[2], 10.0, 1e-6);
}

TEST(FlatMeasure, MeasureElementDistance) {
    // Box A x∈[0,5], box B x∈[15,20] → near faces 10 mm apart.
    auto cr = compile_string(
        "version 0.1\n<part name=\"pair\"><union>"
        "<extrude height=\"5\"><rect x=\"0\" y=\"0\" width=\"5\" height=\"5\"/></extrude>"
        "<group transform=\"translate(15, 0, 0)\">"
        "<extrude height=\"5\"><rect x=\"0\" y=\"0\" width=\"5\" height=\"5\"/></extrude>"
        "</group></union></part>");
    ASSERT_TRUE(cr.ok());
    auto er = evaluate_flat(cr.document);
    ASSERT_TRUE(er.ok());
    ASSERT_FALSE(er.parts.empty());
    const auto& mesh = er.parts[0].mesh;

    const auto t = flat_topology(mesh, cr.document);
    std::vector<std::uint32_t> extrude_ids;
    for (const auto& e : t.elements)
        if (e.tag == "extrude") extrude_ids.push_back(e.node_id);
    ASSERT_GE(extrude_ids.size(), 2u);

    const std::vector<MeasureProbe> probes = {
        { MeasureKind::DistanceMin, extrude_ids[0], extrude_ids[1] }
    };
    const auto r = flat_measure(mesh, probes);
    ASSERT_EQ(r.items.size(), 1u);
    ASSERT_TRUE(r.items[0].ok) << r.items[0].error;
    EXPECT_NEAR(r.items[0].distance, 10.0, 1e-6);
}

TEST(FlatMeasure, MeasureMissingElementErrors) {
    auto cr = compile_string(
        "version 0.1\n<part name=\"c\"><extrude height=\"1\">"
        "<rect x=\"0\" y=\"0\" width=\"1\" height=\"1\"/></extrude></part>");
    ASSERT_TRUE(cr.ok());
    auto er = evaluate_flat(cr.document);
    ASSERT_TRUE(er.ok());
    ASSERT_FALSE(er.parts.empty());

    const std::vector<MeasureProbe> probes = {
        { MeasureKind::Bbox, 99999u, 0u }   // no such element
    };
    const auto r = flat_measure(er.parts[0].mesh, probes);
    ASSERT_EQ(r.items.size(), 1u);
    EXPECT_FALSE(r.items[0].ok);
    EXPECT_FALSE(r.items[0].error.empty());
}

// ── Surface distance ─────────────────────────────────────────────────

namespace {

const char* const kTwoPlates =
    "version 0.1\n"
    "<part name=\"a\"><extrude height=\"5\">"
    "<rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/></extrude></part>"
    "<part name=\"b\"><extrude height=\"5\">"
    "<rect x=\"10.5\" y=\"2\" width=\"2\" height=\"2\"/></extrude></part>";

}  // namespace

TEST(FlatMinDistance, MeasuresBetweenSurfacesNotVertices) {
    // The small box faces the middle of the large one's side: their
    // nearest corners are 2.06 apart, their faces 0.5.
    auto er = eval(kTwoPlates);
    ASSERT_TRUE(er.ok());
    const auto d = cadml::engine::flat_min_distance(er.parts[0].mesh,
                                                    er.parts[1].mesh);
    ASSERT_TRUE(d.has_value());
    EXPECT_NEAR(d->distance, 0.5, 1e-9);
    EXPECT_NEAR(d->a.x, 10.0, 1e-9);
    EXPECT_NEAR(d->b.x, 10.5, 1e-9);
    EXPECT_GE(d->a.y, 2.0);
    EXPECT_LE(d->a.y, 4.0);
}

TEST(FlatMinDistance, NothingBeyondTheLimitOrForAnEmptyMesh) {
    auto er = eval(kTwoPlates);
    ASSERT_TRUE(er.ok());
    const auto& a = er.parts[0].mesh;
    const auto& b = er.parts[1].mesh;
    EXPECT_FALSE(cadml::engine::flat_min_distance(a, b, 0.4).has_value());
    EXPECT_TRUE(cadml::engine::flat_min_distance(a, b, 0.6).has_value());
    EXPECT_FALSE(cadml::engine::flat_min_distance(a, {}).has_value());
}

TEST(FlatMinDistance, CrossingSurfacesAreZeroApart) {
    // A thin rod through the middle of a plate: no vertex of either is
    // near the other.
    auto er = eval(
        "version 0.1\n"
        "<part name=\"plate\"><extrude height=\"1\">"
        "<rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/></extrude></part>"
        "<part name=\"rod\"><group transform=\"translate(5, 5, -5)\">"
        "<extrude height=\"11\"><rect x=\"0\" y=\"0\" width=\"0.1\" height=\"0.1\"/>"
        "</extrude></group></part>");
    ASSERT_TRUE(er.ok());
    const auto d = cadml::engine::flat_min_distance(er.parts[0].mesh,
                                                    er.parts[1].mesh);
    ASSERT_TRUE(d.has_value());
    EXPECT_EQ(d->distance, 0.0);
}

TEST(FlatMeasure, MinDistanceJoinsElementsOfDifferentParts) {
    auto cr = compile_string(kTwoPlates);
    ASSERT_TRUE(cr.ok());
    auto er = evaluate_flat(cr.document);
    ASSERT_TRUE(er.ok());
    const auto mesh = cadml::engine::merged_mesh(er.parts);
    const auto t = flat_topology(mesh, cr.document);
    ASSERT_EQ(t.elements.size(), 2u);

    const auto a = t.elements[0].node_id, b = t.elements[1].node_id;
    // Looking in one part only, the other element is not there.
    const auto alone = flat_measure(er.parts[0].mesh,
                                    {{ MeasureKind::DistanceMin, a, b }});
    EXPECT_FALSE(alone.items[0].ok);

    const auto r = flat_measure(mesh, {{ MeasureKind::DistanceMin, a, b }});
    ASSERT_TRUE(r.items[0].ok) << r.items[0].error;
    EXPECT_NEAR(r.items[0].distance, 0.5, 1e-9);
    EXPECT_NEAR(std::fabs(r.items[0].closest_a[0] - r.items[0].closest_b[0]),
                0.5, 1e-9);
}

// ── Closure, orientation, pieces ─────────────────────────────────────

TEST(FlatAdjacency, CubeIsOneClosedBody) {
    auto er = eval(
        "version 0.1\n<part><extrude height=\"10\">"
        "<rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/></extrude></part>");
    ASSERT_TRUE(er.ok());
    const auto t = cadml::engine::flat_topology_adjacency(er.parts[0].mesh);
    EXPECT_TRUE(t.watertight);
    EXPECT_EQ(t.body_count, 1u);
    EXPECT_EQ(t.boundary_edges, 0u);
    EXPECT_NEAR(t.volume, 1000.0, 1e-9);
    EXPECT_EQ(t.genus_estimate, 0);
    EXPECT_TRUE(flat_mass_properties(er.parts[0].mesh).is_watertight);
}

TEST(FlatAdjacency, MissingTriangleIsNotWatertight) {
    auto er = eval(
        "version 0.1\n<part><extrude height=\"10\">"
        "<rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/></extrude></part>");
    ASSERT_TRUE(er.ok());
    auto mesh = er.parts[0].mesh;
    mesh.indices.resize(mesh.indices.size() - 3);
    const auto t = cadml::engine::flat_topology_adjacency(mesh);
    EXPECT_FALSE(t.watertight);
    EXPECT_EQ(t.boundary_edges, 3u);
    EXPECT_EQ(t.body_count, 0u);
    EXPECT_FALSE(flat_mass_properties(mesh).is_watertight);
}

TEST(FlatAdjacency, InsideOutCubeHasNegativeVolumeAndNoBody) {
    auto er = eval(
        "version 0.1\n<part><extrude height=\"10\">"
        "<rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/></extrude></part>");
    ASSERT_TRUE(er.ok());
    auto mesh = er.parts[0].mesh;
    for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        std::swap(mesh.indices[i], mesh.indices[i + 1]);
    }
    const auto t = cadml::engine::flat_topology_adjacency(mesh);
    EXPECT_TRUE(t.watertight);
    EXPECT_NEAR(t.volume, -1000.0, 1e-9);
    EXPECT_EQ(t.body_count, 0u);
    EXPECT_FALSE(flat_mass_properties(mesh).is_watertight);
}

TEST(FlatAdjacency, OneFlippedTriangleIsNotWatertight) {
    auto er = eval(
        "version 0.1\n<part><extrude height=\"10\">"
        "<rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/></extrude></part>");
    ASSERT_TRUE(er.ok());
    auto mesh = er.parts[0].mesh;
    std::swap(mesh.indices[0], mesh.indices[1]);
    EXPECT_FALSE(cadml::engine::flat_topology_adjacency(mesh).watertight);
}

TEST(FlatAdjacency, LoosePiecesAreCountedAndACavityIsNotOne) {
    auto loose = eval(
        "version 0.1\n<part><union>"
        "<extrude height=\"5\"><rect x=\"0\" y=\"0\" width=\"5\" height=\"5\"/></extrude>"
        "<group transform=\"translate(10, 0, 0)\">"
        "<extrude height=\"5\"><rect x=\"0\" y=\"0\" width=\"5\" height=\"5\"/></extrude>"
        "</group></union></part>");
    ASSERT_TRUE(loose.ok());
    EXPECT_EQ(cadml::engine::flat_topology_adjacency(loose.parts[0].mesh)
                  .body_count, 2u);

    auto hollow = eval(
        "version 0.1\n<part><difference>"
        "<extrude height=\"20\"><rect x=\"0\" y=\"0\" width=\"20\" height=\"20\"/></extrude>"
        "<group transform=\"translate(2, 2, 2)\">"
        "<extrude height=\"16\"><rect x=\"0\" y=\"0\" width=\"16\" height=\"16\"/></extrude>"
        "</group></difference></part>");
    ASSERT_TRUE(hollow.ok());
    const auto t = cadml::engine::flat_topology_adjacency(hollow.parts[0].mesh);
    EXPECT_TRUE(t.watertight);
    EXPECT_EQ(t.shell_count, 2u);
    EXPECT_EQ(t.body_count, 1u);
}

// A cylinder that stands on the wide end of a cone, face on face. `turn` is
// put on each of them.
std::string cylinder_on_cone(const std::string& turn) {
    const std::string group = "<group transform=\"" + turn;
    return "version 0.4\n<part name=\"p\">" + group +
        " translate(0, 0, 1.5)\"><extrude height=\"10\"><circle r=\"4\"/>"
        "</extrude></group>" + group +
        "\"><revolve axis=\"z\"><path d=\"M 0,0 L 0.5,0 4,1.5 0,1.5 Z\"/>"
        "</revolve></group></part>";
}

TEST(FlatAdjacency, SolidsThatMeetFaceToFaceJoin) {
    // The revolve once turned its flat top a rounding error out of level.
    for (const std::string turn :
         { "translate(0, 0, 0)", "translate(50, 20, -30)" }) {
        const auto r = eval(cylinder_on_cone(turn));
        ASSERT_TRUE(r.ok());
        const auto t = cadml::engine::flat_topology_adjacency(r.parts[0].mesh);
        EXPECT_EQ(t.non_manifold_edges, 0u) << turn;
        EXPECT_FALSE(t.sheet_at) << turn;
        EXPECT_EQ(t.body_count, 1u) << turn;
    }
}

TEST(FlatAdjacency, ASheetOfNoThicknessIsNoBody) {
    // On a slant the two faces are not in one plane to the last bit.
    for (const std::string move : { "", "translate(50, 20, -30) " }) {
        const auto r = eval(cylinder_on_cone(move + "rotate(30, 1, 2, 0.5)"));
        ASSERT_TRUE(r.ok());
        const auto t = cadml::engine::flat_topology_adjacency(r.parts[0].mesh);
        EXPECT_TRUE(t.watertight) << move;
        EXPECT_TRUE(t.sheet_at) << move;
        EXPECT_LE(t.body_count, 1u) << move;
    }
}

TEST(FlatAdjacency, PiecesThatMeetOnlyAlongAnEdgeAreLoose) {
    auto r = eval(
        "version 0.4\n<part name=\"p\">"
        "<extrude height=\"5\"><rect x=\"0\" y=\"0\" width=\"5\" height=\"5\"/></extrude>"
        "<extrude height=\"5\"><rect x=\"5\" y=\"5\" width=\"5\" height=\"5\"/></extrude>"
        "</part>");
    ASSERT_TRUE(r.ok());
    const auto t = cadml::engine::flat_topology_adjacency(r.parts[0].mesh);
    EXPECT_TRUE(t.watertight);
    EXPECT_FALSE(t.sheet_at);
    EXPECT_EQ(t.body_count, 2u);
    EXPECT_NEAR(t.volume, 250.0, 1e-9);
    EXPECT_NEAR(t.area, 300.0, 1e-9);
}

// ── Cross-section ────────────────────────────────────────────────────

namespace {

const char* const kDrilledPlate =
    "version 0.1\n<part><difference>"
    "<extrude height=\"4\"><rect x=\"0\" y=\"0\" width=\"20\" height=\"10\"/></extrude>"
    "<group transform=\"translate(5, 5, -1)\">"
    "<extrude height=\"6\"><rect x=\"-1\" y=\"-1\" width=\"2\" height=\"2\"/></extrude>"
    "</group></difference></part>";

}  // namespace

TEST(FlatSection, PlanViewShowsTheOutlineAndTheHole) {
    auto er = eval(kDrilledPlate);
    ASSERT_TRUE(er.ok());
    const auto s = cadml::engine::flat_section(er.parts[0].mesh, "xy", 2);
    ASSERT_TRUE(s.ok()) << s.error;
    ASSERT_EQ(s.outlines.size(), 2u);
    double outer = 0, hole = 0;
    for (const auto& o : s.outlines) (o.area > 0 ? outer : hole) += o.area;
    EXPECT_NEAR(outer, 200.0, 1e-9);
    EXPECT_NEAR(hole, -4.0, 1e-9);
    for (const auto& o : s.outlines) {
        if (o.area < 0) continue;
        EXPECT_NEAR(o.min[0], 0.0, 1e-9);
        EXPECT_NEAR(o.max[0], 20.0, 1e-9);
        EXPECT_NEAR(o.max[1], 10.0, 1e-9);
    }
}

TEST(FlatSection, OnlyCornersArePoints) {
    auto er = eval("version 0.4\n<part name=\"p\"><extrude height=\"10\">"
                   "<circle r=\"5\" segments=\"6\"/></extrude>"
                   "<group transform=\"translate(20, 0, 0)\"><extrude height=\"10\">"
                   "<circle r=\"5\" segments=\"4096\"/></extrude></group></part>");
    ASSERT_TRUE(er.ok());
    const auto s = cadml::engine::flat_section(er.parts[0].mesh, "xy", 4);
    ASSERT_EQ(s.outlines.size(), 2u);
    EXPECT_EQ(std::min(s.outlines[0].points.size(), s.outlines[1].points.size()), 6u);
    EXPECT_EQ(std::max(s.outlines[0].points.size(), s.outlines[1].points.size()), 4096u);
}

TEST(FlatSection, SidePlanesDrawTheirTwoAxes) {
    auto er = eval(kDrilledPlate);
    ASSERT_TRUE(er.ok());
    // At y = 5 the cut passes through the hole: two pieces of plate, x by z.
    const auto xz = cadml::engine::flat_section(er.parts[0].mesh, "xz", 5);
    ASSERT_TRUE(xz.ok());
    ASSERT_EQ(xz.outlines.size(), 2u);
    double area = 0, x_max = 0, z_max = 0;
    for (const auto& o : xz.outlines) {
        EXPECT_GT(o.area, 0);
        area += o.area;
        x_max = std::max(x_max, o.max[0]);
        z_max = std::max(z_max, o.max[1]);
    }
    EXPECT_NEAR(area, (20 - 2) * 4.0, 1e-9);
    EXPECT_NEAR(x_max, 20.0, 1e-9);
    EXPECT_NEAR(z_max, 4.0, 1e-9);

    // At x = 15 the plate is whole: y by z.
    const auto yz = cadml::engine::flat_section(er.parts[0].mesh, "yz", 15);
    ASSERT_TRUE(yz.ok());
    ASSERT_EQ(yz.outlines.size(), 1u);
    EXPECT_NEAR(yz.outlines[0].area, 40.0, 1e-9);
    EXPECT_NEAR(yz.outlines[0].max[0], 10.0, 1e-9);
    EXPECT_NEAR(yz.outlines[0].max[1], 4.0, 1e-9);
}

TEST(FlatSection, MissesAndMistakes) {
    auto er = eval(kDrilledPlate);
    ASSERT_TRUE(er.ok());
    const auto& mesh = er.parts[0].mesh;
    EXPECT_TRUE(cadml::engine::flat_section(mesh, "xy", 50).outlines.empty());
    EXPECT_FALSE(cadml::engine::flat_section(mesh, "zz", 1).ok());

    auto open = mesh;
    open.indices.resize(open.indices.size() - 3);
    EXPECT_FALSE(cadml::engine::flat_section(open, "xy", 2).ok());
}
