// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/engine/flat_check.hpp>

#include <cadml/compile/bundler.hpp>

#include <gtest/gtest.h>

#include <string>
#include <vector>

using cadml::compile::compile_in_memory;
using cadml::compile::InMemoryFile;
using cadml::engine::check_interference;
using cadml::engine::evaluate_flat;
using cadml::engine::FlatEvalResult;
using cadml::engine::InterferenceOptions;
using cadml::engine::split_assemblies;

namespace {

// A plate with a hole of radius 1 and a bolt of radius `r` standing in it.
std::vector<InMemoryFile> rig(const std::string& bolt_r,
                              const std::string& assembly) {
    return {
        { "plate.cadml",
          "version 0.3\n<part name=\"plate\"><difference>"
          "<extrude height=\"3\"><rect x=\"-10\" y=\"-10\" width=\"20\" height=\"20\"/></extrude>"
          "<group transform=\"translate(0,0,-1)\">"
          "<extrude height=\"5\"><circle r=\"1\"/></extrude></group></difference>"
          "<port name=\"top\" position=\"0 0 3\" normal=\"+z\" up=\"+x\"/>"
          "</part>" },
        { "bolt.cadml",
          "version 0.3\n<part name=\"bolt\">"
          "<group transform=\"translate(0,0,-2)\">"
          "<extrude height=\"5\"><circle r=\"" + bolt_r + "\"/></extrude></group>"
          "<port name=\"head\" position=\"0 0 3\" normal=\"-z\" up=\"+x\"/>"
          "</part>" },
        { "rig.cadml",
          "version 0.3\nimport \"plate.cadml\"\nimport \"bolt.cadml\"\n"
          "<assembly name=\"rig\">" + assembly + "</assembly>" },
    };
}

std::vector<cadml::engine::GapReport> check_min_gap(
    const FlatEvalResult& bodies, double min_gap,
    std::vector<std::pair<std::string, std::string>> allow = {}) {
    InterferenceOptions opts;
    opts.min_gap = min_gap;
    opts.allow_pairs = std::move(allow);
    return check_interference(bodies, opts).gaps;
}

struct Checked {
    cadml::Document                    doc;
    FlatEvalResult                     bodies;
    cadml::engine::InterferenceResult  interference;
};

Checked check(const std::vector<InMemoryFile>& files) {
    Checked c;
    auto cr = compile_in_memory(files, "rig.cadml");
    EXPECT_TRUE(cr.ok()) << (cr.errors.empty() ? "" : cr.errors[0].message);
    const auto er = evaluate_flat(cr.document);
    EXPECT_TRUE(er.ok()) << (er.errors.empty() ? "" : er.errors[0].message);
    c.bodies = split_assemblies(cr.document, er);
    EXPECT_TRUE(c.bodies.ok());
    InterferenceOptions opts;
    opts.allow_pairs = cr.document.meta.allow_interference_pairs;
    c.interference = check_interference(c.bodies, opts);
    c.doc = std::move(cr.document);
    return c;
}

const char* const kMated =
    "<plate id=\"pl\"/><bolt id=\"bo\"/>"
    "<connect a=\"bo.head\" b=\"pl.top\"/>";

}  // namespace

TEST(AssemblyCheck, InstancesBecomeBodiesNamedByTheirIds) {
    const auto c = check(rig("1.5", kMated));
    ASSERT_EQ(c.bodies.parts.size(), 2u);
    EXPECT_EQ(c.bodies.parts[0].name, "pl");
    EXPECT_EQ(c.bodies.parts[1].name, "bo");
    EXPECT_FALSE(c.bodies.parts[0].mesh.indices.empty());
    EXPECT_FALSE(c.bodies.parts[1].mesh.indices.empty());
}

