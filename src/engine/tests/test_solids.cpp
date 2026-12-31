// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org
//
// Solids checked against volumes and bounds worked out by hand, with a
// check of the surface that does not rely on the kernel's own.

#include <cadml/compile/bundler.hpp>
#include <cadml/constants.hpp>
#include <cadml/engine/flat_evaluator.hpp>
#include <cadml/engine/flat_stl.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>

using namespace cadml;
using cadml::engine::evaluate_flat;
using cadml::engine::FlatEvalResult;
using cadml::engine::FlatMesh;

namespace {

FlatEvalResult eval_part(const std::string& body,
                         const std::string& version = "0.3") {
    const auto c = compile::compile_string(
        "version " + version + "\nunits mm\n<part name=\"p\">" + body +
        "</part>");
    EXPECT_TRUE(c.ok()) << (c.errors.empty() ? "" : c.errors[0].message);
    return evaluate_flat(c.document);
}


// Positive when the faces point outwards.
double volume(const FlatMesh& m) {
    double six = 0;
    for (std::size_t i = 0; i + 2 < m.indices.size(); i += 3) {
        six += m.vertices[m.indices[i]].dot(
            m.vertices[m.indices[i + 1]].cross(m.vertices[m.indices[i + 2]]));
    }
    return six / 6;
}

// Every edge is used as often in one direction as in the other.
bool closed(const FlatMesh& m) {
    using Point = std::array<long long, 3>;
    const auto at = [&](std::uint32_t i) {
        const Vec3 v = m.vertices[i];
        return Point{ std::llround(v.x * 1e6), std::llround(v.y * 1e6),
                      std::llround(v.z * 1e6) };
    };
    std::map<std::pair<Point, Point>, int> uses;
    for (std::size_t i = 0; i + 2 < m.indices.size(); i += 3) {
        for (int k = 0; k < 3; ++k) {
            const Point a = at(m.indices[i + k]);
            const Point b = at(m.indices[i + (k + 1) % 3]);
            if (a < b) ++uses[{ a, b }];
            if (b < a) --uses[{ b, a }];
        }
    }
    return !m.indices.empty() &&
           std::all_of(uses.begin(), uses.end(),
                       [](const auto& u) { return u.second == 0; });
}

std::pair<Vec3, Vec3> bounds(const FlatMesh& m) {
    Vec3 lo = m.vertices.at(0), hi = lo;
    for (const Vec3 v : m.vertices) {
        lo = { std::min(lo.x, v.x), std::min(lo.y, v.y), std::min(lo.z, v.z) };
        hi = { std::max(hi.x, v.x), std::max(hi.y, v.y), std::max(hi.z, v.z) };
    }
    return { lo, hi };
}

const std::string kBox = "<extrude height=\"10\"><rect width=\"10\""
                         " height=\"10\"/></extrude>";

std::string moved(double x, double y, double z, const std::string& body) {
    return "<group transform=\"translate(" + std::to_string(x) + ", " +
           std::to_string(y) + ", " + std::to_string(z) + ")\">" + body +
           "</group>";
}

}  // namespace

// ─── Revolve ────────────────────────────────────────────────────────

// Any axis, either side of it, and either way round give the same solid.
using Turn = std::tuple<const char*, int, int>;
class RevolveTurns : public ::testing::TestWithParam<Turn> {};

TEST_P(RevolveTurns, IsClosedAndTheRightWayOut) {
    const auto [axis, side, angle] = GetParam();
    const bool about_x = std::string(axis).find('x') != std::string::npos;
    // 2 wide and 10 long, 5 to 7 away from the axis.
    const std::string radial = side > 0 ? "5" : "-7";
    const std::string rect = about_x
        ? "<rect x=\"1\" y=\"" + radial + "\" width=\"10\" height=\"2\"/>"
        : "<rect x=\"" + radial + "\" y=\"1\" width=\"2\" height=\"10\"/>";
    const auto r = eval_part("<revolve axis=\"" + std::string(axis) +
                             "\" angle=\"" + std::to_string(angle) +
                             "\" segments=\"360\">" + rect + "</revolve>");
    ASSERT_TRUE(r.ok());
    const auto& mesh = r.parts.at(0).mesh;
    EXPECT_TRUE(closed(mesh));
    const double full = kPi * (7 * 7 - 5 * 5) * 10;
    EXPECT_NEAR(volume(mesh), full * std::min(std::abs(angle), 360) / 360,
                full * 1e-3);
}

INSTANTIATE_TEST_SUITE_P(
    All, RevolveTurns,
    ::testing::Combine(::testing::Values("x", "-x", "y", "-y", "z", "-z"),
                       ::testing::Values(1, -1),
                       ::testing::Values(360, 180, 90, -90, 275)));

