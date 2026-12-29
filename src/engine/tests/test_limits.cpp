// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org
//
// The limits of one evaluation (constants.hpp). Each is an error in every
// spec version, reached quickly and without a large allocation.

#include <cadml/base64.hpp>
#include <cadml/compile/bundler.hpp>
#include <cadml/constants.hpp>
#include <cadml/engine/flat_evaluator.hpp>

#include "flat_geometry.hpp"
#include "flat_stl_import.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <cstring>
#include <functional>
#include <string>
#include <utility>

#if !defined(_WIN32)
#include <pthread.h>
#endif

using namespace cadml;
using cadml::engine::evaluate_flat;
using cadml::engine::FlatEvalResult;

namespace {

FlatEvalResult eval_part(const std::string& body,
                         const std::string& version = "0.3") {
    const auto c = compile::compile_string(
        "version " + version + "\nunits mm\n<part name=\"p\">" + body +
        "</part>");
    EXPECT_TRUE(c.ok()) << (c.errors.empty() ? "" : c.errors[0].message);
    return evaluate_flat(c.document);
}

// The one error of an evaluation that went over a limit.
std::string limit_error(const std::string& body) {
    const auto r = eval_part(body);
    EXPECT_EQ(r.errors.size(), 1u) << body;
    EXPECT_TRUE(r.parts.empty()) << body;
    return r.errors.empty() ? "" : r.errors[0].message;
}

void expect_contains(const std::string& text, const std::string& part) {
    EXPECT_NE(text.find(part), std::string::npos) << text;
}

std::string repeated(int steps, const std::string& body) {
    return "<for var=\"i\" from=\"1\" to=\"" + std::to_string(steps) +
           "\" steps=\"" + std::to_string(steps) + "\">" + body + "</for>";
}

// A binary STL of `triangles` triangles with every corner at the origin.
std::string stl_of_points(std::uint32_t triangles) {
    std::string stl(84 + std::size_t{ 50 } * triangles, '\0');
    std::memcpy(stl.data() + 80, &triangles, 4);
    return stl;
}

}  // namespace

TEST(Limits, CircleSegments) {
    expect_contains(
        limit_error("<extrude height=\"1\"><circle r=\"1\""
                    " segments=\"2000000000\"/></extrude>"),
        "circle: `segments=\"2000000000\"` is above the limit of 4096");
    expect_contains(
        limit_error("<revolve axis=\"z\" segments=\"4097\"><rect width=\"1\""
                    " height=\"1\"/></revolve>"),
        "revolve: `segments=\"4097\"` is above the limit of 4096");
    EXPECT_TRUE(eval_part("<extrude height=\"1\"><circle r=\"1\""
                          " segments=\"4096\"/></extrude>", "0.4").ok());
}

TEST(Limits, HelixTurns) {
    expect_contains(
        limit_error("<sweep><circle r=\"0.8\"/><helix radius=\"5\" pitch=\"2\""
                    " turns=\"1000000\"/></sweep>"),
        "helix: `turns=\"1000000\"` is above the limit of 10000");
}

TEST(Limits, TrianglesOfOneSolidAreCountedBeforeItIsBuilt) {
    // 10000 turns of 32 steps, each a ring of 64 quads.
    expect_contains(
        limit_error("<sweep><circle r=\"0.8\" segments=\"64\"/><helix"
                    " radius=\"5\" pitch=\"2\" turns=\"10000\"/></sweep>"),
        "more than 2000000 triangles");
}

TEST(Limits, TrianglesOfManySolids) {
    // Each cylinder has 16380 triangles.
    expect_contains(
        limit_error(repeated(123, "<group transform=\"translate({i * 3}, 0, 0)\">"
                                  "<extrude height=\"1\"><circle r=\"1\""
                                  " segments=\"4096\"/></extrude></group>")),
        "more than 2000000 triangles");
}

