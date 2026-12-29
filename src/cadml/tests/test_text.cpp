// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include <cadml/text.hpp>

#include <gtest/gtest.h>

#include <array>

using namespace cadml;

TEST(Text, PrintableTurnsControlCharactersIntoVisibleEscapes) {
    EXPECT_EQ(printable("plain text, é and 日本"), "plain text, é and 日本");
    EXPECT_EQ(printable("a\x1b[31mb"), "a\\x1b[31mb");
    EXPECT_EQ(printable("one\nerror: two\r\tx"), "one\\nerror: two\\r\\tx");
    EXPECT_EQ(printable(std::string("a\0b", 3)), "a\\x00b");
    EXPECT_EQ(printable("a\x7f" "b"), "a\\x7fb");
    // U+009B, which some terminals read as the start of a command.
    EXPECT_EQ(printable("a\xc2\x9b" "b"), "a\\x9bb");
    // U+00A0 and above are ordinary characters.
    EXPECT_EQ(printable("a\xc2\xa0" "b"), "a\xc2\xa0" "b");
}

TEST(Text, ControlCharactersAreFoundAndBlankedInPlace) {
    EXPECT_FALSE(has_control_characters("tab\tnewline\nreturn\r"));
    EXPECT_TRUE(has_control_characters("bell\a"));
    EXPECT_TRUE(has_control_characters("\xc2\x85"));
    EXPECT_EQ(without_control_characters("a\x1b" "b\tc\xc2\x9b" "d"),
              "a b\tc  d");
}

TEST(Text, NamesAreKebabCase) {
    for (const char* good : {"a", "bolt", "bolt-m3", "x1", "a--b"}) {
        EXPECT_TRUE(is_name(good)) << good;
    }
    for (const char* bad : {"", "Bolt", "3d", "-a", "a_b", "a b", "a.b", "é"}) {
        EXPECT_FALSE(is_name(bad)) << bad;
    }
}

TEST(Text, ColoursAreHexOrAKnownName) {
    for (const char* good : {"#abc", "#A1B2C3", "red", "Orange", "GREY"}) {
        EXPECT_TRUE(is_color(good)) << good;
    }
    for (const char* bad : {"", "#ab", "#abcd", "#ggg", "crimson", "re",
                            "red ", "rgb(1,2,3)", "red blue"}) {
        EXPECT_FALSE(is_color(bad)) << bad;
    }
    EXPECT_NE(color_names().find("silver"), std::string_view::npos);
}

TEST(Text, NearestNameFindsMisspellingsAndShortForms) {
    const std::array<std::string_view, 5> names{
        "height", "scale", "draft", "symmetric", "direction" };
    EXPECT_EQ(nearest_name("heigth", names), "height");
    EXPECT_EQ(nearest_name("h", names), "height");
    EXPECT_EQ(nearest_name("symetric", names), "symmetric");
    EXPECT_EQ(nearest_name("colour", names), "");
    EXPECT_EQ(nearest_name("", names), "");

    const std::array<std::string_view, 3> circle{ "cx", "cy", "r" };
    EXPECT_EQ(nearest_name("radius", circle), "r");
    EXPECT_EQ(nearest_name("id", circle), "");
    const std::array<std::string_view, 1> loop{ "for" };
    EXPECT_EQ(nearest_name("box", loop), "");
    EXPECT_EQ(nearest_name("fro", loop), "");
    EXPECT_EQ(nearest_name("fort", loop), "for");
}

TEST(Text, BytesThatAreNotUtf8AreTreatedAsControlCharacters) {
    // A lone 0x9b is a control sequence on an 8-bit terminal; U+FFFE and
    // U+FFFF make XML that no strict reader accepts.
    for (const std::string_view bad : { "a\x9b" "b", "a\xc3", "a\xe2\x82" "b",
                                        "a\xc0\xaf" "b", "a\xed\xa0\x80" "b",
                                        "a\xef\xbf\xbe" "b", "a\xf5\x80\x80\x80" }) {
        EXPECT_TRUE(has_control_characters(bad)) << printable(bad);
        const std::string clean = without_control_characters(bad);
        EXPECT_EQ(clean.size(), bad.size());
        EXPECT_FALSE(has_control_characters(clean));
        EXPECT_EQ(printable(bad).find_first_of("\x9b\xc3\xe2\xc0\xed\xef\xf5"),
                  std::string::npos);
    }
    EXPECT_EQ(printable("a\x9b" "b"), "a\\x9bb");
    EXPECT_EQ(printable("a\xef\xbf\xbf"), "a\\xef\\xbf\\xbf");
    const std::string_view fine = "\xef\xbb\xbf" "é 日本 \xf0\x9f\x98\x80 \xef\xbf\xbd";
    EXPECT_FALSE(has_control_characters(fine));
    EXPECT_EQ(printable(fine), fine);
    EXPECT_EQ(without_control_characters(fine), fine);
}