TEST(Solids, CuttingWithARevolveAboutXRemovesMaterial) {
    const auto r = eval_part(
        "<difference>" + kBox + moved(0, 5, 10,
            "<revolve axis=\"x\" segments=\"360\">"
            "<rect y=\"0\" width=\"10\" height=\"3\"/></revolve>") +
        "</difference>");
    ASSERT_TRUE(r.ok());
    EXPECT_NEAR(volume(r.parts[0].mesh), 1000 - kPi * 9 * 10 / 2, 0.1);
}

TEST(Solids, APartialRevolveCanBeJoined) {
    const auto r = eval_part(
        "<union>" + kBox + "<revolve axis=\"z\" angle=\"180\""
        " segments=\"360\"><rect x=\"0\" y=\"-5\" width=\"4\" height=\"5\"/>"
        "</revolve></union>");
    ASSERT_TRUE(r.ok());
    EXPECT_TRUE(r.warnings.empty());
    EXPECT_NEAR(volume(r.parts[0].mesh), 1000 + kPi * 16 * 5 / 2, 0.1);
}

// ─── Sweep ──────────────────────────────────────────────────────────

TEST(Solids, ALeftHandedSweepMirrorsARightHandedOne) {
    double volumes[2];
    for (const bool left : { false, true }) {
        const auto r = eval_part(
            std::string("<sweep><circle r=\"0.5\"/><helix radius=\"10\""
                        " pitch=\"3\" turns=\"2\" direction=\"") +
            (left ? "cw" : "ccw") + "\"/></sweep>");
        ASSERT_TRUE(r.ok());
        EXPECT_TRUE(closed(r.parts[0].mesh));
        volumes[left] = volume(r.parts[0].mesh);
    }
    EXPECT_GT(volumes[0], 0);
    EXPECT_NEAR(volumes[0], volumes[1], 1e-6);
}

// ─── Shapes side by side are one solid ──────────────────────────────

TEST(Solids, OverlappingSiblingsAreCountedOnce) {
    for (const std::string& body : {
             kBox + moved(5, 0, 0, kBox),
             "<group>" + kBox + moved(5, 0, 0, kBox) + "</group>",
             std::string("<pattern count=\"2\" type=\"linear\" axis=\"x\""
                         " spacing=\"5\">") + kBox + "</pattern>" }) {
        const auto r = eval_part(body);
        ASSERT_TRUE(r.ok());
        EXPECT_NEAR(volume(r.parts[0].mesh), 1500, 1e-6) << body;
        EXPECT_TRUE(closed(r.parts[0].mesh));
    }
}

TEST(Solids, SeparateSiblingsAreLeftAsTheyAre) {
    const auto r = eval_part(kBox + moved(20, 0, 0, kBox));
    ASSERT_TRUE(r.ok());
    EXPECT_NEAR(volume(r.parts[0].mesh), 2000, 1e-6);
    EXPECT_EQ(r.parts[0].mesh.triangle_count(), 24u);
}

TEST(Solids, AGroupOfOverlappingShapesCanBeCut) {
    const auto r = eval_part(
        "<difference><group>" + kBox + moved(5, 0, 0, kBox) + "</group>" +
        moved(-1, -1, 5, "<extrude height=\"9\"><rect width=\"50\""
                         " height=\"50\"/></extrude>") + "</difference>");
    ASSERT_TRUE(r.ok());
    EXPECT_NEAR(volume(r.parts[0].mesh), 750, 1e-6);
}

// ─── Empty shapes ───────────────────────────────────────────────────

const std::string kNothing =
    "<extrude height=\"0\"><circle r=\"1\"/></extrude>";

TEST(Solids, ACutterNeverBecomesTheSolid) {
    for (const std::string op : { "difference", "intersect" }) {
        const std::string body =
            "<" + op + ">" + kNothing + kBox + "</" + op + ">";
        const auto old = eval_part(body);
        EXPECT_TRUE(old.ok());
        EXPECT_TRUE(old.parts.at(0).mesh.vertices.empty()) << op;
        EXPECT_FALSE(old.warnings.empty());
        EXPECT_FALSE(eval_part(body, "0.4").ok()) << op;
    }
}

TEST(Solids, AnEmptyPartIsReported) {
    // Everything is cut away, and nothing else says so.
    const std::string gone = "<difference>" + kBox + kBox + "</difference>";
    const auto old = eval_part(gone);
    EXPECT_TRUE(old.ok());
    ASSERT_EQ(old.warnings.size(), 1u);
    EXPECT_NE(old.warnings[0].message.find("part `p`"), std::string::npos);
    EXPECT_FALSE(eval_part(gone, "0.4").ok());
}

TEST(Solids, HintsStayWarningsIn04) {
    // Drawn clockwise: turned round, and only mentioned.
    const auto r = eval_part("<extrude height=\"1\"><path d=\"M 0 0 L 0 5"
                             " L 5 5 L 5 0 Z\"/></extrude>", "0.4");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.warnings.size(), 1u);
    EXPECT_NEAR(volume(r.parts.at(0).mesh), 25, 1e-9);
}