TEST(AssemblyCheck, ClashBetweenInstancesIsReportedWithItsPlace) {
    // The bolt is 0.5 wider than the hole all round, through 3 of plate.
    const auto c = check(rig("1.5", kMated));
    ASSERT_TRUE(c.interference.ok());
    ASSERT_EQ(c.interference.reports.size(), 1u);
    const auto& r = c.interference.reports[0];
    EXPECT_EQ(r.part_a, "pl");
    EXPECT_EQ(r.part_b, "bo");
    EXPECT_NEAR(r.volume, 3.14159 * (1.5 * 1.5 - 1) * 3, 0.2);
    // A circle is a polygon, so the box falls a little short of the radius.
    EXPECT_NEAR(r.bbox_min[0], -1.5, 0.02);
    EXPECT_NEAR(r.bbox_max[0],  1.5, 0.02);
    EXPECT_NEAR(r.bbox_min[2],  0.0, 1e-6);
    EXPECT_NEAR(r.bbox_max[2],  3.0, 1e-6);
}

TEST(AssemblyCheck, InstancesInsideGroupsAndPatternsKeepTheirNames) {
    const auto r = compile_in_memory({ { "a.cadml",
        "version 0.4\n<def name=\"cube\"><extrude height=\"1\">"
        "<rect width=\"1\" height=\"1\"/></extrude></def>"
        "<assembly name=\"s\"><cube id=\"a\"/>"
        "<group transform=\"translate(0.5,0,0)\"><group transform=\"translate(0,0,0)\">"
        "<cube id=\"b\"/></group></group>"
        "<pattern type=\"linear\" count=\"2\" spacing=\"5\" axis=\"0 1 0\">"
        "<cube/></pattern></assembly>" } }, "a.cadml");
    ASSERT_TRUE(r.ok()) << r.errors[0].message;
    const auto bodies = split_assemblies(r.document, evaluate_flat(r.document));
    ASSERT_EQ(bodies.parts.size(), 4u);
    EXPECT_EQ(bodies.parts[0].name, "a");
    EXPECT_EQ(bodies.parts[1].name, "b");
    EXPECT_EQ(bodies.parts[2].name, "cube");
    EXPECT_EQ(bodies.parts[3].name, "cube#2");
}

TEST(AssemblyCheck, InstancesThatOnlyTouchAreClean) {
    // A bolt of the hole's own radius: the surfaces coincide.
    const auto c = check(rig("1", kMated));
    EXPECT_TRUE(c.interference.clean());
}

TEST(InterferenceCheck, RoundingSliverBetweenTouchingFacesIsClean) {
    // A peg lying on a plate, placed by a rotation whose axis is not
    // exact: the intersection is a film some 1e-15 mm^3 thick.
    auto cr = cadml::compile::compile_string(
        "version 0.3\n"
        "<part name=\"plate\"><extrude height=\"2\">"
        "<rect x=\"-20\" y=\"-20\" width=\"40\" height=\"40\"/></extrude></part>"
        "<part name=\"peg\"><group transform=\"translate(0, 0, 2)"
        " rotate(180, 0.707106781187, 0, 0.707106781187) rotate(90, 0, 1, 0)\">"
        "<extrude height=\"10\"><circle r=\"3\"/></extrude></group></part>");
    ASSERT_TRUE(cr.ok());
    const auto er = evaluate_flat(cr.document);
    EXPECT_TRUE(check_interference(er).clean());
    const auto gaps = check_min_gap(er, 0.2);
    ASSERT_EQ(gaps.size(), 1u);
    EXPECT_NEAR(gaps[0].distance, 0.0, 1e-9);
}

TEST(AssemblyCheck, AllowInterferenceCoversThatPairOfInstancesOnly) {
    // A second bolt in the same place is not excused by the first one's
    // connect: it still clashes with the plate and with the first bolt.
    const auto c = check(rig("1.5",
        "<plate id=\"pl\"/><bolt id=\"bo\"/><bolt id=\"spare\"/>"
        "<connect a=\"bo.head\" b=\"pl.top\" allow-interference=\"true\"/>"
        "<connect a=\"spare.head\" b=\"pl.top\"/>"));
    ASSERT_EQ(c.interference.reports.size(), 2u);
    EXPECT_EQ(c.interference.reports[0].part_a, "pl");
    EXPECT_EQ(c.interference.reports[0].part_b, "spare");
    EXPECT_EQ(c.interference.reports[1].part_a, "bo");
    EXPECT_EQ(c.interference.reports[1].part_b, "spare");

    const auto allowed = check(rig("1.5",
        "<plate id=\"pl\"/><bolt id=\"bo\"/>"
        "<connect a=\"bo.head\" b=\"pl.top\" allow-interference=\"true\"/>"));
    EXPECT_TRUE(allowed.interference.clean());
}

