// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org
//
// Profiles: the outlines of a <path>, and the mistakes in sizes and
// placements that used to give a wrong solid without a word.

#include <cadml/compile/bundler.hpp>
#include <cadml/constants.hpp>
#include <cadml/engine/flat_evaluator.hpp>

#include "flat_geometry.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace cadml;
using cadml::engine::evaluate_flat;
using cadml::engine::FlatEvalResult;
using cadml::engine::FlatMesh;
using cadml::engine::detail::tessellate_path;

namespace {

FlatEvalResult eval_part(const std::string& body,
                         const std::string& version = "0.3") {
    const auto c = compile::compile_string(
        "version " + version + "\nunits mm\n<part name=\"p\">" + body +
        "</part>");
    EXPECT_TRUE(c.ok()) << (c.errors.empty() ? "" : c.errors[0].message);
    return evaluate_flat(c.document);
}

double volume(const FlatMesh& m) {
    double six = 0;
    for (std::size_t i = 0; i + 2 < m.indices.size(); i += 3) {
        six += m.vertices[m.indices[i]].dot(
            m.vertices[m.indices[i + 1]].cross(m.vertices[m.indices[i + 2]]));
    }
    return six / 6;
}

double volume_of(const std::string& body) {
    const auto r = eval_part(body, "0.4");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    EXPECT_TRUE(r.warnings.empty()) << body;
    return r.parts.empty() ? 0 : volume(r.parts[0].mesh);
}

std::string extruded(const std::string& d) {
    return "<extrude height=\"1\"><path d=\"" + d + "\"/></extrude>";
}

// The mistake is a warning that names it in an older document, and an
// error from 0.4.
void expect_reported(const std::string& body, const std::string& text) {
    const auto old = eval_part(body);
    EXPECT_TRUE(old.ok()) << body;
    const auto names_it = [&](const engine::FlatEvalError& d) {
        return !d.advisory && d.message.find(text) != std::string::npos;
    };
    EXPECT_TRUE(std::any_of(old.warnings.begin(), old.warnings.end(), names_it))
        << body << "\n  wanted: " << text << "\n  got: "
        << (old.warnings.empty() ? "nothing" : old.warnings[0].message);
    const auto now = eval_part(body, "0.4");
    EXPECT_TRUE(std::any_of(now.errors.begin(), now.errors.end(), names_it))
        << body;
}

const std::string kSquare = "M 0 0 L 10 0 L 10 10 L 0 10 Z";

}  // namespace

// ─── Sub-paths ──────────────────────────────────────────────────────

TEST(Subpaths, AnOutlineInsideAnotherIsAHole) {
    EXPECT_NEAR(volume_of(extruded(kSquare + " M 3 3 L 7 3 L 7 7 L 3 7 Z")),
                84, 1e-9);
    // Drawn the other way round it is a hole all the same.
    EXPECT_NEAR(volume_of(extruded(kSquare + " M 3 3 L 3 7 L 7 7 L 7 3 Z")),
                84, 1e-9);
}

TEST(Subpaths, OutlinesSideBySideAreIslands) {
    const auto r = eval_part(extruded(kSquare + " M 20 0 l 10 0 0 10 -10 0 z"),
                             "0.4");
    ASSERT_TRUE(r.ok());
    const auto& m = r.parts.at(0).mesh;
    EXPECT_NEAR(volume(m), 200, 1e-9);
    double far = 0;
    for (const Vec3 v : m.vertices) far = std::max(far, v.x);
    EXPECT_NEAR(far, 30, 1e-9);
}

TEST(Subpaths, AnIslandInAHoleIsSolidAgain) {
    EXPECT_NEAR(volume_of(extruded(kSquare + " M 2 2 L 8 2 L 8 8 L 2 8 Z"
                                             " M 4 4 L 6 4 L 6 6 L 4 6 Z")),
                100 - 36 + 4, 1e-9);
}

TEST(Subpaths, ARevolvedProfileKeepsItsHole) {
    // A ring of 5..15 by 10 with a channel of 8..12 by 4 inside it. The
    // twelve sides make each circle a dodecagon of area 3 r^2.
    const double v = volume_of(
        "<revolve axis=\"z\" segments=\"12\"><path d=\"M 5 0 L 15 0 L 15 10"
        " L 5 10 Z M 8 3 L 12 3 L 12 7 L 8 7 Z\"/></revolve>");
    EXPECT_NEAR(v, 3 * (15 * 15 - 5 * 5) * 10 - 3 * (12 * 12 - 8 * 8) * 4, 1e-6);
}

