// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/expression.hpp>

#include <gtest/gtest.h>

#include <cmath>

using namespace cadml;

namespace {

constexpr double kEps = 1e-9;

double eval_n(ExpressionEvaluator& e, std::string_view expr) {
    std::vector<ExpressionError> errs;
    auto v = e.evaluate_number(expr, {}, errs);
    EXPECT_TRUE(v.has_value()) << (errs.empty() ? "" : errs[0].message);
    return v.value_or(0);
}

bool eval_n_fails(ExpressionEvaluator& e, std::string_view expr) {
    std::vector<ExpressionError> errs;
    auto v = e.evaluate_number(expr, {}, errs);
    return !v.has_value();
}

}  // namespace

// ─── Numeric basics ──────────────────────────────────────────────────

TEST(Expression, BareInteger) {
    ExpressionEvaluator e;
    EXPECT_NEAR(eval_n(e, "10"), 10.0, kEps);
}

TEST(Expression, BareDecimal) {
    ExpressionEvaluator e;
    EXPECT_NEAR(eval_n(e, "3.14"), 3.14, kEps);
}

TEST(Expression, NegativeLiteral) {
    ExpressionEvaluator e;
    EXPECT_NEAR(eval_n(e, "-5"), -5.0, kEps);
}

TEST(Expression, ScientificNotation) {
    ExpressionEvaluator e;
    EXPECT_NEAR(eval_n(e, "1e3"), 1000.0, kEps);
    EXPECT_NEAR(eval_n(e, "2.5e-2"), 0.025, kEps);
}

TEST(Expression, AdditionAndSubtraction) {
    ExpressionEvaluator e;
    EXPECT_NEAR(eval_n(e, "{1 + 2}"), 3.0, kEps);
    EXPECT_NEAR(eval_n(e, "{10 - 4 - 3}"), 3.0, kEps);
}

TEST(Expression, MultiplicationAndDivision) {
    ExpressionEvaluator e;
    EXPECT_NEAR(eval_n(e, "{6 * 7}"), 42.0, kEps);
    EXPECT_NEAR(eval_n(e, "{20 / 4 / 5}"), 1.0, kEps);
}

TEST(Expression, Modulo) {
    ExpressionEvaluator e;
    EXPECT_NEAR(eval_n(e, "{10 % 3}"), 1.0, kEps);
}

TEST(Expression, OperatorPrecedence) {
    ExpressionEvaluator e;
    EXPECT_NEAR(eval_n(e, "{2 + 3 * 4}"), 14.0, kEps);
    EXPECT_NEAR(eval_n(e, "{(2 + 3) * 4}"), 20.0, kEps);
}

TEST(Expression, UnaryMinus) {
    ExpressionEvaluator e;
    EXPECT_NEAR(eval_n(e, "{-5}"), -5.0, kEps);
    EXPECT_NEAR(eval_n(e, "{-(2 + 3)}"), -5.0, kEps);
    EXPECT_NEAR(eval_n(e, "{--5}"), 5.0, kEps);
}

// ─── Mixed-form expressions (literal + braces) ──────────────────────

TEST(Expression, LiteralWithLeadingMinusAndBraces) {
    ExpressionEvaluator e;
    e.set_param("w", 10);
    EXPECT_NEAR(eval_n(e, "-{w/2}"), -5.0, kEps);
}

TEST(Expression, MultipleBraceBlocks) {
    ExpressionEvaluator e;
    e.set_param("a", 3);
    e.set_param("b", 4);
    EXPECT_NEAR(eval_n(e, "{a} + {b}"), 7.0, kEps);
}

TEST(Expression, LiteralAndBracesMixed) {
    ExpressionEvaluator e;
    e.set_param("x", 2);
    EXPECT_NEAR(eval_n(e, "10 + {x*2} - 1"), 13.0, kEps);
}

// ─── Parameter binding ──────────────────────────────────────────────

TEST(Expression, ParamReference) {
    ExpressionEvaluator e;
    e.set_param("chord", 100);
    EXPECT_NEAR(eval_n(e, "{chord}"), 100.0, kEps);
}

TEST(Expression, KebabCaseParam) {
    ExpressionEvaluator e;
    e.set_param("max-thickness", 0.12);
    EXPECT_NEAR(eval_n(e, "{max-thickness}"), 0.12, kEps);
}