TEST(Limits, ASolidCountsOnceHoweverDeepItStands) {
    // 1200 triangles below 200 groups and a def.
    std::string body = "<extrude height=\"1\"><circle r=\"1\" segments=\"301\"/>"
                       "</extrude>";
    for (int i = 0; i < 200; ++i) {
        body = "<group transform=\"translate(1, 0, 0)\">" + body + "</group>";
    }
    const auto c = compile::compile_string(
        "version 0.4\nunits mm\n<def name=\"d\">" + body +
        "</def><part name=\"p\"><d/></part>");
    ASSERT_TRUE(c.ok());
    engine::EvalOptions options;
    options.limits.max_triangles = 1200;
    const auto once = evaluate_flat(c.document, options);
    ASSERT_TRUE(once.ok()) << once.errors[0].message;
    EXPECT_EQ(once.parts.at(0).mesh.triangle_count(), 1200u);
    options.limits.max_triangles = 1199;
    EXPECT_FALSE(evaluate_flat(c.document, options).ok());
}

TEST(Limits, EveryBooleanMakesASolid) {
    // Work grows with each cut, so a chain of cuts may not be free.
    const std::string box = "<extrude height=\"1\"><rect width=\"1\""
                            " height=\"1\"/></extrude>";
    std::string body = "<extrude height=\"1\"><circle r=\"1\" segments="
                       "\"4096\"/></extrude>";
    for (int i = 0; i < 130; ++i) {
        body = "<difference>" + body + "<group transform=\"translate(9, 0, 0)\">" +
               box + "</group></difference>";
    }
    expect_contains(limit_error(body), "more than 2000000 triangles");
}

// Runs `work` in a thread with 512 KB of stack, or where it is called on
// Windows, whose programs have 1 MB.
void on_a_small_stack(const std::function<void()>& work) {
#if defined(_WIN32)
    work();
#else
    pthread_attr_t attr;
    ASSERT_EQ(pthread_attr_init(&attr), 0);
    ASSERT_EQ(pthread_attr_setstacksize(&attr, 512 * 1024), 0);
    pthread_t thread;
    const int started = pthread_create(&thread, &attr, [](void* w) -> void* {
        (*static_cast<const std::function<void()>*>(w))();
        return nullptr;
    }, const_cast<std::function<void()>*>(&work));
    pthread_attr_destroy(&attr);
    ASSERT_EQ(started, 0);
    pthread_join(thread, nullptr);
#endif
}

TEST(Limits, TheDeepestNestingFitsOnTheStack) {
    // 1 MB is all a program has on Windows, and 512 KB what a thread has on
    // macOS.
    const std::string box = "<extrude height=\"1\"><rect width=\"1\""
                            " height=\"1\"/></extrude>";
    const std::pair<std::string, std::string> wrappers[] = {
        { "<difference>", "</difference>" },
        { "<intersect>", "</intersect>" },
        { "<union>", "</union>" },
        { "<hull>", "</hull>" },
        { "<cut face=\"end\" type=\"miter\" angle=\"0\">", "</cut>" },
        { "<group transform=\"translate(0, 0, 1)\">", "</group>" },
    };
    on_a_small_stack([&] {
        for (const auto& [open, close] : wrappers) {
            std::string body = box;
            for (int i = 0; i < 245; ++i) body = open + body + close;
            const auto result = eval_part(body);
            ASSERT_TRUE(result.ok()) << open;
            EXPECT_EQ(result.parts.at(0).mesh.triangle_count(), 12u) << open;
        }
    });
}

TEST(Limits, SolidsInBooleans) {
    const std::string box = "<extrude height=\"1\"><rect width=\"1\""
                            " height=\"1\"/></extrude>";
    const std::string many = repeated(static_cast<int>(kMaxBooleanOperands) + 1,
                                      box);
    expect_contains(limit_error(many), "more than 10000 overlapping solids");
    expect_contains(limit_error("<difference>" + box + many + "</difference>"),
                    "more than 10000 overlapping solids");
    std::string cutters;
    for (std::size_t i = 0; i < kMaxBooleanOperands; ++i) cutters += box;
    expect_contains(limit_error("<cut face=\"end\">" + box + cutters + "</cut>"),
                    "more than 10000 overlapping solids");
    // Solids that are clear of each other need no boolean.
    const auto apart = eval_part(repeated(
        static_cast<int>(kMaxBooleanOperands) + 1,
        "<group transform=\"translate({i * 3}, 0, 0)\">" + box + "</group>"));
    EXPECT_TRUE(apart.ok());
    EXPECT_EQ(apart.parts.at(0).mesh.triangle_count(),
              12 * (kMaxBooleanOperands + 1));
}

