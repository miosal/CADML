// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/parser.hpp>

#include <gtest/gtest.h>

#include <algorithm>

using namespace cadml;

namespace {

FrontmatterResult parse_fm(std::string_view src) {
    return parse_frontmatter(src, /*file_id=*/0);
}

}  // namespace

// ─── Empty + whitespace ──────────────────────────────────────────────

TEST(Frontmatter, EmptyInput) {
    auto r = parse_fm("");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.body_offset, 0u);
}

TEST(Frontmatter, WhitespaceOnlyInput) {
    std::string_view src = "\n\n  \n";
    auto r = parse_fm(src);
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.body_offset, src.size());  // consumed all input, no body found
}

TEST(Frontmatter, BodyOnlyInputBodyOffsetIsZeroWhenStartingWithLT) {
    auto r = parse_fm("<part></part>");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.body_offset, 0u);
}

TEST(Frontmatter, BodyOnlyAfterWhitespace) {
    // Frontmatter parser is permissive about missing version — the
    // version-required check lives in parse() (see ParserFull tests).
    auto r = parse_fm("   \n  <part/>");
    EXPECT_TRUE(r.ok());
    // body offset points at the `<`, not before.
    EXPECT_EQ(r.body_offset, 6u);
    EXPECT_FALSE(r.version_explicitly_set);
    EXPECT_EQ(r.meta.version, "0.1.0");  // default initial value
}

// ─── Settings ────────────────────────────────────────────────────────

TEST(Frontmatter, VersionShortForm) {
    auto r = parse_fm("version 0.1\n");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.meta.version, "0.1.0");
}

TEST(Frontmatter, VersionFullForm) {
    auto r = parse_fm("version 0.1.0\n");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.meta.version, "0.1.0");
}

TEST(Frontmatter, VersionPatchForm) {
    auto r = parse_fm("version 0.1.5\n");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.meta.version, "0.1.5");
}

TEST(Frontmatter, UnitsValid) {
    for (auto u : {"mm", "cm", "m", "in", "ft"}) {
        auto r = parse_fm(std::string("units ") + u + "\n");
        EXPECT_TRUE(r.ok()) << "failed for units `" << u << "`";
        EXPECT_EQ(r.meta.units, u);
    }
}

TEST(Frontmatter, UnitsInvalidErrors) {
    auto r = parse_fm("units leagues\n");
    EXPECT_FALSE(r.ok());
    EXPECT_EQ(r.errors.size(), 1u);
    EXPECT_NE(r.errors[0].message.find("units"), std::string::npos);
}

TEST(Frontmatter, DescriptionQuoted) {
    auto r = parse_fm(R"(description "a quick wing test")"
                      "\n");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.meta.description, "a quick wing test");
}

TEST(Frontmatter, DescriptionUnquotedErrors) {
    auto r = parse_fm("description my-wing\n");
    EXPECT_FALSE(r.ok());
}

TEST(Frontmatter, DescriptionWithEscapedQuote) {
    auto r = parse_fm(R"(description "with \"quotes\" inside")"
                      "\n");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.meta.description, R"(with "quotes" inside)");
}

TEST(Frontmatter, TagsAndCatalogueVersion) {
    auto r = parse_fm(
        "version 0.1\n"
        "tags \"fastener bolt metric\"\n"
        "catalogue-version 1.0.0\n");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.meta.tags, "fastener bolt metric");
    EXPECT_EQ(r.meta.catalogue_version, "1.0.0");
}

TEST(Frontmatter, InterferenceToleranceValueWithUnitSuffix) {
    auto r = parse_fm("interference-tolerance 0.01mm³\n");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.meta.interference_tolerance, "0.01mm³");
}

TEST(Frontmatter, InterferenceToleranceMalformedRejected) {
    // Multiple dots — std::stod silently parses "1.2", but our
    // post-validation requires the entire number be consumed.
    auto r = parse_fm("interference-tolerance 1.2.3mm3\n");
    EXPECT_FALSE(r.ok());
}