TEST(Solids, AnInsideOutStlIsTurnedRound) {
    // A tetrahedron with every face wound inwards.
    std::string stl = "solid t\n";
    const char* p[] = { "0 0 0", "6 0 0", "0 6 0", "0 0 6" };
    const int faces[][3] = { { 0, 1, 2 }, { 0, 3, 1 }, { 0, 2, 3 },
                             { 1, 3, 2 } };
    for (const auto& f : faces) {
        stl += "facet normal 0 0 0\nouter loop\n";
        for (const int i : f) stl += std::string("vertex ") + p[i] + "\n";
        stl += "endloop\nendfacet\n";
    }
    const auto c = compile::compile_in_memory(
        { { "t.stl", stl },
          { "main.cadml", "version 0.3\n<part name=\"p\">"
                          "<stl src=\"t.stl\"/></part>" } },
        "main.cadml");
    ASSERT_TRUE(c.ok()) << c.errors[0].message;
    const auto r = evaluate_flat(c.document);
    ASSERT_TRUE(r.ok());
    EXPECT_NEAR(volume(r.parts[0].mesh), 36, 1e-4);
}

// ─── Parts joined by their ports ────────────────────────────────────

namespace {

FlatMesh assemble(const std::string& child_port,
                  const std::string& parent_port,
                  const std::string& assembly) {
    const auto c = compile::compile_in_memory(
        { { "base.cadml", "version 0.3\n<part name=\"base\"><extrude"
                          " height=\"10\"><rect width=\"40\" height=\"30\"/>"
                          "</extrude><port name=\"p\" " + parent_port +
                          "/></part>" },
          { "arm.cadml", "version 0.3\n<part name=\"arm\"><extrude"
                         " height=\"7\"><rect width=\"2\" height=\"3\"/>"
                         "</extrude><port name=\"foot\" " + child_port +
                         "/><port name=\"tip\" position=\"1 0 7\""
                         " normal=\"0 -1 0\" up=\"0 0 1\"/></part>" },
          { "main.cadml", "version 0.3\nimport \"base.cadml\"\n"
                          "import \"arm.cadml\"\n<assembly name=\"a\">" +
                          assembly + "</assembly>" } },
        "main.cadml");
    EXPECT_TRUE(c.ok()) << (c.errors.empty() ? "" : c.errors[0].message);
    const auto r = evaluate_flat(c.document);
    EXPECT_TRUE(r.ok());
    return r.parts.at(0).mesh;
}

void expect_bounds(const FlatMesh& m, Vec3 lo, Vec3 hi) {
    const auto [l, h] = bounds(m);
    EXPECT_NEAR((l - lo).dot(l - lo), 0, 1e-12)
        << l.x << ' ' << l.y << ' ' << l.z;
    EXPECT_NEAR((h - hi).dot(h - hi), 0, 1e-12)
        << h.x << ' ' << h.y << ' ' << h.z;
}

const std::string kMated = "<base><arm at=\"p\" port=\"foot\"/></base>";

}  // namespace

TEST(Mates, APartIsTurnedToFaceItsParent) {
    // The foot of the arm sits on the side of the base, so the arm, 7
    // long, points along x.
    expect_bounds(
        assemble("position=\"1 1.5 0\" normal=\"0 0 -1\" up=\"0 1 0\"",
                 "position=\"40 15 5\" normal=\"1 0 0\" up=\"0 1 0\"", kMated),
        { 0, 0, 0 }, { 47, 30, 10 });
    // On top it stands up, wherever its own port points.
    expect_bounds(
        assemble("position=\"1 1.5 0\" normal=\"0 0 -1\" up=\"0 1 0\"",
                 "position=\"5 5 10\" normal=\"0 0 1\" up=\"0 1 0\"", kMated),
        { 0, 0, 0 }, { 40, 30, 17 });
    // Joined by its top it is upside down: exactly half a turn.
    expect_bounds(
        assemble("position=\"1 1.5 7\" normal=\"0 0 1\" up=\"0 1 0\"",
                 "position=\"5 5 10\" normal=\"0 0 1\" up=\"0 1 0\"", kMated),
        { 0, 0, 0 }, { 40, 30, 17 });
}

TEST(Mates, UpTurnsAPartAboutTheJoint) {
    // The arm is 2 by 3. With `up` a quarter turn round it is 3 by 2, seen
    // at the edge of the base it hangs over.
    const std::string foot =
        "position=\"1 1.5 0\" normal=\"0 0 -1\" up=\"0 1 0\"";
    expect_bounds(assemble(foot, "position=\"40 5 10\" normal=\"0 0 1\""
                                 " up=\"0 1 0\"", kMated),
                  { 0, 0, 0 }, { 41, 30, 17 });
    expect_bounds(assemble(foot, "position=\"40 5 10\" normal=\"0 0 1\""
                                 " up=\"1 0 0\"", kMated),
                  { 0, 0, 0 }, { 41.5, 30, 17 });
}