TEST(Subpaths, SweepLoftAndShellTakeOneOutline) {
    const std::string two = "<path d=\"M 0 0 L 2 0 L 2 2 L 0 2 Z"
                            " M 5 0 L 7 0 L 7 2 L 5 2 Z\"/>";
    expect_reported("<sweep>" + two + "<helix radius=\"20\" pitch=\"5\""
                    " turns=\"1\"/></sweep>", "sweep: its <path> has 2 outlines");
    expect_reported("<loft><sketch>" + two + "</sketch><sketch origin=\"0 0 5\">" +
                    two + "</sketch></loft>", "sketch: its <path> has 2 outlines");
    expect_reported("<shell thickness=\"0.5\"><extrude height=\"5\">" + two +
                    "</extrude></shell>", "shell: its <path> has 2 outlines");
}

TEST(Subpaths, CrossingOutlinesAreReported) {
    expect_reported(extruded("M 0 0 L 10 10 L 10 0 L 0 10 Z"),
                    "path: an outline crosses itself");
    expect_reported(extruded(kSquare + " M 5 5 L 15 5 L 15 15 L 5 15 Z"),
                    "path: an outline crosses itself");
    // Outlines that share a corner or an edge only touch.
    EXPECT_NEAR(volume_of(extruded(kSquare + " M 10 10 L 20 10 L 20 20 L 10 20 Z")),
                200, 1e-9);
    EXPECT_NEAR(volume_of(extruded(kSquare + " M 10 0 L 20 0 L 20 10 L 10 10 Z")),
                200, 1e-9);
}

TEST(Subpaths, OutlinesThatCrossAtCornersAreReported) {
    for (const std::string& d : {
             // In and out through two corners of the square.
             kSquare + " M 5,5 L 10,0 15,5 10,10 Z",
             kSquare + " M 5,5 L 15,-5 15,15 Z",
             // Along an edge, then in on one side and out on the other.
             kSquare + " M 10,2 L 10,5 5,5 5,8 15,8 15,2 Z",
             // Through itself at one of its corners, and round twice.
             std::string("M 0,0 L 10,10 10,0 5,5 0,10 Z"),
             std::string("M 0,0 L 4,0 4,4 0,4 0,0 8,0 8,8 0,8 Z") }) {
        expect_reported(extruded(d), "path: an outline crosses itself");
        expect_reported(
            "<group transform=\"scale(0.001, 0.001, 1)\">" + extruded(d) +
            "</group>", "path: an outline crosses itself");
    }
}

TEST(Subpaths, TheSameOutlineTwiceIsReported) {
    const std::string text = "extrude: two outlines of its <path> are the same";
    expect_reported(extruded(kSquare + " " + kSquare), text);
    // From another corner and the other way round, with a hole in it.
    expect_reported(extruded(kSquare + " M 3 3 L 7 3 L 7 7 L 3 7 Z"
                             " M 10 10 L 10 0 L 0 0 L 0 10 Z"), text);
}

TEST(Subpaths, AnIslandInAHoleWithAlmostNoHeightIsAnEmptyPart) {
    const std::string d = kSquare + " M 2 2 L 8 2 L 8 8 L 2 8 Z"
                          " M 4 4 L 6 4 L 6 6 L 4 6 Z";
    for (const char* height : { "0.000000000001", "1e-13", "1e-300" }) {
        expect_reported("<extrude height=\"{" + std::string(height) + "}\"><path d=\"" + d +
                        "\"/></extrude>", "part `p` is empty");
    }
    // Beside a solid that is not flat, only that one is left.
    const std::string flat = "<extrude height=\"{1e-13}\"><path d=\"" + d +
                             "\"/></extrude>";
    const auto r = eval_part("<union><extrude height=\"2\"><rect width=\"3\""
                             " height=\"4\"/></extrude>" + flat + "</union>");
    ASSERT_EQ(r.parts.size(), 1u);
    EXPECT_NEAR(volume(r.parts[0].mesh), 24, 1e-6);
}