TEST(Limits, CoordinatesStayOutOfTheKernel) {
    const std::string box = "<extrude height=\"1\"><rect width=\"1\""
                            " height=\"1\"/></extrude>";
    expect_contains(
        limit_error("<group transform=\"translate(1e13, 0, 0)\">" + box +
                    "</group>"),
        "a coordinate of this element is not finite or is beyond 1e+12");
    // This one read outside an array in the boolean kernel.
    expect_contains(
        limit_error("<difference><revolve axis=\"z\" segments=\"128\">"
                    "<path d=\"M 0,0 -1e308,1e308 0,1e308 Z\"/></revolve>" + box +
                    "</difference>"),
        "a coordinate of this element");
    EXPECT_TRUE(eval_part("<group transform=\"translate(1e11, 0, 0)\">" + box +
                          "</group>", "0.4").ok());
}

TEST(Limits, QuotedTextIsCut) {
    std::string sum = "1 / 0";
    for (int i = 0; i < 3000; ++i) sum += " + 1";
    const auto r = eval_part("<extrude height=\"{" + sum + "}\"><rect width=\"1\""
                             " height=\"1\"/></extrude>");
    ASSERT_FALSE(r.errors.empty());
    expect_contains(r.errors[0].message, "`{1 / 0 + 1 + 1");
    expect_contains(r.errors[0].message, "...`: division by zero");
    EXPECT_LT(r.errors[0].message.size(), 2 * kMaxQuotedChars + 200);
}

TEST(Limits, DiagnosticsAreCountedPastTheFirstTwoHundred) {
    // A different mistake in each of 300 places.
    const std::string body = repeated(
        300, "<extrude height=\"{0 - i}\"><rect width=\"1\" height=\"1\"/>"
             "</extrude>");
    const auto old = eval_part(body);
    EXPECT_TRUE(old.ok());
    ASSERT_EQ(old.warnings.size(), kMaxDiagnostics + 1);
    expect_contains(old.warnings.front().message, "(-1) must be");
    EXPECT_EQ(old.warnings.back().message, "and 100 more like these, not listed");
    // What was not listed still counts as an error from 0.4.
    const auto now = eval_part(body, "0.4");
    EXPECT_EQ(now.errors.size(), kMaxDiagnostics + 1);
    EXPECT_TRUE(now.warnings.empty());
}

TEST(Limits, TheSameDiagnosticIsListedOnce) {
    // One place in the file, however often the loop passes it.
    const auto r = eval_part(repeated(
        300, "<extrude height=\"-1\"><rect width=\"1\" height=\"1\"/></extrude>"));
    EXPECT_EQ(r.warnings.size(), 1u);
}

TEST(Limits, CoincidentStlPointsAreWeldedInOnePass) {
    // 200000 triangles at one point took minutes when every pair of
    // points was compared.
    auto parsed = engine::detail::parse_stl(stl_of_points(200000));
    ASSERT_TRUE(parsed.ok);
    const auto welded = engine::detail::weld_mesh(std::move(parsed.mesh), 0);
    EXPECT_FALSE(welded.ok);
    expect_contains(welded.error, "no triangle with an area");
    EXPECT_TRUE(welded.mesh.indices.empty());
}

// A binary STL of the tetrahedron 0, x, y, `top` on z, `copies` times.
std::string stl_of_tetrahedra(std::uint32_t copies, float top) {
    const float p[4][3] = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, top } };
    const int faces[4][3] = { { 0, 2, 1 }, { 0, 1, 3 }, { 1, 2, 3 }, { 2, 0, 3 } };
    std::string out(80, ' ');
    const auto count = 4 * copies;
    out.append(reinterpret_cast<const char*>(&count), 4);
    for (std::uint32_t i = 0; i < count; ++i) {
        out.append(12, '\0');
        for (const int k : faces[i % 4]) {
            out.append(reinterpret_cast<const char*>(p[k]), 12);
        }
        out.append(2, '\0');
    }
    return out;
}