TEST(Mates, AChainFollowsEachTurn) {
    // The first arm points along x. The second stands on the first one's
    // side, near its tip, so it must be placed from there.
    const auto m = assemble(
        "position=\"1 1.5 0\" normal=\"0 0 -1\" up=\"0 1 0\"",
        "position=\"40 15 5\" normal=\"1 0 0\" up=\"0 1 0\"",
        "<base><arm id=\"one\" at=\"p\" port=\"foot\">"
        "<arm id=\"two\" at=\"tip\" port=\"foot\"/></arm></base>");
    const auto [lo, hi] = bounds(m);
    // From the side of the first arm, at y 13.5, the second is 7 long.
    double reach = 0;
    for (const Vec3 v : m.vertices) {
        if (v.x > 40 + 5.4) reach = std::max(reach, 13.5 - v.y);
    }
    EXPECT_NEAR(reach, 7, 1e-6);
    EXPECT_NEAR(hi.x, 48.5, 1e-6);
    EXPECT_NEAR(lo.x, 0, 1e-9);
}

// ─── Curve accuracy ─────────────────────────────────────────────────

namespace {

FlatMesh solid(const std::string& body, const std::string& version,
               const std::string& units = "mm") {
    const auto c = compile::compile_string(
        "version " + version + "\nunits " + units + "\n<part name=\"p\">" +
        body + "</part>");
    EXPECT_TRUE(c.ok());
    const auto r = evaluate_flat(c.document);
    EXPECT_TRUE(r.ok() && r.warnings.empty()) << body;
    return r.parts.at(0).mesh;
}

// The shapes below are each a disc, or a ring, of radius 50.
const std::string kDisc = "<extrude height=\"1\"><circle r=\"50\"/></extrude>";
const std::string kTurned = "<revolve axis=\"z\"><rect width=\"50\""
                            " height=\"1\"/></revolve>";
const std::string kRounded = "<extrude height=\"1\"><rect x=\"-50\" y=\"-50\""
                             " width=\"100\" height=\"100\" rx=\"50\"/></extrude>";
const std::string kArcs = "<extrude height=\"1\"><path d=\"M -50 0 A 50 50 0 0"
                          " 1 50 0 A 50 50 0 0 1 -50 0 Z\"/></extrude>";
const std::string kCoil = "<sweep><rect x=\"-1\" y=\"-1\" width=\"2\""
                          " height=\"2\"/><helix radius=\"49\" pitch=\"5\""
                          " turns=\"1\"/></sweep>";

// The furthest the middle of an outer edge is inside the circle of radius
// 50 about the z axis.
double flat_by(const FlatMesh& m) {
    double worst = 0;
    for (std::size_t i = 0; i + 2 < m.indices.size(); i += 3) {
        // The flat ends are cut into triangles from rim to rim.
        if (m.vertices[m.indices[i]].z == m.vertices[m.indices[i + 1]].z &&
            m.vertices[m.indices[i]].z == m.vertices[m.indices[i + 2]].z) {
            continue;
        }
        for (int k = 0; k < 3; ++k) {
            const Vec3 a = m.vertices[m.indices[i + k]];
            const Vec3 b = m.vertices[m.indices[i + (k + 1) % 3]];
            if (std::abs(std::hypot(a.x, a.y) - 50) > 1e-6 ||
                std::abs(std::hypot(b.x, b.y) - 50) > 1e-6 ||
                (a - b).length() > 20) {
                continue;
            }
            worst = std::max(worst, 50 - std::hypot((a.x + b.x) / 2,
                                                    (a.y + b.y) / 2));
        }
    }
    return worst;
}

}  // namespace

TEST(CurveAccuracy, EveryCurveIsWithinFiveMicronsFrom04) {
    for (const auto& shape : { kDisc, kTurned, kRounded, kArcs, kCoil }) {
        const double flat = flat_by(solid(shape, "0.4"));
        EXPECT_GT(flat, 0.0005) << shape;
        EXPECT_LE(flat, kCurveToleranceMm + 1e-9) << shape;
    }
    // A turned shaft and an extruded hole of one radius have the same facets.
    EXPECT_EQ(solid(kDisc, "0.4").triangle_count(), 4u * 224 - 4);
    EXPECT_EQ(solid(kTurned, "0.4").triangle_count(), 8u * 224);
}