TEST(Frontmatter, InterferenceToleranceNegativeRejected) {
    auto r = parse_fm("interference-tolerance -1mm3\n");
    EXPECT_FALSE(r.ok());
}

TEST(Frontmatter, InterferenceToleranceUnknownUnitRejected) {
    auto r = parse_fm("interference-tolerance 1km3\n");
    EXPECT_FALSE(r.ok());
}

TEST(Frontmatter, InterferenceToleranceMissingCubeMarkerRejected) {
    // `1mm` is a length, not a volume — must reject at parse time
    // so the user catches the typo before the file ships.
    auto r = parse_fm("interference-tolerance 1mm\n");
    EXPECT_FALSE(r.ok());
}

// ─── Imports ─────────────────────────────────────────────────────────

TEST(Frontmatter, ImportDefaultAlias) {
    auto r = parse_fm(
        "version 0.1\n"
        "import \"shared/bolt.cadml\"\n");
    EXPECT_TRUE(r.ok());
    ASSERT_EQ(r.imports.size(), 1u);
    EXPECT_EQ(r.imports[0].path, "shared/bolt.cadml");
    EXPECT_EQ(r.imports[0].alias, "bolt");
    EXPECT_FALSE(r.imports[0].is_catalogue);
    EXPECT_FALSE(r.imports[0].is_lua);
}

TEST(Frontmatter, ImportExplicitAlias) {
    auto r = parse_fm(
        "version 0.1\n"
        "import \"shared/bolt.cadml\" as small-bolt\n");
    EXPECT_TRUE(r.ok());
    ASSERT_EQ(r.imports.size(), 1u);
    EXPECT_EQ(r.imports[0].alias, "small-bolt");
}

TEST(Frontmatter, ImportCtlPrefixSetsCatalogueFlag) {
    auto r = parse_fm(
        "version 0.1\n"
        "import \"ctl/stock/square-tube.cadml\"\n");
    EXPECT_TRUE(r.ok());
    ASSERT_EQ(r.imports.size(), 1u);
    EXPECT_TRUE(r.imports[0].is_catalogue);
    EXPECT_EQ(r.imports[0].alias, "square-tube");
}

TEST(Frontmatter, ImportLuaSetsLuaFlag) {
    auto r = parse_fm(
        "version 0.1\n"
        "import \"ctl/aero/airfoils.lua\" as airfoils\n");
    EXPECT_TRUE(r.ok());
    ASSERT_EQ(r.imports.size(), 1u);
    EXPECT_TRUE(r.imports[0].is_lua);
    EXPECT_TRUE(r.imports[0].is_catalogue);
    EXPECT_EQ(r.imports[0].alias, "airfoils");
}

TEST(Frontmatter, ImportRelativePath) {
    auto r = parse_fm(
        "version 0.1\n"
        "import \"./local-file.cadml\"\n"
        "import \"../sibling.cadml\"\n");
    EXPECT_TRUE(r.ok());
    ASSERT_EQ(r.imports.size(), 2u);
    EXPECT_EQ(r.imports[0].alias, "local-file");
    EXPECT_EQ(r.imports[1].alias, "sibling");
}

TEST(Frontmatter, ImportMissingQuoteErrors) {
    auto r = parse_fm("import shared/bolt.cadml\n");
    EXPECT_FALSE(r.ok());
}

TEST(Frontmatter, ImportInvalidAliasErrors) {
    // Underscores not allowed (kebab-case only per spec §2.8).
    auto r = parse_fm("import \"x.cadml\" as my_bolt\n");
    EXPECT_FALSE(r.ok());
}

TEST(Frontmatter, ImportTrailingTextErrors) {
    auto r = parse_fm("import \"x.cadml\" as bolt extra-token\n");
    EXPECT_FALSE(r.ok());
}

// ─── Params ──────────────────────────────────────────────────────────

