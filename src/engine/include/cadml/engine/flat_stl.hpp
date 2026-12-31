// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#pragma once

#include <cadml/engine/flat_evaluator.hpp>

#include <filesystem>
#include <ostream>
#include <string_view>

namespace cadml::engine {

// STL has no units and its readers take the numbers as millimetres. The
// factor that turns the coordinates of `doc` into millimetres, for a
// document of 0.4 or later; 1 for an older one, whose STL has always held
// its own units.
double stl_scale(const Document& doc);

// Write all parts in `result` as a binary STL stream. `header` is the
// 80-byte tag stamped at the start of the file (truncated/zero-padded).
// Every coordinate is multiplied by `scale` (see stl_scale).
// Throws std::runtime_error on malformed input (index out of range,
// triangle index list not a multiple of 3) — the engine should produce
// well-formed meshes, but this is the boundary so we validate.
void write_stl_binary(const FlatEvalResult& result,
                       std::ostream& out,
                       std::string_view header = "CADML",
                       double scale = 1.0);

// Convenience: open `path` in binary mode and write to it.
void write_stl_binary(const FlatEvalResult& result,
                       const std::filesystem::path& path,
                       std::string_view header = "CADML",
                       double scale = 1.0);

}  // namespace cadml::engine