TEST(CurveAccuracy, IsInMillimetresWhateverTheUnits) {
    const auto disc = [](const std::string& r) {
        return "<extrude height=\"1\"><circle r=\"" + r + "\"/></extrude>";
    };
    const auto mm = solid(kDisc, "0.4").triangle_count();
    EXPECT_EQ(solid(disc("5"), "0.4", "cm").triangle_count(), mm);
    EXPECT_EQ(solid(disc("0.05"), "0.4", "m").triangle_count(), mm);
    EXPECT_EQ(solid(disc("{50 / 25.4}"), "0.4", "in").triangle_count(), mm);
}

TEST(CurveAccuracy, ExplicitSegmentsWin) {
    EXPECT_EQ(solid("<extrude height=\"1\"><circle r=\"50\" segments=\"6\"/>"
                    "</extrude>", "0.4").triangle_count(), 4u * 6 - 4);
    EXPECT_EQ(solid("<revolve axis=\"z\" segments=\"12\"><rect width=\"50\""
                    " height=\"1\"/></revolve>", "0.4").triangle_count(),
              8u * 12);
}

TEST(CurveAccuracy, SegmentsAreCapped) {
    EXPECT_EQ(solid("<extrude height=\"1\"><circle r=\"1e6\"/></extrude>", "0.4")
                  .triangle_count(), 4u * kCurveSegmentsMax - 4);
    // A quarter turn of a path is at most 256 pieces.
    EXPECT_LE(solid("<extrude height=\"1\"><path d=\"M -1e6 0 A 1e6 1e6 0 0 1"
                    " 1e6 0 A 1e6 1e6 0 0 1 -1e6 0 Z\"/></extrude>", "0.4")
                  .triangle_count(), 4u * kCurveSegmentsMax - 4);
    // A circle is as wide as it is tall: a point on each axis.
    const auto [lo, hi] = bounds(solid(
        "<extrude height=\"1\"><circle r=\"5\"/></extrude>", "0.4"));
    EXPECT_EQ(lo.x, -5);
    EXPECT_EQ(hi.x, 5);
    EXPECT_NEAR(lo.y, -5, 1e-12);
    EXPECT_NEAR(hi.y, 5, 1e-12);
}

TEST(CurveAccuracy, OlderDocumentsKeepTheirFacets) {
    // Counts and volumes as release 0.3.0 gives them.
    const struct { const std::string& shape; std::size_t triangles; double v; }
    was[] = {
        { kDisc, 888, 7852.94 },
        { kTurned, 256, 7803.61 },
        { kArcs, 1500, 7855.69 },
    };
    for (const auto& w : was) {
        const auto m = solid(w.shape, "0.3");
        EXPECT_EQ(m.triangle_count(), w.triangles) << w.shape;
        EXPECT_NEAR(volume(m), w.v, 0.005) << w.shape;
    }
    // Eight steps to a rounded corner, 32 to a turn of a helix, and
    // tolerances in the document's own units.
    EXPECT_EQ(solid("<extrude height=\"1\"><rect width=\"300\" height=\"200\""
                    " rx=\"50\"/></extrude>", "0.3").triangle_count(), 4u * 36 - 4);
    EXPECT_EQ(solid(kCoil, "0.3").triangle_count(), 8u * 32 + 4);
    EXPECT_EQ(solid("<extrude height=\"1\"><circle r=\"5\"/></extrude>", "0.3",
                    "in").triangle_count(), 4u * 71 - 4);
}

TEST(CurveAccuracy, FollowsTheLargestStretchAbove) {
    const auto disc = [](const std::string& transforms, const std::string& r) {
        std::string open, close;
        std::istringstream in(transforms);
        for (std::string t; std::getline(in, t, ';');) {
            open += "<group transform=\"" + t + "\">";
            close += "</group>";
        }
        return solid(open + "<extrude height=\"1\"><circle r=\"" + r +
                     "\"/></extrude>" + close, "0.4").triangle_count();
    };
    const auto full = solid(kDisc, "0.4").triangle_count();
    EXPECT_EQ(disc("scale(100, 100, 0.01)", "0.5"), full);
    EXPECT_EQ(disc("scale(100, 1, 1)", "0.5"), full);
    EXPECT_EQ(disc("scale(100, 1, 1) rotate(45, 0, 0, 1)", "0.5"), full);
    EXPECT_EQ(disc("scale(1, 1, 50);rotate(90, 0, 1, 0);scale(2, 2, 2)", "0.5"),
              full);
    // One transform undoes the other: nothing is larger than drawn.
    EXPECT_EQ(disc("scale(0.01, 1, 1);scale(100, 1, 1)", "50"), full);
}

