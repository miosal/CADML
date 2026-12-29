// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/compile/bundler.hpp>

#include <gtest/gtest.h>

using namespace cadml;
using namespace cadml::compile;

namespace {

CompileResult cs(std::string_view src) {
    return compile_string(src);
}

std::size_t count_substr(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return 0;
    std::size_t count = 0;
    std::size_t pos = 0;
    while ((pos = haystack.find(needle, pos)) != std::string::npos) {
        ++count;
        pos += needle.size();
    }
    return count;
}

}  // namespace

// ─── Linear pattern ─────────────────────────────────────────────────

TEST(PatternUnroller, LinearAlongPlusX) {
    auto r = cs(
        "version 0.1\n"
        "<part>"
        "<pattern type=\"linear\" count=\"3\" axis=\"+x\" spacing=\"10\">"
        "<circle r=\"1\"/>"
        "</pattern>"
        "</part>");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    EXPECT_EQ(count_substr(r.flat_text, "<circle"), 3u);
    // 3 wrapper groups, each with a translate transform.
    EXPECT_NE(r.flat_text.find("translate(0, 0, 0)"),  std::string::npos);
    EXPECT_NE(r.flat_text.find("translate(10, 0, 0)"), std::string::npos);
    EXPECT_NE(r.flat_text.find("translate(20, 0, 0)"), std::string::npos);
    // <pattern> itself is gone.
    EXPECT_EQ(r.flat_text.find("<pattern"), std::string::npos);
}

TEST(PatternUnroller, LinearAlongMinusZ) {
    auto r = cs(
        "version 0.1\n"
        "<part>"
        "<pattern type=\"linear\" count=\"2\" axis=\"-z\" spacing=\"5\">"
        "<circle r=\"1\"/>"
        "</pattern>"
        "</part>");
    EXPECT_TRUE(r.ok());
    // -z * 0 = 0, -z * 5 = -5
    EXPECT_NE(r.flat_text.find("translate(0, 0, 0)"),  std::string::npos);
    EXPECT_NE(r.flat_text.find("translate(0, 0, -5)"), std::string::npos);
}

TEST(PatternUnroller, LinearWithParamSpacing) {
    auto r = cs(
        "version 0.1\n"
        "param spacing = 8\n"
        "<part>"
        "<pattern type=\"linear\" count=\"4\" axis=\"+y\" spacing=\"{spacing}\">"
        "<circle r=\"1\"/>"
        "</pattern>"
        "</part>");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(count_substr(r.flat_text, "translate(0,"), 4u);
    EXPECT_NE(r.flat_text.find("translate(0, 0, 0)"),  std::string::npos);
    EXPECT_NE(r.flat_text.find("translate(0, 24, 0)"), std::string::npos);
}

// ─── Circular pattern ───────────────────────────────────────────────

TEST(PatternUnroller, Circular3OnZ) {
    auto r = cs(
        "version 0.1\n"
        "<part>"
        "<pattern type=\"circular\" count=\"3\" axis=\"z\">"
        "<circle r=\"1\"/>"
        "</pattern>"
        "</part>");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    EXPECT_EQ(count_substr(r.flat_text, "<circle"), 3u);
    // Default angle is 360°, divided by 3 = 120° steps.
    EXPECT_NE(r.flat_text.find("rotate(0, 0, 0, 1)"),   std::string::npos);
    EXPECT_NE(r.flat_text.find("rotate(120, 0, 0, 1)"), std::string::npos);
    EXPECT_NE(r.flat_text.find("rotate(240, 0, 0, 1)"), std::string::npos);
}