TEST(Frontmatter, ParamSimpleNumber) {
    auto r = parse_fm(
        "version 0.1\n"
        "param chord = 100\n");
    EXPECT_TRUE(r.ok());
    ASSERT_EQ(r.params.size(), 1u);
    EXPECT_EQ(r.params[0].name, "chord");
    EXPECT_EQ(r.params[0].value_expr, "100");
    EXPECT_FALSE(r.params[0].min.has_value());
    EXPECT_FALSE(r.params[0].max.has_value());
}

TEST(Frontmatter, ParamWithExpressionValue) {
    auto r = parse_fm(
        "version 0.1\n"
        "param chord = 100\n"
        "param half-chord = chord / 2\n");
    EXPECT_TRUE(r.ok());
    ASSERT_EQ(r.params.size(), 2u);
    EXPECT_EQ(r.params[1].value_expr, "chord / 2");
}

TEST(Frontmatter, ParamWithMinMax) {
    auto r = parse_fm(
        "version 0.1\n"
        "param length = 30 (min=5, max=200)\n");
    EXPECT_TRUE(r.ok());
    ASSERT_EQ(r.params.size(), 1u);
    EXPECT_EQ(r.params[0].name, "length");
    EXPECT_EQ(r.params[0].value_expr, "30");
    ASSERT_TRUE(r.params[0].min.has_value());
    EXPECT_DOUBLE_EQ(*r.params[0].min, 5.0);
    ASSERT_TRUE(r.params[0].max.has_value());
    EXPECT_DOUBLE_EQ(*r.params[0].max, 200.0);
}

TEST(Frontmatter, ParamWithMinOnly) {
    auto r = parse_fm(
        "version 0.1\n"
        "param d = 10 (min=3)\n");
    EXPECT_TRUE(r.ok());
    ASSERT_EQ(r.params.size(), 1u);
    EXPECT_DOUBLE_EQ(*r.params[0].min, 3.0);
    EXPECT_FALSE(r.params[0].max.has_value());
}

TEST(Frontmatter, ParamWithMaxOnly) {
    auto r = parse_fm(
        "version 0.1\n"
        "param d = 10 (max=30)\n");
    EXPECT_TRUE(r.ok());
    EXPECT_FALSE(r.params[0].min.has_value());
    EXPECT_DOUBLE_EQ(*r.params[0].max, 30.0);
}

TEST(Frontmatter, ParamConstraintsInverseOrder) {
    auto r = parse_fm(
        "version 0.1\n"
        "param d = 10 (max=30, min=3)\n");
    EXPECT_TRUE(r.ok());
    EXPECT_DOUBLE_EQ(*r.params[0].min, 3.0);
    EXPECT_DOUBLE_EQ(*r.params[0].max, 30.0);
}

TEST(Frontmatter, ParamWithLuaCallExpression) {
    auto r = parse_fm(
        "version 0.1\n"
        "import \"ctl/aero/airfoils.lua\" as airfoils\n"
        "param chord = airfoils.default_chord()\n");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.params[0].value_expr, "airfoils.default_chord()");
}

TEST(Frontmatter, ParamUnknownConstraintErrors) {
    auto r = parse_fm("param x = 10 (foo=5)\n");
    EXPECT_FALSE(r.ok());
}

TEST(Frontmatter, ParamUnderscoreNameErrors) {
    auto r = parse_fm("param max_thickness = 0.12\n");
    EXPECT_FALSE(r.ok());
}

TEST(Frontmatter, ParamMissingEqualsErrors) {
    auto r = parse_fm("param chord 100\n");
    EXPECT_FALSE(r.ok());
}

TEST(Frontmatter, ParamEmptyValueErrors) {
    auto r = parse_fm("param chord = \n");
    EXPECT_FALSE(r.ok());
}

// ─── Order rules ─────────────────────────────────────────────────────