TEST(CurveAccuracy, FollowsTheScaleAbove) {
    // A part drawn in metres and scaled into a millimetre file, as the
    // compiler does for an import, has the facets of one drawn in
    // millimetres.
    const auto mm = solid(kDisc, "0.4").triangle_count();
    EXPECT_EQ(solid("<group transform=\"scale(1000, 1000, 1000)\"><extrude"
                    " height=\"0.001\"><circle r=\"0.05\"/></extrude></group>",
                    "0.4").triangle_count(), mm);
    EXPECT_EQ(solid("<group transform=\"scale(1000, 1000, 1000)\"><revolve"
                    " axis=\"z\"><rect width=\"0.05\" height=\"0.001\"/></revolve>"
                    "</group>", "0.4").triangle_count(),
              solid(kTurned, "0.4").triangle_count());
    // And a part made smaller is not cut finer than it needs.
    EXPECT_EQ(solid("<group transform=\"scale(0.5, 0.5, 0.5) rotate(30, 0, 0, 1)\">"
                    "<extrude height=\"2\"><circle r=\"100\"/></extrude></group>",
                    "0.4").triangle_count(), mm);
    // A def used at two scales is built for each.
    const auto c = compile::compile_string(
        "version 0.4\nunits mm\n<def name=\"disc\">" + kDisc + "</def>"
        "<part name=\"p\"><disc/><group transform=\"translate(200, 0, 0)"
        " scale(0.01, 0.01, 0.01)\"><disc/></group></part>");
    engine::FlatMeshCache cache;
    engine::EvalOptions options;
    options.cache = &cache;
    const auto r = evaluate_flat(c.document, options);
    ASSERT_TRUE(r.ok());
    EXPECT_LT(r.parts.at(0).mesh.triangle_count(), 2 * mm);
    EXPECT_EQ(cache.size(), 2u);
}

// ─── What an error leaves ───────────────────────────────────────────

TEST(Errors, AnElementThatReportsOneHandsOnNoSolid) {
    const std::string box = "<extrude height=\"1\"><rect width=\"1\""
                            " height=\"1\"/></extrude>";
    const std::string bad = "<group transform=\"translate(5, 0, 0)\"><fillet"
                            " radius=\"6\"><extrude height=\"10\"><rect width=\"30\""
                            " height=\"20\"/></extrude></fillet></group>";
    // An older file keeps what it drew.
    const auto old = eval_part(box + bad);
    EXPECT_TRUE(old.ok());
    EXPECT_GT(old.parts.at(0).mesh.triangle_count(), 12u);
    // From 0.4 the rest of the part is built without it.
    const auto now = eval_part(box + bad, "0.4");
    ASSERT_EQ(now.errors.size(), 1u);
    EXPECT_NE(now.errors[0].message.find("fillet"), std::string::npos);
    EXPECT_EQ(now.parts.at(0).mesh.triangle_count(), 12u);
    // Nothing is cut from, or with, a shape that failed, and nothing more
    // is said about it.
    const auto cut = eval_part("<difference>" + bad + box + "</difference>" +
                               "<difference>" + box + bad + "</difference>",
                               "0.4");
    EXPECT_EQ(cut.errors.size(), 2u);   // one for each place it is written
    EXPECT_TRUE(cut.parts.at(0).mesh.vertices.empty());
}

TEST(Errors, ASweepThroughItsAxisIsNeverBuilt) {
    // Two of these could not be joined in any time.
    const std::string sweep =
        "<sweep><circle r=\"18.7\" segments=\"3\"/><helix radius=\"3\""
        " pitch=\"1\" turns=\"100\"/></sweep>";
    for (const char* version : { "0.3", "0.4" }) {
        const auto r = eval_part(sweep + sweep, version);
        EXPECT_EQ(r.errors.size() + r.warnings.size(), 2u);
        EXPECT_TRUE(r.parts.at(0).mesh.vertices.empty());
    }
}

TEST(Errors, FollowTheVersionOfTheFileTheElementIsIn) {
    auto c = compile::compile_string(
        "version 0.4\nunits mm\n<def name=\"old\"><chamfer distance=\"1\""
        " angle=\"30\"><extrude height=\"10\"><rect width=\"10\" height=\"10\"/>"
        "</extrude></chamfer></def><part name=\"p\"><old/></part>");
    ASSERT_TRUE(c.ok());
    ASSERT_FALSE(c.document.source_files.empty());
    const auto strict = evaluate_flat(c.document);
    EXPECT_EQ(strict.errors.size(), 1u);
    EXPECT_TRUE(strict.parts.at(0).mesh.vertices.empty());

    // The def came from a file that declares 0.3: its mistakes stay
    // warnings and it keeps its solid, whatever the entry file declares.
    const SourceFileId entry = c.document.source_files.front().id;
    SourceFile library;
    library.id = entry + 1;
    library.path = "old.cadml";
    library.version = "0.3.0";
    c.document.source_files.push_back(library);
    for (auto& n : c.document.nodes) {
        if (n.type == NodeType::Chamfer) n.source.file = library.id;
    }
    const auto mixed = evaluate_flat(c.document);
    EXPECT_TRUE(mixed.ok());
    ASSERT_EQ(mixed.warnings.size(), 1u);
    EXPECT_NE(mixed.warnings[0].message.find("chamfer: `angle=\"30\"`"),
              std::string::npos);
    EXPECT_GT(volume(mixed.parts.at(0).mesh), 900);

    // And the other way round: a 0.4 file drawn by an older one.
    c.document.meta.version = "0.3.0";
    c.document.source_files.back().version = "0.4.0";
    EXPECT_EQ(evaluate_flat(c.document).errors.size(), 1u);
}