TEST(Expression, ParamArithmetic) {
    ExpressionEvaluator e;
    e.set_param("d", 10);
    EXPECT_NEAR(eval_n(e, "{d / 2}"), 5.0, kEps);
}

TEST(Expression, BulkParamSet) {
    ExpressionEvaluator e;
    e.set_params({{"a", 3}, {"b", 4}});
    EXPECT_NEAR(eval_n(e, "{a*a + b*b}"), 25.0, kEps);
}

TEST(Expression, BuiltinPi) {
    ExpressionEvaluator e;
    EXPECT_NEAR(eval_n(e, "{pi}"), 3.14159265358979323846, 1e-12);
}

TEST(Expression, BuiltinTau) {
    ExpressionEvaluator e;
    EXPECT_NEAR(eval_n(e, "{tau}"), 6.28318530717958647692, 1e-12);
}

TEST(Expression, UndefinedParamErrors) {
    ExpressionEvaluator e;
    EXPECT_TRUE(eval_n_fails(e, "{undefined}"));
}

// ─── Built-in math functions ────────────────────────────────────────

TEST(Expression, TrigInDegrees) {
    ExpressionEvaluator e;
    EXPECT_NEAR(eval_n(e, "{sin(90)}"), 1.0, kEps);
    EXPECT_NEAR(eval_n(e, "{cos(0)}"),  1.0, kEps);
    EXPECT_NEAR(eval_n(e, "{cos(180)}"), -1.0, kEps);
}

TEST(Expression, InverseTrigReturnsDegrees) {
    ExpressionEvaluator e;
    EXPECT_NEAR(eval_n(e, "{asin(1)}"), 90.0, kEps);
    EXPECT_NEAR(eval_n(e, "{atan2(1, 1)}"), 45.0, kEps);
}

TEST(Expression, SqrtAndPow) {
    ExpressionEvaluator e;
    EXPECT_NEAR(eval_n(e, "{sqrt(16)}"), 4.0, kEps);
    EXPECT_NEAR(eval_n(e, "{pow(2, 10)}"), 1024.0, kEps);
}

TEST(Expression, MinMaxAbs) {
    ExpressionEvaluator e;
    EXPECT_NEAR(eval_n(e, "{min(5, 3)}"), 3.0, kEps);
    EXPECT_NEAR(eval_n(e, "{max(5, 3)}"), 5.0, kEps);
    EXPECT_NEAR(eval_n(e, "{abs(-7)}"),   7.0, kEps);
}

TEST(Expression, FloorCeilRound) {
    ExpressionEvaluator e;
    EXPECT_NEAR(eval_n(e, "{floor(2.7)}"), 2.0, kEps);
    EXPECT_NEAR(eval_n(e, "{ceil(2.1)}"),  3.0, kEps);
    EXPECT_NEAR(eval_n(e, "{round(2.5)}"), 3.0, kEps);
}

TEST(Expression, UnknownFunctionErrors) {
    ExpressionEvaluator e;
    EXPECT_TRUE(eval_n_fails(e, "{nope(1, 2)}"));
}

// ─── Dotted-path identifiers ────────────────────────────────────────

TEST(Expression, DottedFunctionViaExternal) {
    ExpressionEvaluator e;
    e.set_external_func([](std::string_view name,
                            const std::vector<ExpressionValue>& args) {
        if (name == "airfoils.naca") {
            EXPECT_EQ(args.size(), 3u);
            return std::optional{ExpressionValue::from_number(42.0)};
        }
        return std::optional<ExpressionValue>{};
    });
    EXPECT_NEAR(eval_n(e, "{airfoils.naca(5, 0.12, 40)}"), 42.0, kEps);
}

TEST(Expression, DottedThreeLevels) {
    ExpressionEvaluator e;
    e.set_external_func([](std::string_view name,
                            const std::vector<ExpressionValue>&) {
        if (name == "a.b.c") return std::optional{ExpressionValue::from_number(7.0)};
        return std::optional<ExpressionValue>{};
    });
    EXPECT_NEAR(eval_n(e, "{a.b.c()}"), 7.0, kEps);
}

// ─── Vector expressions ─────────────────────────────────────────────

TEST(Expression, VectorAxisAlias) {
    ExpressionEvaluator e;
    std::vector<ExpressionError> errs;
    auto v = e.evaluate_vector("+z", {}, errs);
    ASSERT_TRUE(v.has_value());
    EXPECT_EQ(v->z, 1.0);
}