TEST(PatternUnroller, CircularPartialAngle) {
    // count=4 over 180° → 0, 45, 90, 135
    auto r = cs(
        "version 0.1\n"
        "<part>"
        "<pattern type=\"circular\" count=\"4\" axis=\"z\" angle=\"180\">"
        "<circle r=\"1\"/>"
        "</pattern>"
        "</part>");
    EXPECT_TRUE(r.ok());
    EXPECT_NE(r.flat_text.find("rotate(0, 0, 0, 1)"),   std::string::npos);
    EXPECT_NE(r.flat_text.find("rotate(45, 0, 0, 1)"),  std::string::npos);
    EXPECT_NE(r.flat_text.find("rotate(90, 0, 0, 1)"),  std::string::npos);
    EXPECT_NE(r.flat_text.find("rotate(135, 0, 0, 1)"), std::string::npos);
}

TEST(PatternUnroller, CircularOnX) {
    auto r = cs(
        "version 0.1\n"
        "<part>"
        "<pattern type=\"circular\" count=\"2\" axis=\"+x\">"
        "<circle r=\"1\"/>"
        "</pattern>"
        "</part>");
    EXPECT_TRUE(r.ok());
    EXPECT_NE(r.flat_text.find("rotate(0, 1, 0, 0)"),   std::string::npos);
    EXPECT_NE(r.flat_text.find("rotate(180, 1, 0, 0)"), std::string::npos);
}

// ─── Iteration metadata ────────────────────────────────────────────

TEST(PatternUnroller, EachIterationHasIterationAttribute) {
    auto r = cs(
        "version 0.1\n"
        "<part>"
        "<pattern type=\"linear\" count=\"3\" axis=\"+x\" spacing=\"5\">"
        "<circle r=\"1\"/>"
        "</pattern>"
        "</part>");
    EXPECT_TRUE(r.ok());
    EXPECT_NE(r.flat_text.find("iteration=\"0\""), std::string::npos);
    EXPECT_NE(r.flat_text.find("iteration=\"2\""), std::string::npos);
}

// ─── Multiple body children ────────────────────────────────────────

TEST(PatternUnroller, MultipleChildrenPerIteration) {
    auto r = cs(
        "version 0.1\n"
        "<part>"
        "<pattern type=\"linear\" count=\"2\" axis=\"+x\" spacing=\"10\">"
        "<circle r=\"1\"/>"
        "<rect width=\"1\" height=\"1\"/>"
        "</pattern>"
        "</part>");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(count_substr(r.flat_text, "<circle"), 2u);
    EXPECT_EQ(count_substr(r.flat_text, "<rect"),   2u);
}

// ─── Nested <pattern> ──────────────────────────────────────────────

TEST(PatternUnroller, NestedPatterns) {
    auto r = cs(
        "version 0.1\n"
        "<part>"
        "<pattern type=\"linear\" count=\"2\" axis=\"+x\" spacing=\"10\">"
        "<pattern type=\"linear\" count=\"3\" axis=\"+y\" spacing=\"5\">"
        "<circle r=\"1\"/>"
        "</pattern>"
        "</pattern>"
        "</part>");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    // 2 × 3 = 6 circles.
    EXPECT_EQ(count_substr(r.flat_text, "<circle"), 6u);
    // No <pattern> remains.
    EXPECT_EQ(r.flat_text.find("<pattern"), std::string::npos);
}

// ─── Pattern using a def ───────────────────────────────────────────

TEST(PatternUnroller, CircularPatternOfImportedPart) {
    auto r = cs(
        "version 0.1\n"
        "<def name=\"blade\"><circle r=\"3\"/></def>"
        "<part>"
        "<pattern type=\"circular\" count=\"3\" axis=\"z\">"
        "<blade/>"
        "</pattern>"
        "</part>");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(count_substr(r.flat_text, "<blade"), 3u);
}

// ─── Validation errors ─────────────────────────────────────────────

TEST(PatternUnroller, MissingCountErrors) {
    auto r = cs(
        "version 0.1\n"
        "<part><pattern type=\"linear\" axis=\"+x\" spacing=\"5\"><circle r=\"1\"/></pattern></part>");
    EXPECT_FALSE(r.ok());
}