TEST(Frontmatter, ProperOrder) {
    auto r = parse_fm(
        "version 0.1\n"
        "units mm\n"
        "import \"x.cadml\"\n"
        "param a = 10\n");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.imports.size(), 1u);
    EXPECT_EQ(r.params.size(), 1u);
}

// The settings → imports → params ordering is a style rule the
// parser surfaces as a warning, not an error — out-of-order
// statements still parse cleanly so authoring tools don't fail a
// build on the difference between `units mm` written before vs.
// after an import.
TEST(Frontmatter, SettingAfterImportWarns) {
    auto r = parse_fm(
        "import \"x.cadml\"\n"
        "version 0.1\n");
    EXPECT_TRUE(r.ok());
    EXPECT_FALSE(r.warnings.empty());
    EXPECT_NE(r.warnings[0].message.find("ordering"),
              std::string::npos);
}

TEST(Frontmatter, SettingAfterParamWarns) {
    auto r = parse_fm(
        "param a = 10\n"
        "version 0.1\n");
    EXPECT_TRUE(r.ok());
    EXPECT_FALSE(r.warnings.empty());
}

TEST(Frontmatter, ImportAfterParamWarns) {
    auto r = parse_fm(
        "param a = 10\n"
        "import \"x.cadml\"\n");
    EXPECT_TRUE(r.ok());
    EXPECT_FALSE(r.warnings.empty());
}

// ─── Comments + whitespace + blank lines ────────────────────────────

TEST(Frontmatter, LineComments) {
    auto r = parse_fm(
        "# top of file\n"
        "version 0.1  # this is the version\n"
        "\n"
        "# imports follow\n"
        "import \"x.cadml\"\n");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.meta.version, "0.1.0");
    EXPECT_EQ(r.imports.size(), 1u);
}

TEST(Frontmatter, HashInsideQuotedStringNotComment) {
    auto r = parse_fm(R"(description "issue #42 fix")"
                      "\n");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.meta.description, "issue #42 fix");
}

TEST(Frontmatter, BlankLinesIgnored) {
    auto r = parse_fm(
        "\n\n"
        "version 0.1\n"
        "\n\n"
        "param a = 1\n");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.params.size(), 1u);
}

// ─── BOM + CRLF ──────────────────────────────────────────────────────

TEST(Frontmatter, UTF8BOMStripped) {
    std::string src = "\xEF\xBB\xBFversion 0.1\n";
    auto r = parse_fm(src);
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.meta.version, "0.1.0");
}

TEST(Frontmatter, CRLFLineEndings) {
    auto r = parse_fm("version 0.1\r\nunits cm\r\n");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.meta.version, "0.1.0");
    EXPECT_EQ(r.meta.units, "cm");
}

TEST(Frontmatter, MixedLineEndings) {
    auto r = parse_fm("version 0.1\r\nunits mm\nparam a = 1\r\n");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.params.size(), 1u);
}

// ─── Body offset ─────────────────────────────────────────────────────

TEST(Frontmatter, BodyOffsetPointsAtFirstLT) {
    std::string_view src =
        "version 0.1\n"
        "<part></part>\n";
    auto r = parse_fm(src);
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(src[r.body_offset], '<');
}

TEST(Frontmatter, BodyOffsetSkipsLeadingWhitespaceOfBodyLine) {
    std::string_view src =
        "version 0.1\n"
        "    <part/>\n";
    auto r = parse_fm(src);
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(src[r.body_offset], '<');
}

// ─── End-to-end frontmatter examples ─────────────────────────────────

TEST(Frontmatter, RealisticBoltFile) {
    auto r = parse_fm(
        "version 0.1\n"
        "units mm\n"
        "description \"Hex bolt — parametric\"\n"
        "tags \"fastener hex bolt\"\n"
        "catalogue-version 1.0.0\n"
        "\n"
        "param length = 30 (min=5, max=200)\n"
        "param d = 10 (min=3, max=30)\n"
        "param head-h = 6.4\n");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    EXPECT_EQ(r.meta.description, "Hex bolt — parametric");
    EXPECT_EQ(r.meta.catalogue_version, "1.0.0");
    EXPECT_EQ(r.params.size(), 3u);
    EXPECT_EQ(r.params[0].name, "length");
    EXPECT_EQ(r.params[1].name, "d");
    EXPECT_EQ(r.params[2].name, "head-h");
}