engine::FlatEvalResult eval_stl_bytes(const std::string& bytes) {
    return eval_part("<union><stl data=\"" + base64_encode(bytes) + "\"/><group"
                     " transform=\"translate(5, 0, 0)\"><extrude height=\"1\">"
                     "<rect width=\"1\" height=\"1\"/></extrude></group></union>",
                     "0.4");
}

TEST(Limits, RepeatedStlTrianglesAreLeftOut) {
    // The kernel took the square of the copies: minutes for these.
    const auto r = eval_stl_bytes(stl_of_tetrahedra(50000, 1));
    ASSERT_TRUE(r.ok()) << r.errors[0].message;
    ASSERT_EQ(r.warnings.size(), 1u);
    EXPECT_EQ(r.warnings[0].message,
              "stl: 199996 triangle(s) repeat another one and are left out");
    EXPECT_EQ(r.parts.at(0).mesh.triangle_count(), 4u + 12);
    EXPECT_TRUE(eval_stl_bytes(stl_of_tetrahedra(1, 1)).warnings.empty());
}

TEST(Limits, StlCoordinates) {
    // Welded first, a solid this large was nothing, and a union hid it.
    const auto r = eval_stl_bytes(stl_of_tetrahedra(1, 1e13f));
    ASSERT_EQ(r.errors.size(), 1u);
    expect_contains(r.errors[0].message, "is beyond 1e+12");
}

TEST(Limits, StlTriangles) {
    const auto over = engine::detail::parse_stl(
        stl_of_points(static_cast<std::uint32_t>(kMaxStlTriangles) + 1));
    EXPECT_FALSE(over.ok);
    EXPECT_TRUE(over.too_large);
    EXPECT_TRUE(over.mesh.vertices.empty());
    expect_contains(over.error, "more than 1000000 triangles");

    // In a document it is an error whatever the version.
    auto c = compile::compile_string(
        "version 0.3\nunits mm\n<part name=\"p\"><stl data=\"AAAA\"/></part>");
    ASSERT_TRUE(c.ok());
    for (auto& n : c.document.nodes) {
        if (n.type == NodeType::Stl) {
            std::get<StlAttrs>(n.attrs).data = base64_encode(
                stl_of_points(static_cast<std::uint32_t>(kMaxStlTriangles) + 1));
        }
    }
    const auto r = evaluate_flat(c.document);
    ASSERT_EQ(r.errors.size(), 1u);
    expect_contains(r.errors[0].message, "stl: the file has more than 1000000");
}

TEST(Limits, TheSolidOfAPartIsCounted) {
    // Two boxes of 12 triangles that join into one of more.
    const auto c = compile::compile_string(
        "version 0.3\nunits mm\n<part name=\"p\"><extrude height=\"2\"><rect"
        " width=\"2\" height=\"2\"/></extrude><extrude height=\"1\"><rect x=\"1\""
        " y=\"1\" width=\"2\" height=\"2\"/></extrude></part>");
    engine::EvalOptions options;
    options.limits.max_triangles = 100;
    const auto joined = evaluate_flat(c.document, options);
    ASSERT_TRUE(joined.ok());
    const std::size_t triangles = joined.parts.at(0).mesh.triangle_count();
    EXPECT_GT(triangles, 24u);
    options.limits.max_triangles = 24 + triangles - 1;
    const auto over = evaluate_flat(c.document, options);
    ASSERT_EQ(over.errors.size(), 1u);
    expect_contains(over.errors[0].message, "triangles");
    options.limits.max_triangles = 24 + triangles;
    EXPECT_TRUE(evaluate_flat(c.document, options).ok());
}

