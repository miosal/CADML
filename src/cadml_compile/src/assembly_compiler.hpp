// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#pragma once

#include "namespaces.hpp"
#include "param_scopes.hpp"

#include <cadml/types.hpp>

#include <vector>

namespace cadml::compile {

namespace detail {

void compile_assemblies(Document& doc, const ParamsByFile& scopes,
                         const Modules& modules, Diagnostics out);

}  // namespace detail
}  // namespace cadml::compile