TEST(Subpaths, OutlinesMayTouchThemselvesAndEachOther) {
    const struct { std::string d; double area; } drawn[] = {
        // A hole joined to the outside by a seam drawn both ways.
        { "M 0,0 L 10,0 10,10 0,10 0,0 3,3 3,6 6,6 6,3 3,3 Z", 91 },
        // Two squares that meet at a corner, in one outline.
        { "M 0,0 L 5,0 5,5 10,5 10,10 5,10 5,5 0,5 Z", 50 },
        // A diamond in the square, corners on its edges, far from the origin.
        { "M 1000,1000 h 10 v 10 h -10 Z"
          " M 1005,1000 L 1010,1005 1005,1010 1000,1005 Z", 50 },
    };
    for (const auto& [d, area] : drawn) {
        const auto path = tessellate_path(d);
        EXPECT_FALSE(engine::detail::outlines_cross(path.outlines)) << d;
        const auto r = eval_part(extruded(d), "0.4");
        ASSERT_TRUE(r.ok()) << d;
        EXPECT_NEAR(volume(r.parts.at(0).mesh), area, 1e-6) << d;
    }
}

TEST(Subpaths, AnOutlineThatTouchesAnotherIsPlacedByAPointClearOfIt) {
    // A notch and a tab, 4 by 4, on each side of the square, started at
    // each of their corners: two of the four lie on the square's edge.
    const struct { const char* notch; const char* tab; } sides[] = {
        { "10,3 10,7 6,7 6,3",   "10,3 14,3 14,7 10,7" },    // right
        { "0,3 4,3 4,7 0,7",     "0,3 0,7 -4,7 -4,3" },      // left
        { "3,10 3,6 7,6 7,10",   "3,10 7,10 7,14 3,14" },    // top
        { "3,0 7,0 7,4 3,4",     "3,0 3,-4 7,-4 7,0" },      // bottom
    };
    for (const auto& side : sides) {
        for (const auto& [corners, want] : { std::pair{ side.notch, 84.0 },
                                             std::pair{ side.tab, 116.0 } }) {
            std::vector<std::string> points;
            std::istringstream in(corners);
            for (std::string point; in >> point;) points.push_back(point);
            for (std::size_t first = 0; first < points.size(); ++first) {
                std::string d = kSquare + " M";
                for (std::size_t i = 0; i < points.size(); ++i) {
                    d += " " + points[(first + i) % points.size()];
                }
                EXPECT_NEAR(volume_of(extruded(d + " Z")), want, 1e-9) << d;
            }
        }
    }
    // A hole in the corner shares two edges with the square.
    EXPECT_NEAR(volume_of(extruded(kSquare + " M 0,0 L 4,0 4,4 0,4 Z")), 84, 1e-9);
    EXPECT_NEAR(volume_of(extruded(kSquare + " M 4,4 L 0,4 0,0 4,0 Z")), 84, 1e-9);
}

// ─── Path data ──────────────────────────────────────────────────────

TEST(PathData, NumbersEndWhereSvgEndsThem) {
    // `.5.5` is 0.5 and 0.5; `1-2` is 1 and -2; `1e1` is 10.
    const auto p = tessellate_path("M0,0 L.5.5 L1-2 L1e1,0 Z");
    ASSERT_TRUE(p.error.empty()) << p.error;
    ASSERT_EQ(p.outlines.size(), 1u);
    const auto& pts = p.outlines[0].points;
    ASSERT_EQ(pts.size(), 4u);
    EXPECT_EQ(pts[1].x, 0.5);
    EXPECT_EQ(pts[1].y, 0.5);
    EXPECT_EQ(pts[2].x, 1);
    EXPECT_EQ(pts[2].y, -2);
    EXPECT_EQ(pts[3].x, 10);
}

TEST(PathData, WhatCannotBeReadIsNamed) {
    expect_reported(extruded("M0,0 L10,0 X10,10 L0,10 Z"),
                    "unknown command `X` at character 12");
    expect_reported(extruded("M0,0 L10,0 L10,10 L0"),
                    "command `L` needs 2 numbers, but the path ends");
    expect_reported(extruded("M0,0 L10,0 L10,10 L0,# Z"),
                    "has `#` at character 22 in place of number 2");
    expect_reported(extruded("L0,0 L10,0 L10,10 Z"),
                    "the path must start with M, not L");
    expect_reported(extruded("0,0 L10,0 L10,10 Z"),
                    "the path must start with M, not `0` at character 1");
    expect_reported(extruded(kSquare + " 5 5"), "numbers after Z need a command");
    expect_reported(extruded("M 0 0 A 5 5 0 2 0 10 0 Z"), "command `A` needs 7");
    expect_reported(extruded("M 0 0 L 5 5"), "`d` draws no outline");
}