// ─── Mesh cache ─────────────────────────────────────────────────────

TEST(MeshCache, AHitHidesNoDiagnostic) {
    const auto c = compile::compile_string(
        "version 0.4\nunits mm\n<def name=\"d\"><fillet radius=\"6\"><extrude"
        " height=\"10\"><rect width=\"30\" height=\"20\"/></extrude></fillet></def>"
        "<part name=\"p\"><d/></part>");
    ASSERT_TRUE(c.ok());
    engine::FlatMeshCache cache;
    engine::EvalOptions options;
    options.cache = &cache;
    for (int call = 0; call < 2; ++call) {
        const auto r = evaluate_flat(c.document, options);
        EXPECT_EQ(r.errors.size(), 1u) << "call " << call;
    }
    EXPECT_EQ(cache.size(), 0u);
}

TEST(MeshCache, AnEditedDocumentIsBuiltAgain) {
    const auto top = [](const std::string& height, engine::FlatMeshCache& cache) {
        const auto c = compile::compile_string(
            "version 0.4\nunits mm\n<def name=\"d\"><extrude height=\"" + height +
            "\"><rect width=\"1\" height=\"1\"/></extrude></def>"
            "<part name=\"p\"><d/></part>");
        engine::EvalOptions options;
        options.cache = &cache;
        const auto r = evaluate_flat(c.document, options);
        return bounds(r.parts.at(0).mesh).second.z;
    };
    engine::FlatMeshCache cache;
    EXPECT_EQ(top("10", cache), 10);
    EXPECT_EQ(top("99", cache), 99);
    // The same document again is served from the cache.
    EXPECT_EQ(top("99", cache), 99);
    EXPECT_EQ(cache.hits(), 1u);
}

// ─── STL export ─────────────────────────────────────────────────────

TEST(StlExport, IsInMillimetresFrom04) {
    const auto width = [](const std::string& version,
                                   const std::string& units) {
        const auto c = compile::compile_string(
            "version " + version + "\nunits " + units + "\n<part name=\"p\">"
            "<extrude height=\"1\"><rect width=\"2\" height=\"1\"/></extrude>"
            "</part>");
        const auto r = evaluate_flat(c.document);
        std::ostringstream out;
        cadml::engine::write_stl_binary(r, out, "CADML",
                                        cadml::engine::stl_scale(c.document));
        const std::string stl = out.str();
        float widest = 0;
        for (std::size_t at = 84; at + 50 <= stl.size(); at += 50) {
            for (int corner = 1; corner <= 3; ++corner) {
                float x;
                std::memcpy(&x, stl.data() + at + 12 * corner, 4);
                widest = std::max(widest, x);
            }
        }
        return widest;
    };
    EXPECT_FLOAT_EQ(width("0.4", "in"), 50.8f);
    EXPECT_FLOAT_EQ(width("0.4", "m"), 2000.0f);
    EXPECT_FLOAT_EQ(width("0.4", "mm"), 2.0f);
    // Older documents are written in their own units, as before.
    EXPECT_FLOAT_EQ(width("0.3", "in"), 2.0f);
}

// Cuts that meet beyond a face used to leave some other shape in silence.
TEST(EdgeModifiers, ASizeThatRemovesAWholeFaceIsReported) {
    const auto box = [](const std::string& open, const std::string& close) {
        return open + "<extrude height=\"10\"><rect width=\"30\" height=\"20\"/>"
                      "</extrude>" + close;
    };
    const auto told = [](const std::vector<engine::FlatEvalError>& list) {
        return std::any_of(list.begin(), list.end(), [](const auto& e) {
            return e.message.find("is too large for this shape") != std::string::npos;
        });
    };
    for (const std::string kind : { "fillet radius", "chamfer distance" }) {
        const auto close = "</" + kind.substr(0, kind.find(' ')) + ">";
        const auto old = eval_part(box("<" + kind + "=\"6\">", close));
        EXPECT_TRUE(old.ok()) << kind;
        EXPECT_TRUE(told(old.warnings)) << kind;
        const auto now = eval_part(box("<" + kind + "=\"6\">", close), "0.4");
        EXPECT_TRUE(told(now.errors)) << kind;
        // Half the height leaves a line of the side faces, which is fine.
        const auto full = eval_part(box("<" + kind + "=\"5\">", close), "0.4");
        EXPECT_TRUE(full.ok()) << kind;
        EXPECT_FALSE(told(full.warnings)) << kind;
    }
}

