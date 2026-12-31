// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#pragma once

#include <cadml/engine/flat_evaluator.hpp>

#include <manifold/manifold.h>

#include <exception>
#include <optional>

namespace cadml::engine::detail {

// A part's mesh as a Manifold solid. Status() says whether it is one.
inline manifold::Manifold to_manifold(const FlatMesh& mesh) {
    manifold::MeshGL64 gl;
    gl.numProp = 3;
    gl.vertProperties.reserve(mesh.vertices.size() * 3);
    for (const auto& v : mesh.vertices) {
        gl.vertProperties.push_back(v.x);
        gl.vertProperties.push_back(v.y);
        gl.vertProperties.push_back(v.z);
    }
    gl.triVerts.assign(mesh.indices.begin(), mesh.indices.end());
    gl.Merge();
    return manifold::Manifold(gl);
}

// A part as a solid, or nothing if its mesh is empty or not closed.
inline std::optional<manifold::Manifold> solid_of(const FlatMesh& mesh) {
    if (mesh.indices.empty()) return std::nullopt;
    try {
        auto m = to_manifold(mesh);
        if (m.Status() == manifold::Manifold::Error::NoError) return m;
    } catch (const std::exception&) {
    }
    return std::nullopt;
}

}  // namespace cadml::engine::detail