TEST(PathData, TheStaleCommandListIsGone) {
    const auto r = eval_part(extruded("M0,0 L10,0 X"));
    for (const auto& w : r.warnings) {
        EXPECT_EQ(w.message.find("M / L / Z"), std::string::npos) << w.message;
    }
}

TEST(PathData, ADrawingCommandAfterZStartsWhereZReturned) {
    const auto p = tessellate_path("M 1 1 h 2 v 2 z l -3 0 0 -3 z");
    ASSERT_TRUE(p.error.empty()) << p.error;
    ASSERT_EQ(p.outlines.size(), 2u);
    EXPECT_EQ(p.outlines[1].points.front().x, 1);
    EXPECT_EQ(p.outlines[1].points.back().y, -2);
}

TEST(PathData, AMoveThatDrawsNothingIsNoOutline) {
    const auto p = tessellate_path("M 50 50 " + kSquare + " M 60 60 L 70 70");
    EXPECT_TRUE(p.error.empty());
    EXPECT_EQ(p.outlines.size(), 1u);
}

// ─── Sizes and counts ───────────────────────────────────────────────

TEST(Mistakes, SizesMustBePositive) {
    const std::string rect = "<rect width=\"2\" height=\"3\"/>";
    expect_reported("<extrude height=\"-10\">" + rect + "</extrude>",
                    "extrude: `height=\"-10\"` must be a number greater than 0");
    expect_reported("<extrude height=\"{2 - 2}\">" + rect + "</extrude>",
                    "extrude: `height=\"{2 - 2}\"` (0) must be");
    expect_reported("<extrude height=\"1\"><rect width=\"-20\" height=\"10\"/>"
                    "</extrude>", "rect: `width=\"-20\"` must be");
    expect_reported("<extrude height=\"1\"><rect width=\"20\" height=\"0\"/>"
                    "</extrude>", "rect: `height=\"0\"` must be");
    expect_reported("<extrude height=\"1\"><circle r=\"0\"/></extrude>",
                    "circle: `r=\"0\"` must be");
    expect_reported("<extrude height=\"1\"><rect width=\"20\" height=\"10\""
                    " rx=\"-3\"/></extrude>", "rect: `rx=\"-3\"` must be");
}

TEST(Mistakes, SegmentsMustBeAWholeNumberInRange) {
    const auto circle = [](const std::string& segments) {
        return "<extrude height=\"1\"><circle r=\"5\" segments=\"" + segments +
               "\"/></extrude>";
    };
    for (const std::string bad : { "2", "-6", "0", "6.7" }) {
        expect_reported(circle(bad), "circle: `segments=\"" + bad +
                        "\"` must be a whole number from 3 to 4096");
    }
    expect_reported("<revolve axis=\"z\" segments=\"2\"><rect width=\"2\""
                    " height=\"3\"/></revolve>", "revolve: `segments=\"2\"`");
    // Whole numbers in range say nothing.
    EXPECT_NEAR(volume_of(circle("4")), 50, 1e-9);
}

TEST(Mistakes, OneProfileToAnElement) {
    const std::string two = "<rect width=\"2\" height=\"3\"/>"
                            "<rect x=\"5\" width=\"2\" height=\"3\"/>";
    expect_reported("<extrude height=\"1\">" + two + "</extrude>",
                    "extrude: has 2 profiles and builds only the first");
    expect_reported("<revolve axis=\"z\">" + two + "</revolve>",
                    "revolve: has 2 profiles");
    expect_reported("<sweep>" + two + "<helix radius=\"20\" pitch=\"5\""
                    " turns=\"1\"/></sweep>", "sweep: has 2 profiles");
}

// ─── Revolve and sweep ──────────────────────────────────────────────

TEST(Mistakes, ARevolvedProfileStaysOnOneSideOfTheAxis) {
    expect_reported("<revolve axis=\"z\"><rect x=\"-3\" width=\"6\""
                    " height=\"10\"/></revolve>",
                    "revolve: the profile crosses the axis (it reaches from -3"
                    " to 3)");
    // About x the distance from the axis is the profile's y.
    expect_reported("<revolve axis=\"x\"><rect y=\"-3\" width=\"6\""
                    " height=\"10\"/></revolve>", "crosses the axis");
    // Touching the axis, on either side of it, is a solid of revolution.
    EXPECT_GT(volume_of("<revolve axis=\"z\"><rect width=\"6\" height=\"10\"/>"
                        "</revolve>"), 0);
    EXPECT_GT(volume_of("<revolve axis=\"z\"><rect x=\"-6\" width=\"6\""
                        " height=\"10\"/></revolve>"), 0);
}