TEST(Expression, VectorLiteralTriple) {
    ExpressionEvaluator e;
    std::vector<ExpressionError> errs;
    auto v = e.evaluate_vector("1 2 3", {}, errs);
    ASSERT_TRUE(v.has_value());
    EXPECT_EQ(v->x, 1.0);
    EXPECT_EQ(v->y, 2.0);
    EXPECT_EQ(v->z, 3.0);
}

TEST(Expression, VectorWithExpressionComponent) {
    ExpressionEvaluator e;
    e.set_param("h", 10);
    std::vector<ExpressionError> errs;
    auto v = e.evaluate_vector("0 0 {h}", {}, errs);
    ASSERT_TRUE(v.has_value());
    EXPECT_EQ(v->z, 10.0);
}

TEST(Expression, VectorWrongComponentCountErrors) {
    ExpressionEvaluator e;
    std::vector<ExpressionError> errs;
    auto v = e.evaluate_vector("1 2", {}, errs);
    EXPECT_FALSE(v.has_value());
    EXPECT_EQ(errs.size(), 1u);
}

// ─── String expressions ────────────────────────────────────────────

TEST(Expression, LiteralStringPassthrough) {
    ExpressionEvaluator e;
    std::vector<ExpressionError> errs;
    auto v = e.evaluate_string("M 0,0 L 10,0 Z", {}, errs);
    ASSERT_TRUE(v.has_value());
    EXPECT_EQ(*v, "M 0,0 L 10,0 Z");
}

TEST(Expression, StringFromExternalFunc) {
    ExpressionEvaluator e;
    e.set_external_func([](std::string_view name,
                            const std::vector<ExpressionValue>&) {
        if (name == "naca") {
            return std::optional{ExpressionValue::from_string("M 0,0 L 1,1 Z")};
        }
        return std::optional<ExpressionValue>{};
    });
    std::vector<ExpressionError> errs;
    auto v = e.evaluate_string("{naca()}", {}, errs);
    ASSERT_TRUE(v.has_value());
    EXPECT_EQ(*v, "M 0,0 L 1,1 Z");
}

TEST(Expression, NumberFormattedAsString) {
    ExpressionEvaluator e;
    std::vector<ExpressionError> errs;
    auto v = e.evaluate_string("{2 + 3}", {}, errs);
    ASSERT_TRUE(v.has_value());
    EXPECT_EQ(*v, "5");
}

// ─── Edge cases ─────────────────────────────────────────────────────

TEST(Expression, EmptyExpressionFails) {
    ExpressionEvaluator e;
    EXPECT_TRUE(eval_n_fails(e, ""));
    EXPECT_TRUE(eval_n_fails(e, "   "));
}

TEST(Expression, UnclosedBraceFails) {
    ExpressionEvaluator e;
    EXPECT_TRUE(eval_n_fails(e, "{1 + 2"));
}

TEST(Expression, WhitespaceInsideBracesIgnored) {
    ExpressionEvaluator e;
    e.set_param("a", 5);
    EXPECT_NEAR(eval_n(e, "{a*2}"),    10.0, kEps);
    EXPECT_NEAR(eval_n(e, "{a * 2}"),  10.0, kEps);
    EXPECT_NEAR(eval_n(e, "{ a * 2 }"), 10.0, kEps);
}

namespace {

std::string error_of(std::string_view expr) {
    ExpressionEvaluator e;
    e.set_param("w", 10);
    std::vector<ExpressionError> errs;
    EXPECT_FALSE(e.evaluate_number(expr, {}, errs).has_value()) << expr;
    return errs.empty() ? "" : errs[0].message;
}

bool has(const std::string& text, std::string_view part) {
    return text.find(part) != std::string::npos;
}

}  // namespace

TEST(ExpressionErrors, ABuiltInSaysHowManyArgumentsItTakes) {
    EXPECT_TRUE(has(error_of("max(1, 2, 3)"), "`max` takes 2 arguments, not 3"));
    EXPECT_TRUE(has(error_of("sqrt()"), "`sqrt` takes 1 argument, not 0"));

    ExpressionEvaluator e;
    std::vector<ExpressionError> errs;
    EXPECT_FALSE(e.evaluate_number("sin(1, 2)", {}, errs).has_value());
    ASSERT_EQ(errs.size(), 1u);
    EXPECT_EQ(errs[0].kind, ExpressionError::WrongArguments);
}

