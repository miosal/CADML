// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org
//
// Internal header: the parts of a body that need numbers while compiling.
//
// A <for> or <pattern> count and a script call are worked out by the
// compiler, so they cannot follow a param the way the rest of a def does.
// When an instance passes a value to a param they depend on, it gets its
// own copy of the def with that value written in. Instances that pass the
// same values share one copy.

#pragma once

#include "namespaces.hpp"
#include "param_scopes.hpp"

#include <cadml/types.hpp>

namespace cadml::compile::detail {

// Unroll every <for> and <pattern> and call every script function, making
// the copies described above on the way.
void evaluate_bodies(Document& doc, ParamsByFile& scopes, Modules& modules,
                      Diagnostics out);

}  // namespace cadml::compile::detail