TEST(Frontmatter, RealisticAssemblyFile) {
    auto r = parse_fm(
        "version 0.1\n"
        "units mm\n"
        "description \"Bolt through plate\"\n"
        "\n"
        "import \"ctl/fasteners/hex-bolt.cadml\" as bolt\n"
        "import \"./plate.cadml\"\n"
        "\n"
        "param plate-h = 6\n"
        "interference-tolerance 0.001mm³\n");
    // interference-tolerance is a setting placed after imports + params;
    // out-of-order is a style warning, not an error.
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    EXPECT_FALSE(r.warnings.empty());
}

TEST(Frontmatter, InterferenceToleranceProperPlacement) {
    auto r = parse_fm(
        "version 0.1\n"
        "interference-tolerance 0.001mm³\n"
        "\n"
        "import \"./plate.cadml\"\n"
        "param x = 1\n");
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    EXPECT_EQ(r.meta.interference_tolerance, "0.001mm³");
}

// ─── Duplicate setting detection (C1) ───────────────────────────────

TEST(Frontmatter, DuplicateVersionErrors) {
    auto r = parse_fm(
        "version 0.1\n"
        "version 0.1.5\n");
    EXPECT_FALSE(r.ok());
    bool has_dup_msg = false;
    for (const auto& e : r.errors) {
        if (e.message.find("duplicate") != std::string::npos) has_dup_msg = true;
    }
    EXPECT_TRUE(has_dup_msg);
}

TEST(Frontmatter, DuplicateVersionEvenWhenSameValueErrors) {
    auto r = parse_fm(
        "version 0.1\n"
        "version 0.1\n");
    EXPECT_FALSE(r.ok());
}

TEST(Frontmatter, DuplicateUnitsErrors) {
    auto r = parse_fm(
        "version 0.1\n"
        "units mm\n"
        "units cm\n");
    EXPECT_FALSE(r.ok());
}

TEST(Frontmatter, VersionExplicitlySetFlag) {
    auto r = parse_fm("version 0.1\n");
    EXPECT_TRUE(r.version_explicitly_set);

    auto r2 = parse_fm("");
    EXPECT_FALSE(r2.version_explicitly_set);

    auto r3 = parse_fm("units mm\n");  // no version line
    EXPECT_FALSE(r3.version_explicitly_set);
}

// ─── Import alias collision with built-ins (C3, C4) ─────────────────

TEST(Frontmatter, ImportExplicitAliasCollidesWithBuiltinErrors) {
    auto r = parse_fm("import \"x.cadml\" as circle\n");
    EXPECT_FALSE(r.ok());
    EXPECT_NE(r.errors[0].message.find("circle"), std::string::npos);
    EXPECT_NE(r.errors[0].message.find("collides"), std::string::npos);
}

TEST(Frontmatter, ImportDefaultAliasCollidesWithBuiltinErrors) {
    // Default alias derived from filename: "circle".
    auto r = parse_fm("import \"shapes/circle.cadml\"\n");
    EXPECT_FALSE(r.ok());
    EXPECT_NE(r.errors[0].message.find("circle"), std::string::npos);
}

TEST(Frontmatter, ImportAliasMatchingPartErrors) {
    auto r = parse_fm("import \"thing.cadml\" as part\n");
    EXPECT_FALSE(r.ok());
}

TEST(Frontmatter, ImportAliasMatchingFlatOutputElementErrors) {
    // `param` is reserved as flat-output element.
    auto r = parse_fm("import \"x.cadml\" as param\n");
    EXPECT_FALSE(r.ok());
}

