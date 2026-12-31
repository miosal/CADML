// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org
//
// Internal header: checks the frontmatter and body parsers share.

#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace cadml::detail {

// What is wrong with a param's bounds or with a literal default that lies
// outside them, or nullopt. A default that is an expression is not judged.
std::optional<std::string> param_range_problem(std::string_view value,
                                               std::optional<double> min,
                                               std::optional<double> max);

// True if `word` begins a frontmatter line.
bool is_frontmatter_keyword(std::string_view word);

}  // namespace cadml::detail