TEST(Mistakes, ARevolveOfNoAngle) {
    expect_reported("<revolve axis=\"z\" angle=\"0\"><rect x=\"5\" width=\"2\""
                    " height=\"10\"/></revolve>",
                    "revolve: `angle=\"0\"` sweeps nothing");
    EXPECT_TRUE(eval_part("<revolve axis=\"z\" angle=\"0\"><rect x=\"5\""
                          " width=\"2\" height=\"10\"/></revolve>")
                    .parts.at(0).mesh.vertices.empty());
}

TEST(Mistakes, ASweepThatRunsIntoItself) {
    const auto sweep = [](const std::string& rect, const std::string& helix) {
        return "<sweep><rect " + rect + "/><helix " + helix + "/></sweep>";
    };
    expect_reported(sweep("x=\"-1\" y=\"-3\" width=\"2\" height=\"6\"",
                          "radius=\"10\" pitch=\"5\" turns=\"3\""),
                    "sweep: the profile is 6 tall but `pitch=\"5\"` is less");
    expect_reported(sweep("x=\"-1\" y=\"-1\" width=\"2\" height=\"2\"",
                          "radius=\"10\" pitch=\"5\" turns=\"3\" taper=\"-6\""),
                    "sweep: the profile passes through the helix axis");
    // As tall as the pitch, each turn lies flat on the next.
    expect_reported(sweep("x=\"-1\" y=\"0\" width=\"2\" height=\"5\"",
                          "radius=\"10\" pitch=\"5\" turns=\"3\""),
                    "sweep: the profile is as tall as `pitch=\"5\"`");
    expect_reported(sweep("x=\"-1\" y=\"0\" width=\"2\" height=\"5\"",
                          "radius=\"10\" pitch=\"-5\" turns=\"3\" taper=\"1\""),
                    "sweep: the profile is as tall as `pitch=\"-5\"`");
    // A thread whose turns meet along a line is one solid; a short sweep
    // has no next turn; and a taper wider than the profile moves each turn
    // clear of the last.
    for (const auto& ok : {
             std::string("<sweep><path d=\"M 0,0 L 2,2.5 0,5 Z\"/><helix"
                         " radius=\"10\" pitch=\"5\" turns=\"3\"/></sweep>"),
             sweep("x=\"-1\" y=\"0\" width=\"2\" height=\"5\"",
                   "radius=\"10\" pitch=\"5\" turns=\"3\" taper=\"2.5\""),
             sweep("x=\"-1\" y=\"-3\" width=\"2\" height=\"6\"",
                   "radius=\"10\" pitch=\"5\" turns=\"0.9\""),
             sweep("x=\"-1\" y=\"-3\" width=\"2\" height=\"6\"",
                   "radius=\"10\" pitch=\"5\" turns=\"3\" taper=\"2.5\"") }) {
        const auto r = eval_part(ok, "0.4");
        EXPECT_TRUE(r.ok() && r.warnings.empty()) << ok;
    }
}

// ─── Transforms ─────────────────────────────────────────────────────

TEST(Mistakes, TransformsThatDoNothingOrFlatten) {
    const auto placed = [](const std::string& transform) {
        return "<group transform=\"" + transform + "\"><extrude height=\"10\">"
               "<rect width=\"10\" height=\"10\"/></extrude></group>";
    };
    expect_reported(placed("rotate(90, 0, 0, 0)"),
                    "`rotate(90, 0, 0, 0)` has no axis to turn about");
    expect_reported(placed("mirror(0, 0, 0)"),
                    "`mirror(0, 0, 0)` has no plane to mirror in");
    expect_reported(placed("scale(1, 0, 1)"),
                    "`scale(1, 0, 1)` flattens the solid");
    EXPECT_NEAR(volume_of(placed("scale(-1, 2, 1) mirror(0, 0, 2)"
                                 " rotate(0, 1, 0, 0)")), 2000, 1e-9);
}

// ─── Loft ───────────────────────────────────────────────────────────