TEST(Frontmatter, ImportNonCollidingAliasOK) {
    auto r = parse_fm(
        "version 0.1\n"
        "import \"shapes/circle.cadml\" as my-circle\n");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.imports[0].alias, "my-circle");
}

TEST(Frontmatter, AliasStlAllowedInSpec01) {
    // §15.2 pinning: `stl` joined the reserved set in spec 0.2, so a
    // 0.1 file may still use it as an import alias.
    auto r = parse_fm(
        "version 0.1\n"
        "import \"thing.cadml\" as stl\n");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.imports[0].alias, "stl");
}

TEST(Frontmatter, AliasStlRejectedInSpec02) {
    auto r = parse_fm(
        "version 0.2\n"
        "import \"thing.cadml\" as stl\n");
    ASSERT_FALSE(r.ok());
    EXPECT_NE(r.errors[0].message.find("reserved since spec 0.2"),
              std::string::npos);
}

TEST(Frontmatter, AliasStlRejectedWhenVersionDeclaredAfterImport) {
    // Frontmatter ordering is a style rule, not enforced — the alias
    // check must still see a `version` that arrives after the import.
    auto r = parse_fm(
        "import \"thing.cadml\" as stl\n"
        "version 0.2\n");
    EXPECT_FALSE(r.ok());
}

TEST(Frontmatter, ErrorPointsAtCorrectLine) {
    auto r = parse_fm(
        "version 0.1\n"
        "units mm\n"
        "param oops = \n");  // empty value on line 3
    EXPECT_FALSE(r.ok());
    ASSERT_FALSE(r.errors.empty());
    EXPECT_EQ(r.errors[0].source.line, 3u);
}

// ─── Checks that are errors from 0.4 and warnings before ────────────

namespace {

// The one diagnostic the lines get under `version 0.4`; under 0.3 the
// same text must be a warning and the file must still parse.
std::string complaint(const std::string& lines) {
    const auto now = parse_fm("version 0.4\n" + lines);
    const auto older = parse_fm("version 0.3\n" + lines);
    EXPECT_EQ(now.errors.size(), 1u) << lines;
    EXPECT_TRUE(older.ok()) << lines;
    EXPECT_EQ(older.warnings.size(), 1u) << lines;
    if (now.errors.empty() || older.warnings.empty()) return "";
    // An older file is also told what was read of a cut expression.
    const auto& told = older.warnings[0].message;
    EXPECT_EQ(now.errors[0].message, told.substr(0, std::min(
        told.find("; read as `"), told.find("; this is an error from version 0.4"))));
    return now.errors[0].message;
}

}  // namespace

TEST(FrontmatterChecks, AParamDeclaredTwice) {
    EXPECT_EQ(complaint("param w = 1\nparam h = 2\nparam w = 3\n"),
              "param `w`: already declared on line 2; remove one of the two");
    const auto older = parse_fm("version 0.3\nparam w = 1\nparam w = 3\n");
    EXPECT_EQ(older.params.size(), 2u);     // the later one still wins
}

TEST(FrontmatterChecks, ADefaultOutsideItsBounds) {
    EXPECT_EQ(complaint("param d = 50 (min=3, max=30)\n"),
              "param `d`: the default 50 is above max=30");
    EXPECT_EQ(complaint("param d = 1 (min=3)\n"),
              "param `d`: the default 1 is below min=3");
    EXPECT_EQ(complaint("param d = 4 (min=5, max=3)\n"),
              "param `d`: min=5 is greater than max=3");
    const auto r = parse_fm("version 0.4\nparam d = 50 (max=30)\n");
    ASSERT_EQ(r.errors.size(), 1u);
    EXPECT_EQ(r.errors[0].category, ParseError::Validation);
    EXPECT_EQ(r.errors[0].source.line, 2u);
    // On the bounds, and an expression, are fine here.
    EXPECT_TRUE(parse_fm("version 0.4\nparam a = 3 (min=3, max=3)\n"
                         "param b = {a * 100} (max=5)\n").ok());
}