TEST(AssemblyCheck, GroupsOfAnOrdinaryPartAreNotSplit) {
    // Overlapping shapes inside one part are simply that part.
    auto cr = cadml::compile::compile_string(
        "version 0.3\n<part name=\"p\">"
        "<group id=\"a\"><extrude height=\"5\">"
        "<rect x=\"0\" y=\"0\" width=\"5\" height=\"5\"/></extrude></group>"
        "<group id=\"b\"><extrude height=\"5\">"
        "<rect x=\"3\" y=\"0\" width=\"5\" height=\"5\"/></extrude></group>"
        "</part>");
    ASSERT_TRUE(cr.ok());
    const auto er = evaluate_flat(cr.document);
    const auto bodies = split_assemblies(cr.document, er);
    ASSERT_EQ(bodies.parts.size(), 1u);
    EXPECT_EQ(bodies.parts[0].name, "p");
    EXPECT_TRUE(check_interference(bodies).clean());
}

TEST(InterferenceCheck, OpenMeshIsAnErrorNotAPass) {
    FlatEvalResult er;
    auto cr = cadml::compile::compile_string(
        "version 0.3\n"
        "<part name=\"a\"><extrude height=\"5\">"
        "<rect x=\"0\" y=\"0\" width=\"5\" height=\"5\"/></extrude></part>"
        "<part name=\"b\"><extrude height=\"5\">"
        "<rect x=\"3\" y=\"0\" width=\"5\" height=\"5\"/></extrude></part>");
    ASSERT_TRUE(cr.ok());
    er = evaluate_flat(cr.document);
    ASSERT_EQ(er.parts.size(), 2u);
    er.parts[1].mesh.indices.resize(er.parts[1].mesh.indices.size() - 3);
    const auto r = check_interference(er);
    EXPECT_FALSE(r.ok());
    ASSERT_EQ(r.errors.size(), 1u);
    EXPECT_NE(r.errors[0].message.find("`b`"), std::string::npos);
}

// ── Minimum gap ──────────────────────────────────────────────────────

namespace {

// Two 5 mm cubes, the second `x` along from the first.
FlatEvalResult two_cubes(const std::string& x) {
    auto cr = cadml::compile::compile_string(
        "version 0.3\n"
        "<part name=\"a\"><extrude height=\"5\">"
        "<rect x=\"0\" y=\"0\" width=\"5\" height=\"5\"/></extrude></part>"
        "<part name=\"b\"><extrude height=\"5\">"
        "<rect x=\"" + x + "\" y=\"1\" width=\"5\" height=\"5\"/></extrude></part>");
    EXPECT_TRUE(cr.ok());
    return evaluate_flat(cr.document);
}

}  // namespace

TEST(MinGap, ReportsTheDistanceAndThePlace) {
    const auto gaps = check_min_gap(two_cubes("5.05"), 0.2);
    ASSERT_EQ(gaps.size(), 1u);
    EXPECT_EQ(gaps[0].part_a, "a");
    EXPECT_EQ(gaps[0].part_b, "b");
    EXPECT_NEAR(gaps[0].distance, 0.05, 1e-9);
    EXPECT_NEAR(gaps[0].at[0], 5.025, 1e-9);
    EXPECT_GE(gaps[0].at[1], 1.0);
    EXPECT_LE(gaps[0].at[1], 5.0);
}