TEST(ExpressionErrors, AResultThatIsNotANumberIsNamed) {
    EXPECT_TRUE(has(error_of("sqrt(-1)"), "`sqrt(-1)` has no real value"));
    EXPECT_TRUE(has(error_of("w / 0"), "division by zero"));
    EXPECT_TRUE(has(error_of("pow(10, 400)"), "too large for a number"));
    EXPECT_TRUE(has(error_of("1e400"), "`1e400` is too large for a number"));
    EXPECT_FALSE(has(error_of("sqrt(-1)"), "nan"));
    EXPECT_FALSE(has(error_of("pow(10, 400)"), "inf"));
}

TEST(ExpressionErrors, OperatorsTheLanguageLacksSayWhatToWrite) {
    EXPECT_TRUE(has(error_of("w ^ 2"), "pow(a, b)"));
    EXPECT_TRUE(has(error_of("w > 2"), "no comparisons"));
    EXPECT_TRUE(has(error_of("w == 2"), "no comparisons"));
}

TEST(ExpressionErrors, UndefinedNamesAndFunctionsCarryTheirKind) {
    ExpressionEvaluator e;
    std::vector<ExpressionError> errs;
    EXPECT_FALSE(e.evaluate_number("nope + 1", {}, errs).has_value());
    EXPECT_FALSE(e.evaluate_number("nope(1)", {}, errs).has_value());
    ASSERT_EQ(errs.size(), 2u);
    EXPECT_EQ(errs[0].kind, ExpressionError::UndefinedName);
    EXPECT_EQ(errs[0].message, "undefined identifier: nope");
    EXPECT_EQ(errs[1].kind, ExpressionError::UnknownFunction);
    EXPECT_EQ(errs[1].message, "unknown function: nope");
}

TEST(ExpressionCheck, GoodExpressionsPassWithoutKnowingAnyName) {
    for (const char* good : {"1", "-2.5e3", "w * 2", "max(a, b) - c-d",
                             "f(1, 2, 3, 4, 5, 6, 7, 8)", "m.f(x) / 2",
                             "(a + b) * -c", "pi"}) {
        EXPECT_FALSE(check_expression(good).has_value()) << good;
    }
}

TEST(ExpressionCheck, WhatIsNotAnExpressionIsExplained) {
    for (const char* bad : {"10mm", "1,5", "0x10", "1 2", "(1 + 2", "1 +",
                            "w ^ 2", "a < b", "", "1.2.3"}) {
        EXPECT_TRUE(check_expression(bad).has_value()) << bad;
    }
    EXPECT_TRUE(has(check_expression("10mm")->message, "mm"));
    EXPECT_TRUE(has(check_expression("1,5")->message, "1.5"));
}

TEST(ExpressionCheck, AHyphenBetweenNamesIsExplainedWhenNoSuchNameExists) {
    const auto declared = [](std::string_view name) {
        return name == "w" || name == "wall-thickness";
    };
    const auto hint = check_expression("w-2", declared);
    ASSERT_TRUE(hint.has_value());
    EXPECT_TRUE(has(hint->message, "`w-2` is read as one name"));
    EXPECT_TRUE(has(hint->message, "`w - 2`"));
    EXPECT_FALSE(check_expression("wall-thickness * 2", declared).has_value());
    EXPECT_FALSE(check_expression("w - 2", declared).has_value());
    // A name that is merely unknown is for the compiler, which sees imports.
    EXPECT_FALSE(check_expression("other", declared).has_value());
}

TEST(ExpressionCheck, OnlyTheBracedBlocksOfMixedTextAreChecked) {
    EXPECT_FALSE(check_expression_blocks("M 0,0 L {w},{w * 2} Z").has_value());
    EXPECT_TRUE(check_expression_blocks("M 0,0 L {w ^ 2},0").has_value());
    EXPECT_TRUE(check_expression_blocks("M 0,0 L {w").has_value());
}