TEST(FrontmatterChecks, AnOlderFileIsToldWhatWillBeAnError) {
    const auto r = parse_fm("version 0.3\nparam d = 50 (max=30)\n");
    ASSERT_EQ(r.warnings.size(), 1u);
    EXPECT_EQ(r.warnings[0].message, "param `d`: the default 50 is above max=30;"
                                     " this is an error from version 0.4");
}

TEST(FrontmatterChecks, ANameWithAnUnderscore) {
    const auto r = parse_fm("version 0.4\nparam hole_d = 3\n");
    ASSERT_EQ(r.errors.size(), 1u);
    EXPECT_EQ(r.errors[0].message, "param `hole_d`: a name holds only lowercase"
                                   " letters, digits and hyphens");
    const auto missing = parse_fm("version 0.4\nparam d 3\n");
    ASSERT_EQ(missing.errors.size(), 1u);
    EXPECT_EQ(missing.errors[0].message, "param `d`: expected `=` after the name");
}

TEST(FrontmatterChecks, ADefaultThatIsNotAnExpression) {
    EXPECT_NE(complaint("param w = 10mm\n").find("param `w`: "), std::string::npos);
    EXPECT_NE(complaint("param w = 1,5\n").find("1.5"), std::string::npos);
    EXPECT_NE(complaint("param w = 2 ^ 3\n").find("pow(a, b)"), std::string::npos);
    EXPECT_NE(complaint("param w = 4\nparam x = {w-2}\n").find("`w - 2`"),
              std::string::npos);
    EXPECT_TRUE(parse_fm("version 0.4\nparam wall-t = 2\n"
                         "param x = {wall-t * 2}\nparam y = m.f(x, 3)\n").ok());

    // An older file keeps the value that was read then.
    const auto older = parse_fm("version 0.3\nparam w = 10mm\n");
    ASSERT_EQ(older.params.size(), 1u);
    EXPECT_EQ(older.params[0].value_expr, "10");
    EXPECT_NE(older.warnings[0].message.find("; read as `10`"), std::string::npos);
}

TEST(FrontmatterChecks, AnImportBelowAParam) {
    EXPECT_EQ(complaint("param w = 1\nimport \"a.cadml\"\n"),
              "`import` lines come before the first `param` line; move this one up");
    // A setting further down is still only a warning.
    const auto r = parse_fm("version 0.4\nparam w = 1\nunits cm\n");
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.warnings.size(), 1u);
}

TEST(FrontmatterChecks, TheVersionLineMayComeAfterWhatItJudges) {
    const auto now = parse_fm("param w = 1\nparam w = 2\nversion 0.4\n");
    EXPECT_EQ(now.errors.size(), 1u);
    const auto older = parse_fm("param w = 1\nparam w = 2\nversion 0.3\n");
    EXPECT_TRUE(older.errors.empty());
    EXPECT_EQ(older.warnings.size(), 2u);   // twice, and the order
}

TEST(Frontmatter, CompiledMarksCompilerOutput) {
    const auto r = parse_fm("version 0.4\ncompiled\nunits cm\n<part/>");
    ASSERT_TRUE(r.ok());
    EXPECT_TRUE(r.meta.compiled);
    EXPECT_FALSE(parse_fm("version 0.4\n").meta.compiled);

    EXPECT_FALSE(parse_fm("version 0.4\ncompiled yes\n").ok());
    EXPECT_FALSE(parse_fm("version 0.4\ncompiled\ncompiled\n").ok());

    const auto with_param = parse_fm("version 0.4\ncompiled\nparam w = 1\n");
    ASSERT_EQ(with_param.errors.size(), 1u);
    EXPECT_NE(with_param.errors[0].message.find(
                  "a compiled file has no `param` lines"), std::string::npos);
    EXPECT_FALSE(parse_fm("version 0.4\ncompiled\nimport \"a.cadml\"\n").ok());
}