TEST(Mistakes, ALoftThatFoldsOrHasNoHeight) {
    const auto section = [](const std::string& z) {
        return "<sketch origin=\"0 0 " + z + "\"><rect x=\"-5\" y=\"-5\""
               " width=\"10\" height=\"10\"/></sketch>";
    };
    expect_reported("<loft>" + section("0") + section("10") + section("5") +
                    "</loft>", "loft: sections 2 and 3 go back");
    expect_reported("<loft>" + section("0") + section("0") + "</loft>",
                    "loft: sections 1 and 2 lie in one plane");
    EXPECT_NEAR(volume_of("<loft>" + section("0") + section("5") +
                          section("10") + "</loft>"), 1000, 1e-9);
    // Listed from the top down is still in order.
    EXPECT_NEAR(volume_of("<loft>" + section("10") + section("5") +
                          section("0") + "</loft>"), 1000, 1e-9);
}

// ─── Modifiers ──────────────────────────────────────────────────────

TEST(Mistakes, AChamferAngleIsNotUsed) {
    const auto chamfer = [](const std::string& angle) {
        return "<chamfer distance=\"2\"" + angle + " select=\"edge:along=z\">"
               "<extrude height=\"10\"><rect width=\"30\" height=\"20\"/>"
               "</extrude></chamfer>";
    };
    expect_reported(chamfer(" angle=\"30\""),
                    "chamfer: `angle=\"30\"` is not supported");
    EXPECT_NEAR(volume_of(chamfer(" angle=\"45\"")), 5920, 1e-6);
    EXPECT_NEAR(volume_of(chamfer("")), 5920, 1e-6);
}

TEST(Mistakes, ACutOfNinetyDegreesOrMore) {
    const auto cut = [](const std::string& attrs) {
        return "<cut face=\"end\" " + attrs + "><extrude height=\"100\">"
               "<rect x=\"-5\" y=\"-10\" width=\"10\" height=\"20\"/></extrude>"
               "</cut>";
    };
    expect_reported(cut("type=\"miter\" angle=\"90\""),
                    "cut: `angle=\"90\"` must be between -90 and 90");
    expect_reported(cut("type=\"bevel\" angle=\"-120\""), "cut: `angle=\"-120\"`");
    expect_reported(cut("type=\"compound\" miter=\"10\" bevel=\"95\""),
                    "cut: `bevel=\"95\"`");
    // The stock is left whole.
    EXPECT_NEAR(volume(eval_part(cut("type=\"miter\" angle=\"90\""))
                           .parts.at(0).mesh), 20000, 1e-6);
    EXPECT_NEAR(volume_of(cut("type=\"miter\" angle=\"45\"")), 19000, 1e-6);
}

TEST(Mistakes, ACutThatComesOutOfTheFarEnd) {
    const auto cut = [](const std::string& attrs) {
        return "<cut face=\"end\" " + attrs + "><extrude height=\"100\">"
               "<rect width=\"10\" height=\"10\"/></extrude></cut>";
    };
    // A steep cut that fits is a wedge of 10 by 10 tan(75) off the end.
    const double wedge = 0.5 * 10 * 10 * std::tan(75 * kPi / 180) * 10;
    EXPECT_NEAR(volume_of(cut("type=\"miter\" angle=\"75\"")), 10000 - wedge,
                1e-6);
    EXPECT_NEAR(volume_of(cut("type=\"bevel\" angle=\"-75\"")), 10000 - wedge,
                1e-6);
    expect_reported(cut("type=\"miter\" angle=\"89\""),
                    "cut: at `angle=\"89\"` the cut runs 572.9 along the stock,"
                    " which is only 100 long");
    expect_reported(cut("type=\"compound\" miter=\"10\" bevel=\"85\""),
                    "cut: at `bevel=\"85\"` the cut runs");
}

TEST(Mistakes, AnOutlineLeftOpen) {
    expect_reported(extruded("M 0 0 L 10 0 L 10 10 L 0 10"),
                    "path: an outline does not end with Z");
    expect_reported(extruded("M 0 0 L 10 0 L 10 10 M 20 0 L 30 0 L 30 10 Z"),
                    "path: an outline does not end with Z");
    // It is closed as before in an older file, and as SVG does in <svg>.
    EXPECT_NEAR(volume(eval_part(extruded("M 0 0 L 10 0 L 10 10 L 0 10"))
                           .parts.at(0).mesh), 100, 1e-9);
    const auto pasted = eval_part(
        "<svg>" + extruded("M 0 0 L 0 10 L 10 10 L 10 0") + "</svg>", "0.4");
    EXPECT_TRUE(pasted.ok() && pasted.warnings.empty());
    // A move that draws nothing leaves nothing open.
    EXPECT_NEAR(volume_of(extruded(kSquare + " M 20 20")), 100, 1e-9);
}