TEST(ExpressionCheck, ABlockTouchesNeitherAnotherBlockNorANumber) {
    for (const char* bad : { "{w}{w}", "{w}5", "1{w}", "{w}.{w}", "{w}.5",
                             "{w}e1", "{w}mm" }) {
        const auto problem = check_expression(bad);
        ASSERT_TRUE(problem.has_value()) << bad;
        EXPECT_TRUE(has(problem->message, "`" + std::string(bad) + "`"))
            << problem->message;
    }
    for (const char* good : { "{w}", " -{w} ", "{w} * 2", "{w}-1", "({w}+{w})" }) {
        EXPECT_FALSE(check_expression(good).has_value()) << good;
    }
    // In a list each number stands alone; path data is only text.
    EXPECT_TRUE(has(check_numbers("translate({w}{w}, 0, 0)")->message, "`{w}{w}`"));
    EXPECT_TRUE(check_numbers("0 1{w} 0").has_value());
    EXPECT_FALSE(check_numbers("{w} {w * 2} -{w}").has_value());
    EXPECT_FALSE(check_numbers("translate({w},{w}, 0) rotate(-{w})").has_value());
    EXPECT_FALSE(check_expression_blocks("M{w} {w}L{w}{w}").has_value());
}

TEST(ExpressionCheck, NestingIsCountedInBracketsCallsAndSigns) {
    const auto nested = [](int n, const std::string& open) {
        std::string s;
        for (int i = 0; i < n; ++i) s += open;
        s += "1";
        if (open.back() == '(') s += std::string(n, ')');
        return s;
    };
    ExpressionEvaluator e;
    for (const char* open : { "(", "sqrt(", "-" }) {
        EXPECT_FALSE(check_expression(nested(256, open)).has_value()) << open;
        std::vector<ExpressionError> errors;
        EXPECT_TRUE(e.evaluate_number(nested(256, open), {}, errors)) << open;
        const auto over = check_expression(nested(257, open));
        ASSERT_TRUE(over.has_value()) << open;
        EXPECT_EQ(over->kind, ExpressionError::TooDeep);
        EXPECT_TRUE(check_expression("{" + nested(100000, open) + "}").has_value());
    }
}

TEST(Expression, TheWholeTextMustBeAnExpression) {
    ExpressionEvaluator e;
    e.set_param("w", 4);
    for (const char* text : { "2cm", "1,5", "0x10", "2 3", "3)", "2e3x",
                              "{w}mm", "{w mm}", "{1mm * 10}" }) {
        std::vector<ExpressionError> errors;
        EXPECT_FALSE(e.evaluate_number(text, {}, errors)) << text;
        EXPECT_EQ(errors.size(), 1u) << text;
    }
    std::vector<ExpressionError> errors;
    EXPECT_EQ(e.evaluate_number(" {w} ", {}, errors), 4);
    EXPECT_EQ(e.evaluate_number("{w}{w}", {}, errors), 44);
    EXPECT_TRUE(errors.empty());
}

TEST(Expression, LeadingExpressionIsWhatWasReadBefore04) {
    EXPECT_EQ(leading_expression("2cm", true), "2");
    EXPECT_EQ(leading_expression("1,5", true), "1");
    EXPECT_EQ(leading_expression("0x10", true), "0");
    EXPECT_EQ(leading_expression("{w}mm", true), "{w}");
    EXPECT_EQ(leading_expression("{1mm * 10}", true), "{1}");
    EXPECT_EQ(leading_expression("{w * 2} 7", true), "{w * 2}");
    // Outside the braces a list of numbers is left alone.
    EXPECT_EQ(leading_expression("M 0 0 L {w mm} 5", false), "M 0 0 L {w } 5");
    // What reads to its end, or is no expression at all, stays.
    for (const char* text : { "{w * 2}", "10", "{w}{w}", "", "{", "{2 ^ 3}" }) {
        EXPECT_EQ(leading_expression(text, true), text);
    }
}

TEST(Expression, NamesAreFoundAsTheEvaluatorReadsThem) {
    EXPECT_TRUE(expression_names("{5-n}", "n"));
    EXPECT_TRUE(expression_names("5.0-n", "n"));
    EXPECT_TRUE(expression_names("{a * (n + 1)}", "n"));
    EXPECT_TRUE(expression_names("translate({n}, 0, 0)", "n"));
    EXPECT_FALSE(expression_names("{wall-n}", "n"));
    EXPECT_FALSE(expression_names("{n-wall}", "n"));
    EXPECT_FALSE(expression_names("{nn + 2 ^ m}", "n"));
}