// No vertex is outside the plane of any triangle.
bool convex(const FlatMesh& m) {
    for (std::size_t i = 0; i + 2 < m.indices.size(); i += 3) {
        const Vec3 a = m.vertices[m.indices[i]];
        const Vec3 n = (m.vertices[m.indices[i + 1]] - a)
                           .cross(m.vertices[m.indices[i + 2]] - a).normalized();
        for (const Vec3& v : m.vertices)
            if (n.dot(v - a) > 1e-6) return false;
    }
    return !m.indices.empty();
}

// A cutter as long as its edge left holes and loose slivers at corners
// that are not square.
TEST(EdgeModifiers, CornersOfAnyAngleStayWhole) {
    const std::string prism =
        "<extrude height=\"20\"><path d=\"M 0,0 L 30,0 0,30 Z\"/></extrude>";
    for (const std::string version : { "0.3", "0.4" }) {
        const auto round = eval_part("<fillet radius=\"2\">" + prism + "</fillet>", version);
        const auto flat = eval_part("<chamfer distance=\"2\">" + prism + "</chamfer>", version);
        for (const auto* r : { &round, &flat }) {
            ASSERT_TRUE(r->ok() && r->warnings.empty() && r->parts.size() == 1) << version;
            EXPECT_TRUE(closed(r->parts[0].mesh)) << version;
            EXPECT_TRUE(convex(r->parts[0].mesh)) << version;
            EXPECT_LT(volume(r->parts[0].mesh), 9000 - 100) << version;
            EXPECT_GT(volume(r->parts[0].mesh), 9000 - 600) << version;
        }
    }
}

// Each long cut fits the wide end of the top face and not the narrow one.
TEST(EdgeModifiers, ASizeTooLargeForPartOfAFaceIsReported) {
    const std::string wedge =
        "<extrude height=\"10\"><path d=\"M 0,0 L 40,-9 40,11 0,2 Z\"/></extrude>";
    for (const std::string kind : { "fillet radius", "chamfer distance" }) {
        const auto close = "</" + kind.substr(0, kind.find(' ')) + ">";
        const auto cut = [&](const std::string& size, const std::string& version) {
            return eval_part("<" + kind + "=\"" + size +
                             "\" select=\"edge:position.z=10\">" + wedge + close, version);
        };
        const auto now = cut("3", "0.4");
        ASSERT_EQ(now.errors.size(), 1u) << kind;
        EXPECT_NE(now.errors[0].message.find("is too large for this shape"),
                  std::string::npos) << now.errors[0].message;
        EXPECT_TRUE(now.parts.empty() || now.parts[0].mesh.indices.empty()) << kind;
        EXPECT_EQ(cut("3", "0.3").warnings.size(), 1u) << kind;
        EXPECT_TRUE(cut("0.9", "0.4").ok()) << kind;
        EXPECT_TRUE(cut("0.9", "0.4").warnings.empty()) << kind;
    }
}

TEST(EdgeModifiers, AFilletIsAsRoundAsARoundedRectFrom04) {
    const auto of = [](const std::string& body, const std::string& version) {
        const auto r = eval_part(body, version);
        return r.ok() && r.parts.size() == 1 ? volume(r.parts[0].mesh) : 0.0;
    };
    const std::string filleted =
        "<fillet radius=\"10\" select=\"edge:along=z\"><extrude height=\"10\">"
        "<rect width=\"30\" height=\"20\"/></extrude></fillet>";
    const std::string drawn =
        "<extrude height=\"10\"><rect width=\"30\" height=\"20\" rx=\"10\"/></extrude>";
    EXPECT_NEAR(of(filleted, "0.4"), of(drawn, "0.4"), 1e-6);
    EXPECT_NEAR(of(filleted, "0.4"), 6000 - (4 - 3.14159265358979) * 1000, 3);
    // Older documents keep four facets to a quarter turn.
    EXPECT_NEAR(of(filleted, "0.3"), 6000 - (4 - 8 * std::sin(0.39269908169872414)) * 1000, 1e-6);
}

TEST(EdgeModifiers, SeparatePiecesAreEachCutAlone) {
    const auto box = [](double x) {
        return moved(x, 0, 0, "<extrude height=\"10\"><rect width=\"10\" height=\"10\"/></extrude>");
    };
    const auto one = eval_part("<chamfer distance=\"1\">" + box(0) + "</chamfer>", "0.4");
    const auto two = eval_part("<chamfer distance=\"1\">" + box(0) + box(12) + "</chamfer>", "0.4");
    ASSERT_TRUE(one.ok() && two.ok());
    EXPECT_NEAR(volume(two.parts[0].mesh), 2 * volume(one.parts[0].mesh), 1e-6);
}