TEST(Mistakes, ARevolveOfMoreThanAFullTurn) {
    const auto ring = [](const std::string& angle) {
        return "<revolve axis=\"z\" angle=\"" + angle + "\" segments=\"12\">"
               "<rect x=\"5\" width=\"5\" height=\"1\"/></revolve>";
    };
    expect_reported(ring("400"), "revolve: `angle=\"400\"` is more than a full"
                                 " turn");
    expect_reported(ring("-720"), "revolve: `angle=\"-720\"`");
    EXPECT_GT(volume_of(ring("360")), 0);
    EXPECT_GT(volume_of(ring("-360")), 0);
}

TEST(Mistakes, AHelixOutsideASweep) {
    expect_reported("<helix radius=\"10\" pitch=\"5\" turns=\"2\"/>",
                    "helix: draws nothing by itself; it is the path of a <sweep>");
}

TEST(Mistakes, AHullOfFlatShapes) {
    // The kernel read freed memory when every point lay in one plane.
    for (const std::string flat : {
             "<extrude height=\"1e-7\"><rect width=\"7.5\" height=\"5\"/></extrude>",
             "<extrude height=\"1\"><rect width=\"7.5\" height=\"1e-7\"/></extrude>",
             "<group transform=\"scale(1, 1, 1e-9)\"><extrude height=\"1\">"
             "<circle r=\"3\"/></extrude></group>" }) {
        expect_reported("<hull>" + flat + "</hull>",
                        "hull: the shapes in it are flat");
        expect_reported("<hull>" + flat + flat + "</hull>",
                        "hull: the shapes in it are flat");
    }
    EXPECT_NEAR(volume_of("<hull><extrude height=\"0.01\"><rect width=\"7.5\""
                          " height=\"5\"/></extrude></hull>"), 0.375, 1e-9);
}

TEST(Shell, WallsAreExactAtAnySize) {
    const auto tray = [](const std::string& units, double w, double d,
                         double h, double t) {
        std::ostringstream body;
        body.precision(17);
        body << "version 0.4\nunits " << units << "\n<part name=\"p\">"
             << "<shell thickness=\"" << t << "\" open=\"end\"><extrude height=\""
             << h << "\"><rect x=\"0.004\" width=\"" << w << "\" height=\"" << d
             << "\"/></extrude></shell></part>";
        const auto c = compile::compile_string(body.str());
        const auto r = evaluate_flat(c.document);
        EXPECT_TRUE(r.ok() && r.warnings.empty()) << body.str();
        const double want = w * d * h - (w - 2 * t) * (d - 2 * t) * (h - t);
        EXPECT_NEAR(volume(r.parts.at(0).mesh) / want, 1, 1e-6) << body.str();
    };
    tray("m", 0.03, 0.02, 0.01, 0.002);      // the walls used to vanish
    tray("in", 2, 1, 0.5, 0.0625);           // and a sixteenth was 0.06
    tray("mm", 30.003, 20, 10, 1.2345);
    tray("mm", 3e7, 2e7, 1e7, 2e6);
    // A closed shell with a thin wall is one piece with an inside.
    EXPECT_NEAR(volume_of("<shell thickness=\"0.001\"><extrude height=\"10\">"
                          "<rect width=\"30\" height=\"20\"/></extrude></shell>"),
                6000 - 29.998 * 19.998 * 9.998, 1e-4);
}

TEST(Shell, AWallAsThickAsTheHollowIsDeep) {
    const auto shell = [](const std::string& attrs) {
        return "<shell " + attrs + "><extrude height=\"10\"><rect width=\"30\""
               " height=\"30\"/></extrude></shell>";
    };
    expect_reported(shell("thickness=\"10\" open=\"end\""),
                    "too large for the height");
    expect_reported(shell("thickness=\"10\" open=\"start\""),
                    "too large for the height");
    expect_reported(shell("thickness=\"5\""), "too large for the height");
    EXPECT_NEAR(volume_of(shell("thickness=\"9\" open=\"end\"")),
                9000 - 12 * 12 * 1, 1e-3);
    // Open at both ends it is a tube, however thick.
    EXPECT_NEAR(volume_of(shell("thickness=\"10\" open=\"start end\"")),
                9000 - 10 * 10 * 10, 1e-3);
}

