// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#pragma once

#include <span>
#include <string>
#include <string_view>

namespace cadml {

// Text that came from a file, a script or a file name, made safe to show
// on a terminal or in a log. Every control character, line breaks
// included, and every byte that is not UTF-8 becomes a visible escape
// such as `\x1b` or `\n`, so the text
// can neither drive the terminal nor pass for a line of its own.
std::string printable(std::string_view text);

// True if `text` holds something no CADML file needs: a control character
// (anything below U+0020 other than tab, newline and carriage return,
// U+007F, and U+0080 to U+009F), a byte that is not UTF-8, or U+FFFE or
// U+FFFF, which XML does not allow.
bool has_control_characters(std::string_view text);

// `text` with each byte of those characters replaced by a space, which
// keeps every offset.
std::string without_control_characters(std::string_view text);

// `[a-z][a-z0-9-]*`: the form of every name a file declares.
bool is_name(std::string_view text);

// A colour is `#rgb`, `#rrggbb` or one of `color_names()`, in any case.
bool is_color(std::string_view text);
std::string_view color_names();

// The candidate that `name` most likely misspells or shortens (`heigth`
// or `h` for `height`), or an empty view when none is close.
std::string_view nearest_name(std::string_view name,
                              std::span<const std::string_view> candidates);

}  // namespace cadml