TEST(PatternUnroller, ZeroCountErrors) {
    auto r = cs(
        "version 0.1\n"
        "<part><pattern type=\"linear\" count=\"0\" axis=\"+x\" spacing=\"5\"><circle r=\"1\"/></pattern></part>");
    EXPECT_FALSE(r.ok());
}

TEST(PatternUnroller, UnknownTypeErrors) {
    auto r = cs(
        "version 0.1\n"
        "<part><pattern type=\"spiral\" count=\"3\" axis=\"+x\"><circle r=\"1\"/></pattern></part>");
    EXPECT_FALSE(r.ok());
}

TEST(PatternUnroller, LinearWithoutSpacingErrors) {
    auto r = cs(
        "version 0.1\n"
        "<part><pattern type=\"linear\" count=\"3\" axis=\"+x\"><circle r=\"1\"/></pattern></part>");
    EXPECT_FALSE(r.ok());
}

// ─── Realistic propeller pattern ──────────────────────────────────

TEST(PatternUnroller, PropellerWithThreeBlades) {
    auto r = cs(
        "version 0.1\n"
        "<def name=\"blade\">"
        "<extrude height=\"50\"><circle r=\"1\"/></extrude>"
        "</def>"
        "<part>"
        "<union>"
        "<extrude height=\"6\"><circle r=\"6\"/></extrude>"
        "<pattern type=\"circular\" count=\"3\" axis=\"z\">"
        "<blade/>"
        "</pattern>"
        "</union>"
        "</part>");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    EXPECT_EQ(count_substr(r.flat_text, "<blade"),  3u);
    EXPECT_EQ(count_substr(r.flat_text, "rotate("), 3u);
}

// ─── Counts and axes ─────────────────────────────────────────────────

namespace {

std::string patterned(const std::string& version, const std::string& attrs) {
    return "version " + version + "\n<part name=\"p\"><pattern " + attrs +
           "><extrude height=\"1\"><circle r=\"1\"/></extrude></pattern></part>";
}

}  // namespace

TEST(PatternUnroller, CountThatIsNotAWholeNumber) {
    const std::string attrs =
        "type=\"linear\" count=\"2.5\" axis=\"+x\" spacing=\"10\"";
    const auto now = cs(patterned("0.4", attrs));
    ASSERT_EQ(now.errors.size(), 1u);
    EXPECT_EQ(now.errors[0].message,
              "<pattern count> is `2.5`, which is not a whole number");
    const auto older = cs(patterned("0.3", attrs));
    ASSERT_TRUE(older.ok());
    ASSERT_EQ(older.warnings.size(), 1u);
    EXPECT_NE(older.warnings[0].message.find("error from version 0.4"),
              std::string::npos);
    EXPECT_EQ(count_substr(older.flat_text, "<circle"), 2u);
}

TEST(PatternUnroller, AxisIsADirection) {
    const std::string attrs =
        "type=\"linear\" count=\"2\" axis=\"3 4 0\" spacing=\"10\"";
    const auto now = cs(patterned("0.4", attrs));
    ASSERT_TRUE(now.ok()) << now.errors[0].message;
    EXPECT_TRUE(now.warnings.empty());
    EXPECT_NE(now.flat_text.find("translate(6, 8, 0)"), std::string::npos)
        << now.flat_text;

    // Before 0.4 the length scaled the spacing: kept, and said.
    const auto older = cs(patterned("0.3", attrs));
    ASSERT_TRUE(older.ok());
    ASSERT_EQ(older.warnings.size(), 1u);
    EXPECT_NE(older.warnings[0].message.find("multiply `spacing` by 5"),
              std::string::npos);
    EXPECT_NE(older.flat_text.find("translate(30, 40, 0)"), std::string::npos);

    const auto none = cs(patterned("0.4",
        "type=\"linear\" count=\"2\" axis=\"0 0 0\" spacing=\"10\""));
    ASSERT_EQ(none.errors.size(), 1u);
    EXPECT_NE(none.errors[0].message.find("is not a direction"),
              std::string::npos);
}