TEST(Units, SmallNumbersAreNotMerged) {
    const auto metres = [](const std::string& body) {
        const auto c = compile::compile_string(
            "version 0.4\nunits m\n<part name=\"p\">" + body + "</part>");
        const auto r = evaluate_flat(c.document);
        EXPECT_TRUE(r.ok() && r.warnings.empty()) << body;
        return r.parts.empty() ? 0 : volume(r.parts[0].mesh) * 1e9;   // mm^3
    };
    const auto extruded_by = [](const std::string& height, const std::string& d) {
        return "<extrude height=\"" + height + "\"><path d=\"" + d + "\"/></extrude>";
    };
    // A 10 mm cube with a 0.3 mm step in a corner.
    EXPECT_NEAR(metres(extruded_by("0.01", "M 0,0 L 0.01,0 0.01,0.01 0.0003,0.01"
                                           " 0.0003,0.0097 0,0.0097 Z")),
                1000 - 0.3 * 0.3 * 10, 1e-6);
    // A 1 mm plate with a 0.4 mm square hole.
    EXPECT_NEAR(metres(extruded_by("0.001", "M 0,0 L 0.01,0 0.01,0.01 0,0.01 Z"
                                            " M 0.004,0.004 L 0.0044,0.004"
                                            " 0.0044,0.0044 0.004,0.0044 Z")),
                100 - 0.16, 1e-6);
    // A 10 by 0.4 mm strip.
    EXPECT_NEAR(metres(extruded_by("0.01", "M 0,0 L 0.01,0 0.01,0.0004 0,0.0004 Z")),
                40, 1e-6);
    // A circle of 0.4 mm radius from two arcs is as round as a <circle>.
    EXPECT_NEAR(metres(extruded_by("0.001", "M -0.0004,0 A 0.0004 0.0004 0 0 1"
                                            " 0.0004,0 A 0.0004 0.0004 0 0 1"
                                            " -0.0004,0 Z")),
                metres("<extrude height=\"0.001\"><circle r=\"0.0004\"/></extrude>"),
                1e-6);
}

TEST(Loft, ASectionDrawnClockwiseDoesNotTwist) {
    const auto loft = [](const std::string& second) {
        return "<loft><sketch><path d=\"M 0,0 L 10,0 10,10 0,10 Z\"/></sketch>"
               "<sketch origin=\"0 0 10\"><path d=\"" + second + "\"/></sketch>"
               "</loft>";
    };
    EXPECT_NEAR(volume_of(loft("M 0,0 L 10,0 10,10 0,10 Z")), 1000, 1e-9);
    EXPECT_NEAR(volume_of(loft("M 0,0 L 0,10 10,10 10,0 Z")), 1000, 1e-9);
}

TEST(Shell, StandsWhereItsExtrudeDoes) {
    const auto r = eval_part(
        "<shell thickness=\"1\" open=\"end\"><extrude height=\"10\""
        " symmetric=\"true\"><rect width=\"20\" height=\"10\"/></extrude>"
        "</shell>", "0.4");
    ASSERT_TRUE(r.ok());
    const auto& m = r.parts.at(0).mesh;
    EXPECT_NEAR(volume(m), 2000 - 18 * 8 * 9, 1e-6);
    double lo = 1e9, hi = -1e9;
    for (const Vec3 v : m.vertices) {
        lo = std::min(lo, v.z);
        hi = std::max(hi, v.z);
    }
    EXPECT_NEAR(lo, -5, 1e-9);
    EXPECT_NEAR(hi, 5, 1e-9);
}

TEST(Shell, ItsOpenCapIsFoundWhereItStands) {
    const auto shell = [](const std::string& open) {
        return "<shell thickness=\"1\" open=\"" + open + "\"><extrude"
               " height=\"10\" symmetric=\"true\"><rect width=\"20\""
               " height=\"10\"/></extrude></shell>";
    };
    for (const char* z : { "-5", "5" }) {
        EXPECT_NEAR(volume_of(shell(std::string("face:position.z=") + z)),
                    2000 - 18 * 8 * 9, 1e-6) << z;
    }
    expect_reported(shell("face:position.z=0"),
                    "matched no cap face; the caps are at z=-5 and z=5");
}