TEST(MinGap, WideEnoughGapIsClean) {
    EXPECT_TRUE(check_min_gap(two_cubes("5.3"), 0.2).empty());
    EXPECT_TRUE(check_min_gap(two_cubes("5.2"), 0.2).empty());
    // As wide as asked for, but for the rounding of 5.1 - 5.
    EXPECT_TRUE(check_min_gap(two_cubes("5.1"), 0.1).empty());
    EXPECT_FALSE(check_min_gap(two_cubes("5.0999"), 0.1).empty());
}

TEST(MinGap, TouchingIsZeroAndOverlapIsLeftToInterference) {
    const auto touching = check_min_gap(two_cubes("5"), 0.2);
    ASSERT_EQ(touching.size(), 1u);
    EXPECT_EQ(touching[0].distance, 0.0);

    EXPECT_TRUE(check_min_gap(two_cubes("4"), 0.2).empty());
    EXPECT_EQ(check_interference(two_cubes("4")).reports.size(), 1u);
}

TEST(MinGap, AllowedPairsAreSkipped) {
    EXPECT_TRUE(check_min_gap(two_cubes("5.05"), 0.2, {{ "b", "a" }}).empty());
}

TEST(MinGap, WorksBetweenTheInstancesOfAnAssembly) {
    // A bolt 0.1 narrower than its hole all round.
    const auto c = check(rig("0.9", kMated));
    EXPECT_TRUE(c.interference.clean());
    const auto gaps = check_min_gap(c.bodies, 0.2);
    ASSERT_EQ(gaps.size(), 1u);
    EXPECT_EQ(gaps[0].part_a, "pl");
    EXPECT_EQ(gaps[0].part_b, "bo");
    EXPECT_NEAR(gaps[0].distance, 0.1, 0.01);
    EXPECT_TRUE(check_min_gap(c.bodies, 0.05).empty());
}

// ── Limits ───────────────────────────────────────────────────────────

namespace {

// `n` unit cubes, `step` apart along x.
FlatEvalResult row_of_cubes(int n, double step) {
    std::string src = "version 0.4\n";
    for (int i = 0; i < n; ++i) {
        src += "<part name=\"p" + std::to_string(i) + "\"><extrude height=\"1\">"
               "<rect x=\"" + std::to_string(i * step) + "\" y=\"0\""
               " width=\"1\" height=\"1\"/></extrude></part>";
    }
    auto cr = cadml::compile::compile_string(src);
    EXPECT_TRUE(cr.ok());
    return evaluate_flat(cr.document);
}

}  // namespace

TEST(CheckLimits, StopsWithAnErrorAfterTheReportLimit) {
    InterferenceOptions opts;
    opts.max_reports = 5;
    const auto r = check_interference(row_of_cubes(30, 0), opts);
    EXPECT_EQ(r.reports.size(), 5u);
    ASSERT_EQ(r.errors.size(), 1u);
    EXPECT_NE(r.errors[0].message.find("not compared"), std::string::npos);
}

TEST(CheckLimits, StopsWithAnErrorAfterThePairLimit) {
    // Each cube shares half of the next one's box and none of its volume
    // beyond the tolerance, so nothing is reported before the limit.
    InterferenceOptions opts;
    opts.max_pairs = 3;
    opts.tolerance = 10;
    const auto r = check_interference(row_of_cubes(10, 0.5), opts);
    EXPECT_TRUE(r.reports.empty());
    ASSERT_EQ(r.errors.size(), 1u);
    EXPECT_NE(r.errors[0].message.find("3 pairs"), std::string::npos);
}

TEST(CheckLimits, PartsThatAreFarApartCostNoPair) {
    InterferenceOptions opts;
    opts.max_pairs = 0;
    opts.min_gap = 0.5;
    const auto r = check_interference(row_of_cubes(40, 3), opts);
    EXPECT_TRUE(r.clean());
    EXPECT_TRUE(r.gaps.empty());
}

TEST(CheckLimits, APartThatIsNotClosedOnlyMattersWhereItMayOverlap) {
    auto er = row_of_cubes(2, 3);
    er.parts[1].mesh.indices.resize(er.parts[1].mesh.indices.size() - 3);
    EXPECT_TRUE(check_interference(er).ok());
}
