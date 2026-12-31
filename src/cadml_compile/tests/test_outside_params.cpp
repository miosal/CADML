// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/compile/bundler.hpp>

#include <gtest/gtest.h>

#include <string>

using namespace cadml::compile;

namespace {

const char* const kPlate =
    "version 0.3\n"
    "param w = 10 (min=1, max=50)\n"
    "param d = w * 2\n"
    "<part name=\"plate\"><extrude height=\"1\">"
    "<rect x=\"0\" y=\"0\" width=\"{w}\" height=\"{d}\"/></extrude></part>";

CompileResult compile_with(const char* name, const char* value) {
    CompileOptions opts;
    opts.params.emplace_back(name, value);
    return compile_string(kPlate, {}, opts);
}

bool contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

}  // namespace

TEST(OutsideParams, ValueReplacesTheOneInTheFile) {
    const auto plain = compile_string(kPlate);
    ASSERT_TRUE(plain.ok());
    EXPECT_TRUE(contains(plain.flat_text, "name=\"w\" value=\"10\""));

    const auto r = compile_with("w", "20");
    ASSERT_TRUE(r.ok()) << r.errors[0].message;
    EXPECT_TRUE(contains(r.flat_text, "name=\"w\" value=\"20\""));
    EXPECT_FALSE(contains(r.flat_text, "value=\"10\""));
    // `d` is still written in terms of `w`, so it follows.
    EXPECT_TRUE(contains(r.flat_text, "name=\"d\" value=\"w * 2\""));
}

TEST(OutsideParams, UnknownNameIsAnErrorThatListsTheParams) {
    const auto r = compile_with("width", "20");
    ASSERT_EQ(r.errors.size(), 1u);
    EXPECT_EQ(r.errors[0].category, CompileError::Validation);
    EXPECT_TRUE(contains(r.errors[0].message, "`width` is not a param"));
    EXPECT_TRUE(contains(r.errors[0].message, "`w` `d`"));
    EXPECT_TRUE(r.flat_text.empty());
}

TEST(OutsideParams, MinAndMaxStillApply) {
    for (const char* value : { "0.5", "51" }) {
        const auto r = compile_with("w", value);
        ASSERT_EQ(r.errors.size(), 1u) << value;
        EXPECT_TRUE(contains(r.errors[0].message, "outside the range"));
        EXPECT_EQ(r.errors[0].source.line, 2u);
    }
    EXPECT_TRUE(compile_with("w", "50").ok());
    EXPECT_TRUE(compile_with("w", "1").ok());
}

TEST(OutsideParams, OnlyTheEntryFileIsSet) {
    // Both files declare `w`; the imported one keeps its own.
    const std::vector<InMemoryFile> files = {
        { "peg.cadml",
          "version 0.3\nparam w = 3\n<part name=\"peg\"><extrude height=\"1\">"
          "<rect x=\"0\" y=\"0\" width=\"{w}\" height=\"1\"/></extrude></part>" },
        { "main.cadml",
          "version 0.3\nimport \"peg.cadml\"\nparam w = 10\n"
          "<part name=\"main\"><extrude height=\"1\">"
          "<rect x=\"0\" y=\"0\" width=\"{w}\" height=\"1\"/></extrude><peg/></part>" },
    };
    CompileOptions opts;
    opts.params.emplace_back("w", "20");
    const auto r = compile_in_memory(files, "main.cadml", opts);
    ASSERT_TRUE(r.ok()) << r.errors[0].message;
    EXPECT_TRUE(contains(r.flat_text, "value=\"20\""));
    EXPECT_TRUE(contains(r.flat_text, "value=\"3\""));
    EXPECT_FALSE(contains(r.flat_text, "value=\"10\""));
}

TEST(OutsideParams, AValueIsCheckedLikeTheSameTextInTheFile) {
    for (const char* value : { "2cm", "1,5", "0x10", "2 3", "3)", "2e3x" }) {
        const auto r = compile_with("w", value);
        ASSERT_EQ(r.errors.size(), 1u) << value;
        EXPECT_TRUE(contains(r.errors[0].message,
                             std::string("`w=") + value + "`: ")) << value;
    }
    EXPECT_TRUE(contains(compile_with("w", "2cm").errors[0].message,
                         "no unit suffixes"));
    EXPECT_TRUE(compile_with("w", "4 * 2").ok());
}

TEST(OutsideParams, TheRangeIsCheckedOnTheValueNotItsSpelling) {
    for (const char* value : { "1+0 - 0.5", "{25 * 2 + 1}" }) {
        const auto r = compile_with("w", value);
        ASSERT_EQ(r.errors.size(), 1u) << value;
        EXPECT_TRUE(contains(r.errors[0].message, "outside the range"));
    }
    EXPECT_TRUE(compile_with("w", "{25 * 2}").ok());
}
