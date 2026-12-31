// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org
//
// Internal header: the attributes that may hold `{...}`.

#pragma once

#include <cadml/types.hpp>

#include <type_traits>
#include <variant>

namespace cadml::compile::detail {

// Call `fn(std::string&)` on every expression attribute of `n`. Attribute
// types not listed carry no expression the engine evaluates as a string.
template <typename NodeT, typename Fn>
void for_each_expression(NodeT& n, Fn&& fn) {
    std::visit([&](auto& a) {
        using A = std::decay_t<decltype(a)>;
        auto all = [&](auto&... fields) { (fn(fields), ...); };
        if constexpr (std::is_same_v<A, PathAttrs>) all(a.d);
        else if constexpr (std::is_same_v<A, PartAttrs> ||
                           std::is_same_v<A, DefAttrs>)
            all(a.texture.scale_expr);
        else if constexpr (std::is_same_v<A, SketchAttrs>)
            all(a.origin_expr, a.rotation_expr, a.normal_expr);
        else if constexpr (std::is_same_v<A, GroupAttrs>) all(a.transform);
        else if constexpr (std::is_same_v<A, ExtrudeAttrs>)
            all(a.height_expr, a.scale_expr, a.draft_expr, a.direction_expr);
        else if constexpr (std::is_same_v<A, RevolveAttrs>)
            all(a.angle_expr, a.segments_expr);
        else if constexpr (std::is_same_v<A, HelixAttrs>)
            all(a.radius_expr, a.pitch_expr, a.turns_expr, a.taper_expr);
        else if constexpr (std::is_same_v<A, CircleAttrs>)
            all(a.cx_expr, a.cy_expr, a.r_expr, a.segments_expr);
        else if constexpr (std::is_same_v<A, RectAttrs>)
            all(a.x_expr, a.y_expr, a.width_expr, a.height_expr, a.rx_expr,
                a.ry_expr);
        else if constexpr (std::is_same_v<A, FilletAttrs>) all(a.radius_expr);
        else if constexpr (std::is_same_v<A, ChamferAttrs>)
            all(a.distance_expr, a.angle_expr);
        else if constexpr (std::is_same_v<A, ShellAttrs>) all(a.thickness_expr);
        else if constexpr (std::is_same_v<A, CutAttrs>)
            all(a.angle_expr, a.miter_expr, a.bevel_expr);
        else if constexpr (std::is_same_v<A, ParamAttrs>) all(a.value_expr);
        else if constexpr (std::is_same_v<A, PortAttrs>)
            all(a.position_expr, a.normal_expr, a.up_expr);
        else if constexpr (std::is_same_v<A, PatternAttrs>)
            all(a.count_expr, a.spacing_expr, a.angle_expr);
        else if constexpr (std::is_same_v<A, ForAttrs>)
            all(a.from_expr, a.to_expr, a.steps_expr, a.values);
        else if constexpr (std::is_same_v<A, InstanceAttrs>)
            for (auto& kv : a.param_overrides) fn(kv.second);
    }, n.attrs);
}

// Call `fn(std::string&)` on every name of `n` that a loop may build.
template <typename NodeT, typename Fn>
void for_each_name(NodeT& n, Fn&& fn) {
    if (auto* a = std::get_if<InstanceAttrs>(&n.attrs)) {
        fn(a->id); fn(a->at); fn(a->port);
    } else if (auto* a = std::get_if<GroupAttrs>(&n.attrs)) {
        fn(a->id);
    } else if (auto* a = std::get_if<PortAttrs>(&n.attrs)) {
        fn(a->name);
    } else if (auto* a = std::get_if<ConnectAttrs>(&n.attrs)) {
        fn(a->a); fn(a->b);
    }
}

}  // namespace cadml::compile::detail