TEST(Limits, PointsOfAPath) {
    // One arc that an older file cut into a million pieces.
    expect_contains(
        limit_error("<extrude height=\"1\"><path d=\"M 0,0 L 5,0 A 1 1 0 0 0"
                    " 0.5,1e9 Z\"/></extrude>"),
        "path: its outlines need more than 30000 points");
    // Curves of 256 pieces each, in a file of any version.
    std::string d = "M 0,0";
    for (int i = 0; i < 400; ++i) {
        d += " C 1e9,1e9 -1e9,1e9 " + std::to_string(i + 1) + ",0";
    }
    const auto c = compile::compile_string(
        "version 0.4\nunits mm\n<part name=\"p\"><extrude height=\"1\"><path"
        " d=\"" + d + " Z\"/></extrude></part>");
    const auto r = evaluate_flat(c.document);
    ASSERT_EQ(r.errors.size(), 1u);
    expect_contains(r.errors[0].message, "more than 30000 points");
}

TEST(Limits, Depth) {
    // Within the limits on one file and on defs inside each other, and
    // far deeper than the stack: `count` defs of 250 groups.
    const auto nested = [](int count) {
        std::string doc = "version 0.3\nunits mm\n";
        for (int i = 0; i < count; ++i) {
            std::string open, close;
            for (int k = 0; k < 250; ++k) {
                open += "<group>";
                close += "</group>";
            }
            doc += "<def name=\"d" + std::to_string(i) + "\">" + open +
                   (i + 1 < count ? "<d" + std::to_string(i + 1) + "/>"
                                  : std::string("<extrude height=\"1\"><circle"
                                                " r=\"1\"/></extrude>")) +
                   close + "</def>";
        }
        const auto c = compile::compile_string(
            doc + "<part name=\"p\"><d0/></part>");
        EXPECT_TRUE(c.ok());
        return evaluate_flat(c.document);
    };
    const auto deep = nested(42);
    EXPECT_TRUE(deep.parts.empty());
    ASSERT_EQ(deep.errors.size(), 1u);
    expect_contains(deep.errors[0].message,
                    "elements are nested more than 256 deep");
    EXPECT_TRUE(nested(1).ok());
}

TEST(Limits, AHostSetsItsOwn) {
    const auto c = compile::compile_string(
        "version 0.3\nunits mm\n<part name=\"p\"><union><extrude height=\"1\">"
        "<circle r=\"1\" segments=\"100\"/></extrude><extrude height=\"2\"><path"
        " d=\"M 0,0 L 1,0 1,1 0,1 Z\"/></extrude></union></part>");
    ASSERT_TRUE(c.ok());
    EXPECT_TRUE(evaluate_flat(c.document).ok());

    const auto error_with = [&](auto member, auto value) {
        engine::EvalOptions options;
        options.limits.*member = value;
        const auto r = evaluate_flat(c.document, options);
        EXPECT_TRUE(r.parts.empty());
        EXPECT_EQ(r.errors.size(), 1u);
        return r.errors.empty() ? "" : r.errors[0].message;
    };
    expect_contains(error_with(&engine::EvalLimits::max_triangles, 300u),
                    "more than 300 triangles");
    expect_contains(error_with(&engine::EvalLimits::max_boolean_operands, 1u),
                    "more than 1 overlapping solids");
    expect_contains(error_with(&engine::EvalLimits::max_profile_points, 3u),
                    "more than 3 points");
    expect_contains(error_with(&engine::EvalLimits::max_depth, 1),
                    "nested more than 1 deep");
}

TEST(Limits, AnEvaluationCanBeCancelled) {
    const auto c = compile::compile_string(
        "version 0.3\nunits mm\n<part name=\"p\"><extrude height=\"1\"><circle"
        " r=\"1\"/></extrude></part>");
    std::atomic<bool> cancel{ false };
    engine::EvalOptions options;
    options.cancel = &cancel;
    EXPECT_TRUE(evaluate_flat(c.document, options).ok());
    cancel = true;
    const auto r = evaluate_flat(c.document, options);
    EXPECT_TRUE(r.parts.empty());
    ASSERT_EQ(r.errors.size(), 1u);
    EXPECT_EQ(r.errors[0].message, "the evaluation was cancelled");
}
