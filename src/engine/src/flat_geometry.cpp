// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include "flat_geometry.hpp"
#include "flat_edge_topology.hpp"
#include "flat_modifier_tolerances.hpp"

#include <manifold/manifold.h>
#include <manifold/polygon.h>
#include <numeric>
#include <tuple>
#include <clipper2/clipper.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace cadml::engine::detail {

namespace {

constexpr double kPi = 3.14159265358979323846;

// Append a triangle with vertices a/b/c (each pre-pushed to vertices),
// recording the source node for attribution.
void emit_triangle(FlatMesh& m,
                    std::uint32_t a, std::uint32_t b, std::uint32_t c,
                    std::uint32_t source_node)
{
    m.indices.push_back(a);
    m.indices.push_back(b);
    m.indices.push_back(c);
    m.triangle_node.push_back(source_node);
}

// Turn a closed mesh the right way out: with outward faces the volume
// enclosed is positive.
void face_outward(FlatMesh& m) {
    if (m.vertices.empty()) return;
    // Measured from a point on the mesh, so that a part far from the
    // origin loses no precision.
    const Vec3 o = m.vertices.front();
    double volume = 0;
    for (std::size_t i = 0; i + 2 < m.indices.size(); i += 3) {
        const Vec3 a = m.vertices[m.indices[i]] - o;
        const Vec3 b = m.vertices[m.indices[i + 1]] - o;
        const Vec3 c = m.vertices[m.indices[i + 2]] - o;
        volume += a.dot(b.cross(c));
    }
    if (volume >= 0) return;
    for (std::size_t i = 0; i + 2 < m.indices.size(); i += 3) {
        std::swap(m.indices[i + 1], m.indices[i + 2]);
    }
}

}  // namespace

// ─── is_convex ─────────────────────────────────────────────────────────

bool is_convex(const Polygon2D& p) {
    const auto N = p.points.size();
    if (N < 3) return true;        // degenerate, no caller cares
    int sign = 0;                  // 0 = unset; +1 / -1 once seen
    constexpr double kEps = 1e-9;
    for (std::size_t i = 0; i < N; ++i) {
        const Vec2 a = p.points[i];
        const Vec2 b = p.points[(i + 1) % N];
        const Vec2 c = p.points[(i + 2) % N];
        const Vec2 ab = b - a;
        const Vec2 bc = c - b;
        const double z = ab.cross(bc);
        if (std::abs(z) < kEps) continue;        // collinear — skip
        const int s = (z > 0) ? +1 : -1;
        if (sign == 0)        sign = s;
        else if (sign != s)   return false;       // sign flip = concave
    }
    return true;
}

// ─── ensure_ccw ──────────────────────────────────────────────────────
//
// Compute the signed area; if the polygon is CW (negative area),
// reverse it in place so it's CCW. Both extrude_linear's side-face
// emission AND triangulate_polygon's ear test require CCW input.
//
// Why this matters in practice: a polygon authored in SVG mental
// space (y-down) is CW in CADML's y-up math semantics. Without
// canonicalising, ear-clipping bails (every vertex looks reflex)
// and side faces emit inward-facing triangles. Cheap O(N) check
// + a vector reverse — runs once per profile.

double polygon_signed_area(const Polygon2D& p) {
    double a = 0;
    const auto N = p.points.size();
    for (std::size_t i = 0; i < N; ++i) {
        const auto& v0 = p.points[i];
        const auto& v1 = p.points[(i + 1) % N];
        a += v0.x * v1.y - v1.x * v0.y;
    }
    return a * 0.5;
}

void ensure_ccw(Polygon2D& p) {
    if (p.points.size() < 3) return;
    // The first point stays first: the sections of a loft are joined
    // point by point.
    if (polygon_signed_area(p) < 0) {
        std::reverse(p.points.begin() + 1, p.points.end());
    }
}

// ─── triangulate_polygon ──────────────────────────────────────────────
//
// The kernel's ear clipping: it takes a profile of any size in good time,
// and gives a closed cap even for one that touches or crosses itself.

std::vector<std::array<std::uint32_t, 3>>
triangulate_polygon(const Polygon2D& poly) {
    std::vector<std::array<std::uint32_t, 3>> out;
    if (poly.points.size() < 3) return out;

    manifold::SimplePolygon outline;
    outline.reserve(poly.points.size());
    for (const auto& p : poly.points) outline.push_back({ p.x, p.y });
    const auto triangles = manifold::Triangulate({ outline });
    out.reserve(triangles.size());
    for (const auto& t : triangles) {
        out.push_back({ static_cast<std::uint32_t>(t[0]),
                        static_cast<std::uint32_t>(t[1]),
                        static_cast<std::uint32_t>(t[2]) });
    }
    return out;
}

// ─── tessellate_rect ───────────────────────────────────────────────────

Polygon2D tessellate_rect(double x, double y, double width, double height,
                            double rx, double ry, int corner_segments)
{
    Polygon2D p;
    if (width <= 0 || height <= 0) return p;

    // Clamp rx/ry to half the relevant edge so adjacent corners
    // don't overlap and produce a self-intersecting polygon. SVG-ish
    // semantics: ry==0 mirrors rx (a single-radius rounded rect).
    if (ry <= 0) ry = rx;
    rx = std::max(0.0, std::min(rx, width  * 0.5));
    ry = std::max(0.0, std::min(ry, height * 0.5));

    // Sharp corners: emit the bare 4-vertex rectangle so output
    // stays byte-identical across runs.
    if (rx == 0 && ry == 0) {
        p.points.push_back({ x,         y         });
        p.points.push_back({ x + width, y         });
        p.points.push_back({ x + width, y + height});
        p.points.push_back({ x,         y + height});
        return p;
    }

    // Rounded: emit `corner_segments` arc points per corner. Each
    // corner sweeps 90°; the four corners together close the path.
    // Order is CCW: bottom-right → top-right → top-left → bottom-left.
    if (corner_segments < 1) corner_segments = kRectCornerSegments;
    const int steps = corner_segments;
    p.points.reserve(steps * 4);

    const double eps = 1e-9 * std::max(width, height);
    auto same = [eps](const Vec2& a, const Vec2& b) {
        return std::abs(a.x - b.x) <= eps && std::abs(a.y - b.y) <= eps;
    };
    auto arc = [&](double cx, double cy, double a0) {
        // Quarter-arc starting at angle a0, sweeping +π/2 CCW.
        for (int i = 0; i <= steps; ++i) {
            const double t = a0 + (kPi * 0.5) * (double(i) / double(steps));
            const Vec2 q{ cx + rx * std::cos(t), cy + ry * std::sin(t) };
            // Fully round ends leave no straight edge between two arcs,
            // so they meet at one point. A repeated point makes the
            // extruded solid non-manifold; keep one.
            if (!p.points.empty() && same(p.points.back(), q)) continue;
            p.points.push_back(q);
        }
    };

    arc(x + width  - rx, y          + ry, -kPi * 0.5);  // bottom-right
    arc(x + width  - rx, y + height - ry,  0.0);        // top-right
    arc(x          + rx, y + height - ry,  kPi * 0.5);  // top-left
    arc(x          + rx, y          + ry,  kPi);        // bottom-left
    if (p.points.size() > 1 && same(p.points.front(), p.points.back())) {
        p.points.pop_back();
    }
    return p;
}

// ─── tessellate_circle ────────────────────────────────────────────────

int curve_segments(double radius, double tolerance) {
    // A regular polygon of n sides inside a circle of radius r is at most
    // r * (1 - cos(pi / n)) away from it.
    double n = kCurveSegmentsMax;
    if (radius > tolerance && tolerance > 0) {
        n = std::min(n, std::ceil(kPi / std::acos(1.0 - tolerance / radius)));
    } else if (tolerance > 0) {
        n = kCircleSegmentsMin;
    }
    // A multiple of four puts a point on each axis, so a circle is as wide
    // as it is tall.
    return std::clamp(static_cast<int>(std::ceil(n / 4)) * 4,
                      kCircleSegmentsMin, kCurveSegmentsMax);
}

Polygon2D tessellate_circle(double cx, double cy, double radius,
                              int segments)
{
    Polygon2D p;
    if (radius <= 0) return p;

    // Adaptive default: pick `segments` so the maximum chord-to-arc
    // deviation (sagitta) stays below kCircleSagitta. For a regular
    // N-gon inscribed in a circle of radius r, sagitta s satisfies
    // s = r * (1 − cos(π/N)), so
    //   N >= π / acos(1 − s/r).
    // Clamp to [kMinSegments, kMaxSegments] so tiny radii don't slip
    // below a usable triangle count and very large radii don't
    // explode the mesh. The tolerance is expressed in the document's
    // OWN coordinate units: CADML's `units` declaration is a pure label
    // and triggers no internal scaling (see docs/spec/coordinate-system.md),
    // so a `units in` document tessellates to 0.005 *inch*, not 0.005 mm.
    // The worked figures below assume the common `units mm` case.
    // Sagitta tolerance picked so faceting is invisible at typical
    // viewer zoom. 0.005 gives N=64 at r=4 (a typical M8 shank in mm),
    // N=89 at r=8, and saturates the clamp around r=80. The bound lives
    // in geometry coordinates, not pixels, because CADML is a CAD format
    // — tessellation is a property of the geometry, not of any display.
    // Rendering quality and triangle budget are different concerns from
    // "is this circle round enough to act like a circle in downstream
    // booleans."
    constexpr double kCircleSagitta = 0.005;  // document units (units is a pure label)
    constexpr int    kMinSegments   = 8;
    constexpr int    kMaxSegments   = 256;
    int seg = segments;
    if (seg <= 0) {
        if (radius <= kCircleSagitta) {
            seg = kMinSegments;
        } else {
            const double cos_arg = 1.0 - kCircleSagitta / radius;
            const double n = kPi / std::acos(cos_arg);
            seg = static_cast<int>(std::ceil(n));
        }
        if (seg < kMinSegments) seg = kMinSegments;
        if (seg > kMaxSegments) seg = kMaxSegments;
    }
    if (seg < 3) return p;

    p.points.reserve(seg);
    for (int i = 0; i < seg; ++i) {
        const double t = (2.0 * kPi * i) / seg;
        p.points.push_back({ cx + radius * std::cos(t),
                              cy + radius * std::sin(t) });
    }
    return p;
}

// ─── tessellate_path ──────────────────────────────────────────────────
//
// Curves are cut into straight pieces by halving them until each piece is
// within the tolerance of its chord; arcs are first turned into cubics of
// at most a quarter turn.

namespace {

bool is_path_separator(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ',';
}

// Read one number at `pos`, after any separators. As in SVG a number ends
// where it can go no further, so `.5.5` is 0.5 and 0.5 and `1-2` is 1 and
// -2. On failure `pos` stays at the text that is not a number.
std::optional<double> next_number(std::string_view s, std::size_t& pos) {
    const auto is_digit = [&](std::size_t i) {
        return i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]));
    };
    while (pos < s.size() && is_path_separator(s[pos])) ++pos;

    std::size_t end = pos;
    if (end < s.size() && (s[end] == '-' || s[end] == '+')) ++end;
    const std::size_t digits = end;
    while (is_digit(end)) ++end;
    if (end < s.size() && s[end] == '.') {
        ++end;
        while (is_digit(end)) ++end;
    }
    if (end == digits || (end == digits + 1 && s[digits] == '.')) {
        return std::nullopt;
    }
    if (end < s.size() && (s[end] == 'e' || s[end] == 'E')) {
        std::size_t exp = end + 1;
        if (exp < s.size() && (s[exp] == '-' || s[exp] == '+')) ++exp;
        if (is_digit(exp)) {
            while (is_digit(exp)) ++exp;
            end = exp;
        }
    }
    const auto value = cadml::parse_double_strict(s.substr(pos, end - pos));
    if (value) pos = end;
    return value;
}

// Adaptive flattening of a cubic Bezier from (x0,y0) to (x3,y3) with
// control points (x1,y1) and (x2,y2). Recursive de Casteljau split:
// if both control points are within the tolerance of the chord (p0→p3),
// emit the endpoint as a polyline vertex; otherwise split at t=0.5 and
// recurse on both halves.
// Add a point to an outline while the path has `room` for one.
void add_point(Polygon2D& poly, Vec2 p, std::size_t& room) {
    if (room == 0) return;
    --room;
    poly.points.push_back(p);
}

void flatten_cubic(Polygon2D& poly, std::size_t& room,
                    double x0, double y0,
                    double x1, double y1,
                    double x2, double y2,
                    double x3, double y3,
                    const CurveAccuracy& accuracy, int depth)
{
    if (room == 0) return;
    // Perpendicular distance from a point to the chord (p0, p3).
    // For degenerate chords (p0 == p3) fall back to distance from p0
    // so a tight loop still flattens.
    const double chx = x3 - x0, chy = y3 - y0;
    const double chord_len2 = chx * chx + chy * chy;
    auto perp_dist = [&](double px, double py) {
        if (chord_len2 < 1e-24) {
            const double dx = px - x0, dy = py - y0;
            return std::sqrt(dx * dx + dy * dy);
        }
        const double cross = (px - x0) * chy - (py - y0) * chx;
        return std::abs(cross) / std::sqrt(chord_len2);
    };

    if (depth >= accuracy.max_depth ||
        (perp_dist(x1, y1) < accuracy.tolerance &&
         perp_dist(x2, y2) < accuracy.tolerance))
    {
        add_point(poly, { x3, y3 }, room);
        return;
    }

    // De Casteljau split at t = 0.5.
    const double m01x = (x0 + x1) * 0.5,  m01y = (y0 + y1) * 0.5;
    const double m12x = (x1 + x2) * 0.5,  m12y = (y1 + y2) * 0.5;
    const double m23x = (x2 + x3) * 0.5,  m23y = (y2 + y3) * 0.5;
    const double m012x  = (m01x + m12x) * 0.5,  m012y  = (m01y + m12y) * 0.5;
    const double m123x  = (m12x + m23x) * 0.5,  m123y  = (m12y + m23y) * 0.5;
    const double m0123x = (m012x + m123x) * 0.5, m0123y = (m012y + m123y) * 0.5;

    flatten_cubic(poly, room, x0,     y0,     m01x,  m01y,
                  m012x, m012y, m0123x, m0123y, accuracy, depth + 1);
    flatten_cubic(poly, room, m0123x, m0123y, m123x, m123y,
                  m23x,  m23y,  x3,     y3,     accuracy, depth + 1);
}

// Flatten a quadratic by promoting it to a cubic. The standard
// degree-elevation formula: cubic control points c1, c2 are
// 2/3 of the way from each endpoint toward the quadratic's lone
// control point. The cubic and quadratic trace identical curves;
// reusing flatten_cubic keeps the subdivision logic in one place.
void flatten_quadratic(Polygon2D& poly, std::size_t& room,
                        double x0, double y0,
                        double x1, double y1,    // quad control point
                        double x2, double y2,
                        const CurveAccuracy& accuracy)
{
    const double c1x = x0 + (2.0 / 3.0) * (x1 - x0);
    const double c1y = y0 + (2.0 / 3.0) * (y1 - y0);
    const double c2x = x2 + (2.0 / 3.0) * (x1 - x2);
    const double c2y = y2 + (2.0 / 3.0) * (y1 - y2);
    flatten_cubic(poly, room, x0, y0, c1x, c1y, c2x, c2y, x2, y2, accuracy, 0);
}

// Flatten an elliptical arc per SVG 1.1 appendix B.2.4. Endpoint
// parameterization → centre parameterization → segmented cubic
// approximation (≤ 90° per cubic, k = 4/3 * tan(angle/4) offset).
// Each cubic runs through flatten_cubic for actual line emission.
//
// Out-of-spec inputs are degraded gracefully:
//   * rx == 0 or ry == 0 → emit a straight line (per SVG spec).
//   * end == start → no-op (per SVG spec).
//   * |radii| too small to span the chord → scale up uniformly
//     (also per SVG spec).
void flatten_arc(Polygon2D& poly, std::size_t& room,
                  double x0, double y0,
                  double rx, double ry, double phi_deg,
                  bool large_arc, bool sweep,
                  double x1, double y1,
                  const CurveAccuracy& accuracy)
{
    if (std::abs(x1 - x0) < 1e-12 && std::abs(y1 - y0) < 1e-12) return;
    rx = std::abs(rx);
    ry = std::abs(ry);
    if (rx < 1e-12 || ry < 1e-12) {
        add_point(poly, { x1, y1 }, room);
        return;
    }

    const double phi = phi_deg * (kPi / 180.0);
    const double cos_phi = std::cos(phi);
    const double sin_phi = std::sin(phi);

    // Step 1: compute (x1', y1') — start point in rotated/translated frame.
    const double dx = (x0 - x1) * 0.5;
    const double dy = (y0 - y1) * 0.5;
    const double x1p =  cos_phi * dx + sin_phi * dy;
    const double y1p = -sin_phi * dx + cos_phi * dy;

    // Step 2: ensure the radii are big enough to span the chord. If
    // the implicit lambda (ratio test) exceeds 1, scale rx/ry up so
    // they exactly fit (SVG appendix B.2.5).
    double lambda = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry);
    if (lambda > 1.0) {
        const double s = std::sqrt(lambda);
        rx *= s;
        ry *= s;
    }

    // Step 3: compute (cx', cy') — centre in rotated/translated frame.
    const double rx2 = rx * rx, ry2 = ry * ry;
    const double x1p2 = x1p * x1p, y1p2 = y1p * y1p;
    const double sign = (large_arc == sweep) ? -1.0 : 1.0;
    const double num = std::max(0.0,
        rx2 * ry2 - rx2 * y1p2 - ry2 * x1p2);
    const double den = rx2 * y1p2 + ry2 * x1p2;
    const double coeff = sign * std::sqrt(den > 1e-24 ? num / den : 0.0);
    const double cxp =  coeff * (rx * y1p) / ry;
    const double cyp = -coeff * (ry * x1p) / rx;

    // Step 4: map centre back to original coordinate system.
    const double cx = cos_phi * cxp - sin_phi * cyp + (x0 + x1) * 0.5;
    const double cy = sin_phi * cxp + cos_phi * cyp + (y0 + y1) * 0.5;

    // Step 5: compute start angle θ1 and angle delta Δθ.
    auto angle = [](double ux, double uy, double vx, double vy) {
        const double dot = ux * vx + uy * vy;
        const double len = std::sqrt((ux*ux + uy*uy) * (vx*vx + vy*vy));
        const double cos_a = std::clamp(dot / (len > 1e-24 ? len : 1.0),
                                          -1.0, 1.0);
        const double cross = ux * vy - uy * vx;
        return std::acos(cos_a) * (cross < 0 ? -1.0 : 1.0);
    };
    const double v1x = (x1p - cxp) / rx;
    const double v1y = (y1p - cyp) / ry;
    const double v2x = (-x1p - cxp) / rx;
    const double v2y = (-y1p - cyp) / ry;
    double theta1 = angle(1.0, 0.0, v1x, v1y);
    double dtheta = angle(v1x, v1y, v2x, v2y);
    if (!sweep && dtheta > 0)        dtheta -= 2 * kPi;
    else if ( sweep && dtheta < 0)   dtheta += 2 * kPi;

    if (accuracy.true_arcs) {
        const double turn = std::abs(dtheta) / (2 * kPi);
        const int steps = std::max(1, static_cast<int>(std::ceil(
            turn * curve_segments(std::max(rx, ry), accuracy.tolerance))));
        for (int i = 1; i < steps; ++i) {
            const double t = theta1 + dtheta * i / steps;
            add_point(poly, {
                cx + cos_phi * rx * std::cos(t) - sin_phi * ry * std::sin(t),
                cy + sin_phi * rx * std::cos(t) + cos_phi * ry * std::sin(t) },
                room);
        }
        add_point(poly, { x1, y1 }, room);
        return;
    }

    // Step 6: split the arc into ≤ 90° segments and emit each as a
    // cubic Bezier approximation. The k-coefficient comes from the
    // standard "two-control-point cubic approximating a circular
    // arc" formula: 4/3 * tan(angle/4).
    const int n_seg = std::max(1,
        static_cast<int>(std::ceil(std::abs(dtheta) / (kPi * 0.5))));
    const double seg_dtheta = dtheta / n_seg;
    const double k = (4.0 / 3.0) * std::tan(seg_dtheta * 0.25);

    auto eval_arc = [&](double theta) {
        const double cos_t = std::cos(theta), sin_t = std::sin(theta);
        return std::pair<double, double>{
            cx + cos_phi * rx * cos_t - sin_phi * ry * sin_t,
            cy + sin_phi * rx * cos_t + cos_phi * ry * sin_t
        };
    };
    auto eval_arc_tangent = [&](double theta) {
        // Derivative of the parametric arc equation.
        const double cos_t = std::cos(theta), sin_t = std::sin(theta);
        return std::pair<double, double>{
            -cos_phi * rx * sin_t - sin_phi * ry * cos_t,
            -sin_phi * rx * sin_t + cos_phi * ry * cos_t
        };
    };

    for (int i = 0; i < n_seg; ++i) {
        const double t_a = theta1 + seg_dtheta * i;
        const double t_b = theta1 + seg_dtheta * (i + 1);
        const auto [pa_x, pa_y] = eval_arc(t_a);
        const auto [pb_x, pb_y] = eval_arc(t_b);
        const auto [ta_x, ta_y] = eval_arc_tangent(t_a);
        const auto [tb_x, tb_y] = eval_arc_tangent(t_b);
        flatten_cubic(poly, room,
            pa_x,             pa_y,
            pa_x + k * ta_x,  pa_y + k * ta_y,
            pb_x - k * tb_x,  pb_y - k * tb_y,
            pb_x,             pb_y,
            accuracy, 0);
    }
}

}  // namespace

PathOutlines tessellate_path(std::string_view d, const CurveAccuracy& accuracy) {
    PathOutlines out;
    Polygon2D* poly = nullptr;      // the outline being drawn
    char cmd = 0;                   // current command letter (case preserved)
    bool closed = false;            // the last command was Z
    double pen_x = 0, pen_y = 0;
    double start_x = 0, start_y = 0;

    // Smooth-curve state: S/s reflects last_cubic_ctrl across the
    // current pen position; T/t does the same for last_quad_ctrl.
    // When the previous command WASN'T a matching curve, the
    // reflection point coincides with the pen position (per SVG).
    double last_cubic_ctrl_x = 0, last_cubic_ctrl_y = 0;
    double last_quad_ctrl_x  = 0, last_quad_ctrl_y  = 0;
    bool last_was_cubic = false;
    bool last_was_quad  = false;

    // One more than the path may have, so that none left means too many.
    std::size_t room = accuracy.max_points + 1;

    std::size_t pos = 0;
    const auto skip_separators = [&] {
        while (pos < d.size() && is_path_separator(d[pos])) ++pos;
    };
    // The text at `pos`, for a message.
    const auto token = [&] {
        std::size_t end = pos;
        while (end < d.size() && end < pos + 16 && !is_path_separator(d[end])) {
            ++end;
        }
        return "`" + std::string(d.substr(pos, end - pos)) + "` at character " +
               std::to_string(pos + 1);
    };
    const auto begin_outline = [&](double x, double y) {
        poly = &out.outlines.emplace_back();
        add_point(*poly, { x, y }, room);
        pen_x = start_x = x;
        pen_y = start_y = y;
    };
    const auto line_to = [&](double x, double y) {
        add_point(*poly, { x, y }, room);
        pen_x = x;
        pen_y = y;
    };
    // Read the `count` numbers of the current command. The two flags of
    // an arc are single digits that need no separator.
    double arg[7];
    const auto read_args = [&](int count) {
        for (int i = 0; i < count; ++i) {
            std::optional<double> v;
            if ((cmd == 'A' || cmd == 'a') && (i == 3 || i == 4)) {
                skip_separators();
                if (pos < d.size() && (d[pos] == '0' || d[pos] == '1')) {
                    v = d[pos++] - '0';
                }
            } else {
                v = next_number(d, pos);
            }
            if (!v) {
                skip_separators();
                out.error = std::string("command `") + cmd + "` needs " +
                    std::to_string(count) + " numbers, but " +
                    (pos < d.size() ? "has " + token() : "the path ends") +
                    " in place of number " + std::to_string(i + 1);
                return false;
            }
            arg[i] = *v;
        }
        return true;
    };

    // An outline of three points or more that was left without Z.
    const auto left_open = [&] {
        return poly && !closed && poly->points.size() >= 3;
    };

    while (out.error.empty()) {
        if (room == 0) {
            out.too_many = true;
            out.outlines.clear();
            return out;
        }
        skip_separators();
        if (pos >= d.size()) break;

        if (std::isalpha(static_cast<unsigned char>(d[pos]))) {
            if (std::string_view("MmLlHhVvCcSsQqTtAaZz").find(d[pos]) ==
                std::string_view::npos) {
                out.error = std::string("unknown command `") + d[pos] +
                            "` at character " + std::to_string(pos + 1) +
                            "; the commands are M L H V C S Q T A Z";
                break;
            }
            cmd = d[pos++];
            if (cmd == 'Z' || cmd == 'z') {
                if (!poly) {
                    out.error = "the path must start with M, not Z";
                    break;
                }
                pen_x = start_x;
                pen_y = start_y;
                closed = true;
                last_was_cubic = last_was_quad = false;
                continue;
            }
        } else if (closed) {
            out.error = "numbers after Z need a command: " + token();
            break;
        }
        const bool move = cmd == 'M' || cmd == 'm';
        if (!poly && !move) {
            out.error = "the path must start with M, not " +
                        (cmd ? std::string(1, cmd) : token());
            break;
        }
        // After Z the next outline starts where the closed one did.
        if (closed && !move) begin_outline(start_x, start_y);
        if (move && left_open()) out.open = true;
        closed = false;

        const bool relative = std::islower(static_cast<unsigned char>(cmd)) != 0;
        const double rx0 = relative ? pen_x : 0.0;
        const double ry0 = relative ? pen_y : 0.0;
        bool cubic = false, quad = false;

        switch (cmd) {
            case 'M': case 'm':
                if (!read_args(2)) break;
                begin_outline(rx0 + arg[0], ry0 + arg[1]);
                // Further pairs after an M are lines.
                cmd = (cmd == 'M') ? 'L' : 'l';
                break;
            case 'L': case 'l':
                if (!read_args(2)) break;
                line_to(rx0 + arg[0], ry0 + arg[1]);
                break;
            case 'H': case 'h':
                if (!read_args(1)) break;
                line_to(rx0 + arg[0], pen_y);
                break;
            case 'V': case 'v':
                if (!read_args(1)) break;
                line_to(pen_x, ry0 + arg[0]);
                break;
            case 'C': case 'c':
            case 'S': case 's': {
                const bool smooth = cmd == 'S' || cmd == 's';
                if (!read_args(smooth ? 4 : 6)) break;
                const double* a = arg;
                // Smooth: the first control point mirrors the previous
                // cubic's last one, or is the pen after any other command.
                double x1 = last_was_cubic ? 2 * pen_x - last_cubic_ctrl_x : pen_x;
                double y1 = last_was_cubic ? 2 * pen_y - last_cubic_ctrl_y : pen_y;
                if (!smooth) {
                    x1 = rx0 + a[0];
                    y1 = ry0 + a[1];
                    a += 2;
                }
                const double x2 = rx0 + a[0], y2 = ry0 + a[1];
                const double x3 = rx0 + a[2], y3 = ry0 + a[3];
                flatten_cubic(*poly, room, pen_x, pen_y, x1, y1, x2, y2,
                              x3, y3, accuracy, 0);
                pen_x = x3; pen_y = y3;
                last_cubic_ctrl_x = x2; last_cubic_ctrl_y = y2;
                cubic = true;
                break;
            }
            case 'Q': case 'q':
            case 'T': case 't': {
                const bool smooth = cmd == 'T' || cmd == 't';
                if (!read_args(smooth ? 2 : 4)) break;
                const double* a = arg;
                double x1 = last_was_quad ? 2 * pen_x - last_quad_ctrl_x : pen_x;
                double y1 = last_was_quad ? 2 * pen_y - last_quad_ctrl_y : pen_y;
                if (!smooth) {
                    x1 = rx0 + a[0];
                    y1 = ry0 + a[1];
                    a += 2;
                }
                const double x2 = rx0 + a[0], y2 = ry0 + a[1];
                flatten_quadratic(*poly, room, pen_x, pen_y, x1, y1, x2, y2,
                                  accuracy);
                pen_x = x2; pen_y = y2;
                last_quad_ctrl_x = x1; last_quad_ctrl_y = y1;
                quad = true;
                break;
            }
            default: {  // A, a
                if (!read_args(7)) break;
                const double x1 = rx0 + arg[5], y1 = ry0 + arg[6];
                flatten_arc(*poly, room, pen_x, pen_y, arg[0], arg[1], arg[2],
                            arg[3] != 0, arg[4] != 0, x1, y1, accuracy);
                pen_x = x1; pen_y = y1;
                break;
            }
        }
        last_was_cubic = cubic;
        last_was_quad  = quad;
    }

    if (left_open()) out.open = true;

    // Drop a point that repeats the one before it, and a last point that
    // repeats the first: a curve that returns to the start, or the seam
    // between two generated segments. They would leave zero-area triangles
    // and stop the cap triangulation. Only points that differ by rounding
    // are the same: a profile drawn in metres has real ones a micrometre
    // apart.
    Vec2 lo{ 0, 0 }, hi{ 0, 0 };
    if (!out.outlines.empty()) lo = hi = out.outlines.front().points.front();
    for (const auto& outline : out.outlines) {
        for (const auto& p : outline.points) {
            lo = { std::min(lo.x, p.x), std::min(lo.y, p.y) };
            hi = { std::max(hi.x, p.x), std::max(hi.y, p.y) };
        }
    }
    const double same_point = 1e-9 * std::max(hi.x - lo.x, hi.y - lo.y);
    const auto same = [&](Vec2 a, Vec2 b) {
        return std::abs(a.x - b.x) <= same_point &&
               std::abs(a.y - b.y) <= same_point;
    };
    for (auto& outline : out.outlines) {
        std::vector<Vec2> kept;
        kept.reserve(outline.points.size());
        for (const auto& p : outline.points) {
            if (kept.empty() || !same(p, kept.back())) kept.push_back(p);
        }
        if (kept.size() >= 2 && same(kept.front(), kept.back())) {
            kept.pop_back();
        }
        outline.points = std::move(kept);
    }
    // A move with nothing drawn after it, or a single line, encloses nothing.
    std::erase_if(out.outlines, [](const Polygon2D& outline) {
        return outline.points.size() < 3;
    });
    return out;
}

// ─── Outlines of one profile ──────────────────────────────────────────

namespace {

// Where outlines touch, their edges do not say whether they also cross
// there; the areas do. `outlines` has one that touches itself, or two that
// touch each other.
bool touching_outlines_cross(const std::vector<const Polygon2D*>& outlines) {
    // The clipping library works in whole numbers. Give it the outlines
    // about their middle and 2 across, to eight decimals.
    Vec2 lo = outlines.front()->points.front(), hi = lo;
    for (const auto* outline : outlines) {
        for (const auto& p : outline->points) {
            lo = { std::min(lo.x, p.x), std::min(lo.y, p.y) };
            hi = { std::max(hi.x, p.x), std::max(hi.y, p.y) };
        }
    }
    const Vec2 middle = (lo + hi) * 0.5;
    const double unit = std::max(hi.x - lo.x, hi.y - lo.y) * 0.5;
    constexpr int kDecimals = 8;
    Clipper2Lib::PathsD paths;
    double length = 0;
    for (const auto* outline : outlines) {
        auto& path = paths.emplace_back();
        Vec2 last = outline->points.back();
        for (const auto& p : outline->points) {
            path.emplace_back((p.x - middle.x) / unit, (p.y - middle.y) / unit);
            length += std::hypot(p.x - last.x, p.y - last.y) / unit;
            last = p;
        }
    }
    const double rounding = 2e-8 * length;
    using Clipper2Lib::FillRule;
    if (paths.size() == 1) {
        // A loop drawn the other way round, or twice, counts otherwise in
        // the area of the outline than in that of what it encloses.
        const double enclosed = Clipper2Lib::Area(
            Clipper2Lib::Union(paths, FillRule::EvenOdd, kDecimals));
        return std::abs(std::abs(Clipper2Lib::Area(paths)) -
                        std::abs(enclosed)) > rounding;
    }
    // Two that do not cross are apart, or one lies inside the other.
    const double shared = std::abs(Clipper2Lib::Area(Clipper2Lib::Intersect(
        { paths[0] }, { paths[1] }, FillRule::EvenOdd, kDecimals)));
    const double smaller = std::min(std::abs(Clipper2Lib::Area(paths[0])),
                                    std::abs(Clipper2Lib::Area(paths[1])));
    return shared > rounding && smaller - shared > rounding;
}

}  // namespace

bool outlines_cross(const std::vector<Polygon2D>& outlines) {
    struct Edge {
        Vec2 a, b;
        double min_x, max_x;
        std::size_t outline, at;
    };
    std::vector<Edge> edges;
    double size = 0;
    for (std::size_t o = 0; o < outlines.size(); ++o) {
        const auto& points = outlines[o].points;
        const auto n = points.size();
        for (std::size_t i = 0; i < n; ++i) {
            const Vec2 a = points[i], b = points[(i + 1) % n];
            edges.push_back({ a, b, std::min(a.x, b.x), std::max(a.x, b.x), o, i });
            size = std::max({ size, std::abs(a.x), std::abs(a.y) });
        }
    }
    std::sort(edges.begin(), edges.end(),
              [](const Edge& p, const Edge& q) { return p.min_x < q.min_x; });

    // How far `p` is to the left of the line through `e`, times its length.
    // An end closer to the other edge than `near` only touches it.
    const double near = 1e-9 * size;
    const auto side = [&](const Edge& e, Vec2 p) {
        const Vec2 along = e.b - e.a;
        const double s = along.cross(p - e.a);
        return std::abs(s) <= near * std::hypot(along.x, along.y) ? 0.0 : s;
    };
    const auto neighbours = [&](const Edge& p, const Edge& q) {
        const auto n = outlines[p.outline].points.size();
        return p.outline == q.outline &&
               ((p.at + 1) % n == q.at || (q.at + 1) % n == p.at);
    };
    std::set<std::pair<std::size_t, std::size_t>> touching;
    for (std::size_t i = 0; i < edges.size(); ++i) {
        const Edge& p = edges[i];
        for (std::size_t j = i + 1;
             j < edges.size() && edges[j].min_x <= p.max_x + near; ++j) {
            const Edge& q = edges[j];
            if (std::min(q.a.y, q.b.y) > std::max(p.a.y, p.b.y) + near ||
                std::min(p.a.y, p.b.y) > std::max(q.a.y, q.b.y) + near) {
                continue;
            }
            const double pq = side(p, q.a) * side(p, q.b);
            const double qp = side(q, p.a) * side(q, p.b);
            if (pq < 0 && qp < 0) return true;
            if (pq <= 0 && qp <= 0 && !neighbours(p, q)) {
                touching.insert(std::minmax(p.outline, q.outline));
            }
        }
    }
    return std::any_of(touching.begin(), touching.end(), [&](const auto& pair) {
        std::vector<const Polygon2D*> both{ &outlines[pair.first] };
        if (pair.second != pair.first) both.push_back(&outlines[pair.second]);
        return touching_outlines_cross(both);
    });
}

std::vector<int> nesting_depths(const std::vector<Polygon2D>& outlines) {
    double size = 0;
    for (const auto& outline : outlines) {
        for (const auto& p : outline.points) {
            size = std::max({ size, std::abs(p.x), std::abs(p.y) });
        }
    }
    const double near = 1e-9 * size;
    // Where `p` is: 1 inside the outline, -1 outside, 0 on it. Even-odd
    // test of a ray from `p` towards +x.
    const auto side = [&](Vec2 p, const Polygon2D& outline) {
        bool in = false;
        const auto n = outline.points.size();
        for (std::size_t i = 0; i < n; ++i) {
            const Vec2 a = outline.points[i], b = outline.points[(i + 1) % n];
            const Vec2 ab = b - a, ap = p - a;
            const double along = ap.dot(ab), length_sq = ab.dot(ab);
            if (std::abs(ab.cross(ap)) <= near * std::sqrt(length_sq) &&
                along >= -near && along <= length_sq + near) {
                return 0;
            }
            if ((a.y > p.y) != (b.y > p.y) &&
                p.x < a.x + (b.x - a.x) * (p.y - a.y) / (b.y - a.y)) {
                in = !in;
            }
        }
        return in ? 1 : -1;
    };
    // Outlines may touch, so the place of one is that of the first of its
    // corners, or else of the middles of its edges, that is not on the
    // other. One that lies on the other all the way round is not inside.
    const auto inside = [&](const Polygon2D& inner, const Polygon2D& outer) {
        const auto n = inner.points.size();
        for (std::size_t i = 0; i < 2 * n; ++i) {
            const Vec2 p = i < n ? inner.points[i]
                : (inner.points[i - n] + inner.points[(i - n + 1) % n]) * 0.5;
            if (const int s = side(p, outer)) return s > 0;
        }
        return false;
    };
    std::vector<int> depths(outlines.size(), 0);
    for (std::size_t i = 0; i < outlines.size(); ++i) {
        for (std::size_t j = 0; j < outlines.size(); ++j) {
            if (i != j && inside(outlines[i], outlines[j])) ++depths[i];
        }
    }
    return depths;
}

// ─── extrude_linear ───────────────────────────────────────────────────
//
// Given a CCW polygon in the XY plane, sweep it +Z by `height` and
// close the top + bottom with ear-clipping triangulation. The
// triangulator handles convex AND concave profiles uniformly, so an
// L-bracket / U-channel / plus / chevron extrudes correctly without
// the centroid-fan crossing-triangles bug.
//
// Vertex layout (N = profile.points.size()):
//   [ 0    .. N-1   ] — bottom ring (z=0)
//   [ N    .. 2N-1  ] — top    ring (z=height)
//
// Per-vertex normals are computed lazily — set to zero here; a
// follow-up pass can normalize.

FlatMesh extrude_linear(const Polygon2D& profile_in,
                          double height,
                          std::uint32_t source_node)
{
    FlatMesh m;
    if (profile_in.empty() || height <= 0) return m;

    // Canonicalise winding so the ear-clipper and the side-face
    // emitter (which both assume CCW) work on user-authored CW
    // polygons too — particularly content from `<svg>` blocks
    // whose y-down semantics inverts winding.
    Polygon2D profile = profile_in;
    ensure_ccw(profile);

    const auto N = static_cast<std::uint32_t>(profile.points.size());

    // Vertex emission (bottom ring, then top ring).
    m.vertices.reserve(2 * N);
    m.normals.reserve(2 * N);
    for (const auto& p : profile.points) {
        m.vertices.push_back({ p.x, p.y, 0.0 });
        m.normals.push_back({ 0, 0, 0 });   // filled by follow-up pass
    }
    for (const auto& p : profile.points) {
        m.vertices.push_back({ p.x, p.y, height });
        m.normals.push_back({ 0, 0, 0 });
    }

    // Side faces — N quads, each split into 2 triangles. CCW from
    // outside the solid.
    for (std::uint32_t i = 0; i < N; ++i) {
        const auto j = (i + 1) % N;
        const auto b0 = i;
        const auto b1 = j;
        const auto t0 = i + N;
        const auto t1 = j + N;
        // (b0, b1, t1) and (b0, t1, t0) — outward CCW.
        emit_triangle(m, b0, b1, t1, source_node);
        emit_triangle(m, b0, t1, t0, source_node);
    }

    // Caps — ear-clip the profile once and emit the same triangulation
    // for both top and bottom. The triangulator returns CCW triangles
    // (matching the input orientation), so:
    //   • Top cap (z=height, faces +Z): emit triangles unchanged with
    //     indices shifted by +N to address the top ring.
    //   • Bottom cap (z=0, faces -Z): swap two indices to flip
    //     winding so the cap faces outward (-Z).
    const auto cap_tris = triangulate_polygon(profile);
    for (const auto& t : cap_tris) {
        // Bottom: (a, c, b) — flipped CCW so it's CW from +Z, CCW from -Z.
        emit_triangle(m, t[0], t[2], t[1], source_node);
        // Top: (a+N, b+N, c+N) — outward (+Z) CCW.
        emit_triangle(m, t[0] + N, t[1] + N, t[2] + N, source_node);
    }

    return m;
}

// ─── revolve ─────────────────────────────────────────────────────────
//
// Sample `profile` at `ring_count` angles between 0 and angle_deg,
// producing a 2D grid of vertices (ring × profile_index). Connect
// neighbouring grid cells with quad strips → triangles.
//
// For closed (angle ≈ 360) revolution the rings wrap (last == first
// is implicit; we don't duplicate it). For open revolution we cap
// each end with a fan triangulation of the rotated profile.
//
// All transforms use libcadml's Mat4 directly.

FlatMesh revolve(const Polygon2D& profile_in,
                  Vec3 axis,
                  double angle_deg,
                  int segments,
                  std::uint32_t source_node)
{
    FlatMesh m;
    if (profile_in.empty() || segments < 3) return m;

    // Canonicalise winding — same reason as extrude_linear.
    Polygon2D profile = profile_in;
    ensure_ccw(profile);

    // Treat angle ≥ 360° as a closed full revolution (mod 360).
    const bool closed = std::abs(angle_deg) >= 360.0 - 1e-9;
    const double effective_angle = closed ? 360.0 : angle_deg;

    // Scale segment count proportionally to angle (min 3).
    int ring_steps = closed
        ? segments
        : std::max(3, static_cast<int>(std::ceil(
              static_cast<double>(segments) * std::abs(effective_angle) / 360.0)));

    const auto P = static_cast<std::uint32_t>(profile.points.size());
    const std::uint32_t ring_count =
        closed ? static_cast<std::uint32_t>(ring_steps)
               : static_cast<std::uint32_t>(ring_steps + 1);

    // Place the 2D profile in a 3D plane before rotating. The
    // historic placement was always (p.x, p.y, 0): for axis ∈
    // {±X, ±Y} this puts profile.y on the rotation axis (because
    // either x or y is the rotation axis and that coordinate stays
    // fixed under rotation), so the existing axis="x" and axis="y"
    // tests are pinned to that convention. For axis ∈ {±Z}, however,
    // (p.x, p.y, 0) leaves both profile coords in the XY plane and
    // the rotation around Z just spins them in-place — the result
    // collapses to a flat disc instead of a swept body. Special-case
    // Z-dominant axes so profile.y maps to Z (along the axis).
    const bool z_axis_dominant =
        std::abs(axis.z) > std::abs(axis.x) &&
        std::abs(axis.z) > std::abs(axis.y);

    auto rotate_profile = [&](double angle) {
        const auto R = Mat4::rotation(angle, axis.x, axis.y, axis.z);
        std::vector<Vec3> ring;
        ring.reserve(P);
        for (const auto& p : profile.points) {
            const Vec3 base = z_axis_dominant
                ? Vec3{ p.x, 0.0, p.y }
                : Vec3{ p.x, p.y, 0.0 };
            ring.push_back(R.transform_point(base));
        }
        return ring;
    };

    // Emit ring vertices. Sample fraction is r/ring_steps for both
    // closed and open: closed uses ring_count == ring_steps so frac
    // ∈ [0, 1) and the wrap-around closes the surface; open uses
    // ring_count == ring_steps + 1 so frac ∈ [0, 1].
    m.vertices.reserve(static_cast<std::size_t>(ring_count) * P
                       + (closed ? 0 : 2));
    m.normals.reserve(m.vertices.capacity());
    for (std::uint32_t r = 0; r < ring_count; ++r) {
        const double frac =
            static_cast<double>(r) / static_cast<double>(ring_steps);
        const double angle = effective_angle * frac;
        const auto ring = rotate_profile(angle);
        for (const auto& v : ring) {
            m.vertices.push_back(v);
            m.normals .push_back({ 0, 0, 0 });
        }
    }

    // Side faces: connect ring r to ring r+1 (or r→0 if closed and
    // r is the last). Each ring step produces P quads × 2 triangles.
    //
    // The winding is right for a profile at x >= 0 turned the positive way
    // about +y or +z; face_outward() below corrects the other cases.
    const std::uint32_t last = closed ? ring_count : ring_count - 1;
    for (std::uint32_t r = 0; r < last; ++r) {
        const auto r_next = (r + 1) % ring_count;
        const auto base_a = r       * P;
        const auto base_b = r_next  * P;
        for (std::uint32_t i = 0; i < P; ++i) {
            const auto j = (i + 1) % P;
            const auto a0 = base_a + i;
            const auto a1 = base_a + j;
            const auto b0 = base_b + i;
            const auto b1 = base_b + j;
            emit_triangle(m, a0, b1, a1, source_node);
            emit_triangle(m, a0, b0, b1, source_node);
        }
    }

    // Open revolutions need start + end caps (the rotated profile,
    // fan-tessellated from its centroid). Closed surfaces already
    // wrap and need no caps.
    if (!closed) {
        // Triangulate the 2D profile once via ear-clipping and reuse
        // the index list for both end caps. The cap vertices already
        // exist as the first / last ring's points (rotated to angle 0
        // and `effective_angle` respectively) — we just connect them
        // with the right winding.
        const auto cap_tris = triangulate_polygon(profile);

        auto add_cap = [&](std::uint32_t ring_base, bool flip) {
            for (const auto& t : cap_tris) {
                if (flip) emit_triangle(m, ring_base + t[0],
                                            ring_base + t[2],
                                            ring_base + t[1], source_node);
                else      emit_triangle(m, ring_base + t[0],
                                            ring_base + t[1],
                                            ring_base + t[2], source_node);
            }
        };
        // Each cap runs along its ring the opposite way to the side
        // faces, so that every edge is shared once in each direction.
        add_cap(0, /*flip=*/false);
        add_cap((ring_count - 1) * P, /*flip=*/true);
    }

    face_outward(m);
    return m;
}

// ─── loft_polyhedral ─────────────────────────────────────────────────
//
// Connect a sequence of pre-positioned 3D rings (one per <sketch>
// section) into a closed solid with quad-strip side surfaces and
// ear-clipped caps. See header for the LoftSection contract.

FlatMesh loft_polyhedral(const std::vector<LoftSection>& sections_in,
                          std::uint32_t source_node)
{
    FlatMesh m;
    if (sections_in.size() < 2) return m;
    const auto P = static_cast<std::uint32_t>(sections_in[0].ring_3d.size());
    if (P < 3) return m;
    for (const auto& s : sections_in) {
        if (s.ring_3d.size() != P) return m;  // caller validates; defensive
    }

    // The loft's side-face winding (a0, a1, b1) gives outward normals
    // when the loft progresses in the +normal direction of the first
    // section's polygon (i.e. centroid_last - centroid_first has a
    // positive component along the section's face normal). When the
    // loft progresses backwards (decreasing Z, etc.), the same
    // winding gives INWARD normals and Manifold rejects the result
    // as non-manifold. Detect this and reverse the section order so
    // the loft always goes "forward" along the first ring's normal.
    auto ring_centroid = [](const std::vector<Vec3>& ring) {
        Vec3 c{ 0, 0, 0 };
        for (const auto& v : ring) c = c + v;
        return c * (1.0 / static_cast<double>(ring.size()));
    };
    auto polygon_normal_3d = [](const std::vector<Vec3>& ring) {
        // Newell's method: signed-area-weighted average of edge
        // crosses. Robust to non-planar polygons (handles small
        // numerical jitter without flipping sign).
        Vec3 n{ 0, 0, 0 };
        const auto N = ring.size();
        for (std::size_t i = 0; i < N; ++i) {
            const auto& a = ring[i];
            const auto& b = ring[(i + 1) % N];
            n.x += (a.y - b.y) * (a.z + b.z);
            n.y += (a.z - b.z) * (a.x + b.x);
            n.z += (a.x - b.x) * (a.y + b.y);
        }
        const double L = std::sqrt(n.x*n.x + n.y*n.y + n.z*n.z);
        if (L < 1e-12) return Vec3{ 0, 0, 1 };
        return Vec3{ n.x / L, n.y / L, n.z / L };
    };
    const Vec3 n0 = polygon_normal_3d(sections_in[0].ring_3d);
    const Vec3 c_first = ring_centroid(sections_in[0].ring_3d);
    const Vec3 c_last  = ring_centroid(sections_in.back().ring_3d);
    const Vec3 dir{ c_last.x - c_first.x,
                     c_last.y - c_first.y,
                     c_last.z - c_first.z };
    const double dir_dot_n0 = dir.x * n0.x + dir.y * n0.y + dir.z * n0.z;

    std::vector<LoftSection> sections;
    if (dir_dot_n0 < 0) {
        sections.assign(sections_in.rbegin(), sections_in.rend());
    } else {
        sections = sections_in;
    }

    // Emit ring vertices.
    m.vertices.reserve(static_cast<std::size_t>(sections.size()) * P);
    m.normals.reserve(m.vertices.capacity());
    for (const auto& s : sections) {
        for (const auto& v : s.ring_3d) {
            m.vertices.push_back(v);
            m.normals.push_back({ 0, 0, 0 });
        }
    }

    // Side faces: quad strip between consecutive rings, closest-
    // by-index pairing. Winding (a0, a1, b1) + (a0, b1, b0) matches
    // extrude_linear: a CCW 2D profile lifted through a sketch's
    // right/up frame produces a 3D polygon whose face normal is in
    // the +out-of-plane direction (e.g., +Z for plane=xy). The same
    // pattern that gives extrude its outward side-face normals
    // applies here. (Sweep_along_helix uses INVERTED winding because
    // its profile.y → +Z mapping flips handedness; the loft frame
    // maps profile.y → +up which preserves it.)
    for (std::size_t i = 0; i + 1 < sections.size(); ++i) {
        const std::uint32_t base_a = static_cast<std::uint32_t>(i)     * P;
        const std::uint32_t base_b = static_cast<std::uint32_t>(i + 1) * P;
        for (std::uint32_t v = 0; v < P; ++v) {
            const std::uint32_t w = (v + 1) % P;
            const std::uint32_t a0 = base_a + v;
            const std::uint32_t a1 = base_a + w;
            const std::uint32_t b0 = base_b + v;
            const std::uint32_t b1 = base_b + w;
            emit_triangle(m, a0, a1, b1, source_node);
            emit_triangle(m, a0, b1, b0, source_node);
        }
    }

    // Caps: triangulate each end's 2D profile, map indices to the
    // corresponding ring's vertex range, and pick winding so the
    // cap face normal aligns with -tangent (start) / +tangent (end).
    auto first_tri_normal = [&](std::uint32_t base,
                                 const std::array<std::uint32_t, 3>& tri) {
        const auto& a = m.vertices[base + tri[0]];
        const auto& b = m.vertices[base + tri[1]];
        const auto& c = m.vertices[base + tri[2]];
        return Vec3{
            (b.y - a.y) * (c.z - a.z) - (b.z - a.z) * (c.y - a.y),
            (b.z - a.z) * (c.x - a.x) - (b.x - a.x) * (c.z - a.z),
            (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)
        };
    };
    // ring_centroid + polygon_normal_3d are both already declared
    // above (used to determine loft direction). Reuse them here.
    // Tangent estimated from the centroid-to-centroid direction
    // between rings i and i+1 (or i-1 and i for the end cap).
    const Vec3 c0 = ring_centroid(sections[0].ring_3d);
    const Vec3 c1 = ring_centroid(sections[1].ring_3d);
    const Vec3 cN_prev = ring_centroid(sections[sections.size() - 2].ring_3d);
    const Vec3 cN      = ring_centroid(sections.back().ring_3d);
    const Vec3 tangent_start = (c1 - c0);          // points away from start
    const Vec3 tangent_end   = (cN - cN_prev);     // points away from end

    auto emit_cap = [&](std::uint32_t base,
                          const std::vector<std::array<std::uint32_t, 3>>& tris,
                          bool flip) {
        for (const auto& tri : tris) {
            if (flip) emit_triangle(m, base + tri[0], base + tri[2],
                                        base + tri[1], source_node);
            else      emit_triangle(m, base + tri[0], base + tri[1],
                                        base + tri[2], source_node);
        }
    };

    // Start cap.
    {
        const auto tris = triangulate_polygon(sections.front().profile_2d);
        if (!tris.empty()) {
            const auto cap_n_start = first_tri_normal(0, tris[0]);
            // Want cap_n_start to align with -tangent_start (face backward).
            const double dot = -(tangent_start.x * cap_n_start.x +
                                  tangent_start.y * cap_n_start.y +
                                  tangent_start.z * cap_n_start.z);
            emit_cap(0, tris, /*flip=*/dot < 0);
        }
    }
    // End cap.
    {
        const std::uint32_t base = static_cast<std::uint32_t>(sections.size() - 1) * P;
        const auto tris = triangulate_polygon(sections.back().profile_2d);
        if (!tris.empty()) {
            const auto ne = first_tri_normal(base, tris[0]);
            // Want ne to align with +tangent_end.
            const double dot = tangent_end.x * ne.x +
                                tangent_end.y * ne.y +
                                tangent_end.z * ne.z;
            emit_cap(base, tris, /*flip=*/dot < 0);
        }
    }
    return m;
}

// ─── sweep_along_helix ────────────────────────────────────────────────
//
// Helical sweep using the "axis-perpendicular" frame: profile.x maps
// to outward-radial, profile.y maps to +Z. Standard convention for
// thread modeling. See header for the full helix parameterization.

FlatMesh sweep_along_helix(const Polygon2D& profile_in,
                            double radius, double pitch,
                            double turns, double taper,
                            int direction_sign,
                            int segments_per_turn,
                            std::uint32_t source_node)
{
    FlatMesh m;
    if (profile_in.empty() || turns <= 0) return m;
    if (segments_per_turn < 4) segments_per_turn = 4;

    Polygon2D prof = profile_in;
    ensure_ccw(prof);
    const auto P = static_cast<std::uint32_t>(prof.points.size());
    if (P < 3) return m;

    const int n_samples = static_cast<int>(
        std::ceil(static_cast<double>(segments_per_turn) * turns)) + 1;
    if (n_samples < 2) return m;

    // Emit ring vertices. At each t, profile point (px, py) lands at
    //   ((r+px) cos θ, (r+px) sin θ, z + py)
    // where θ = 2π * t * direction_sign and (r, z) come from the helix.
    m.vertices.reserve(static_cast<std::size_t>(n_samples) * P);
    m.normals.reserve(m.vertices.capacity());
    for (int i = 0; i < n_samples; ++i) {
        const double t = turns *
            static_cast<double>(i) / static_cast<double>(n_samples - 1);
        const double theta = 2.0 * kPi * t * direction_sign;
        const double r_at_t = radius + taper * t;
        const double cos_th = std::cos(theta);
        const double sin_th = std::sin(theta);
        const double z_at_t = pitch * t;
        for (const auto& p : prof.points) {
            m.vertices.push_back({
                (r_at_t + p.x) * cos_th,
                (r_at_t + p.x) * sin_th,
                z_at_t + p.y
            });
            m.normals.push_back({ 0, 0, 0 });
        }
    }

    // Side faces: P quads × 2 triangles per ring step, (n_samples-1)
    // ring steps. Winding inverted relative to extrude_linear's
    // pattern: profile is CCW in 2D (interior on left of each edge),
    // and our mapping puts profile.x→radial-out, profile.y→+Z. The
    // resulting 3D polygon has face-normal -Y at theta=0 (opposite
    // of profile-2D's +Z normal because the X,Y,Z handedness flips
    // when y maps to Z). Side-face winding (a0, b1, a1) keeps the
    // 2D-outward direction outward in 3D.
    for (int i = 0; i + 1 < n_samples; ++i) {
        const std::uint32_t base_a = static_cast<std::uint32_t>(i)     * P;
        const std::uint32_t base_b = static_cast<std::uint32_t>(i + 1) * P;
        for (std::uint32_t v = 0; v < P; ++v) {
            const std::uint32_t w = (v + 1) % P;
            const std::uint32_t a0 = base_a + v;
            const std::uint32_t a1 = base_a + w;
            const std::uint32_t b0 = base_b + v;
            const std::uint32_t b1 = base_b + w;
            // A left-handed helix is the mirror image, so its faces are
            // wound the other way.
            if (direction_sign > 0) {
                emit_triangle(m, a0, b1, a1, source_node);
                emit_triangle(m, a0, b0, b1, source_node);
            } else {
                emit_triangle(m, a0, a1, b1, source_node);
                emit_triangle(m, a0, b1, b0, source_node);
            }
        }
    }

    // Caps — the profile is identical at start and end, just placed at
    // different frames. Triangulate once. Cap winding chosen by a
    // sign-test: the start cap should face -tangent, the end cap
    // should face +tangent. Because direction_sign and turns can flip
    // tangent orientation in non-trivial ways, we determine the
    // winding programmatically by comparing the candidate face's
    // normal against the cap's tangent direction.
    const auto cap_tris = triangulate_polygon(prof);
    if (cap_tris.empty()) return m;

    auto tangent_at = [&](double t) -> Vec3 {
        const double theta  = 2.0 * kPi * t * direction_sign;
        const double r_at_t = radius + taper * t;
        const Vec3 raw{
            taper * std::cos(theta)
                - r_at_t * std::sin(theta) * 2.0 * kPi * direction_sign,
            taper * std::sin(theta)
                + r_at_t * std::cos(theta) * 2.0 * kPi * direction_sign,
            pitch
        };
        const double L = std::sqrt(
            raw.x * raw.x + raw.y * raw.y + raw.z * raw.z);
        if (L < 1e-12) return { 0, 0, 1 };
        return { raw.x / L, raw.y / L, raw.z / L };
    };

    auto first_tri_normal = [&](std::uint32_t base) {
        const auto& tri = cap_tris[0];
        const auto& a = m.vertices[base + tri[0]];
        const auto& b = m.vertices[base + tri[1]];
        const auto& c = m.vertices[base + tri[2]];
        return Vec3{
            (b.y - a.y) * (c.z - a.z) - (b.z - a.z) * (c.y - a.y),
            (b.z - a.z) * (c.x - a.x) - (b.x - a.x) * (c.z - a.z),
            (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)
        };
    };

    auto emit_cap = [&](std::uint32_t base, bool flip) {
        for (const auto& tri : cap_tris) {
            if (flip) {
                emit_triangle(m, base + tri[0], base + tri[2],
                                  base + tri[1], source_node);
            } else {
                emit_triangle(m, base + tri[0], base + tri[1],
                                  base + tri[2], source_node);
            }
        }
    };

    // Start cap (at sample 0) — face should point -tangent_0.
    {
        const auto t0 = tangent_at(0.0);
        const auto n0 = first_tri_normal(0);
        // CCW-as-emitted gives n0; flip if dot(n0, -t0) < 0, i.e., if
        // n0 already aligns with -t0 we keep it, otherwise flip.
        const double dot = -(t0.x*n0.x + t0.y*n0.y + t0.z*n0.z);
        emit_cap(0, /*flip=*/dot < 0);
    }
    // End cap (at last sample) — face should point +tangent_end.
    {
        const auto te = tangent_at(turns);
        const std::uint32_t base = static_cast<std::uint32_t>(n_samples - 1) * P;
        const auto ne = first_tri_normal(base);
        const double dot = te.x*ne.x + te.y*ne.y + te.z*ne.z;
        emit_cap(base, /*flip=*/dot < 0);
    }

    return m;
}

// ─── boolean_combine ──────────────────────────────────────────────────
//
// Convert FlatMesh ↔ Manifold's MeshGL64 and apply Manifold's
// constructive solid geometry op. faceID round-trips triangle_node
// so source attribution survives boolean operations (per Manifold's
// spec, surviving triangles keep the faceID they entered with).

namespace {

manifold::MeshGL64 to_meshgl(const FlatMesh& mesh) {
    manifold::MeshGL64 gl;
    gl.numProp = 3;

    gl.vertProperties.reserve(mesh.vertices.size() * 3);
    for (const auto& v : mesh.vertices) {
        gl.vertProperties.push_back(v.x);
        gl.vertProperties.push_back(v.y);
        gl.vertProperties.push_back(v.z);
    }

    gl.triVerts.reserve(mesh.indices.size());
    for (const auto idx : mesh.indices) {
        gl.triVerts.push_back(static_cast<std::uint64_t>(idx));
    }

    // Always populate faceID — Manifold's contract is that faceID is
    // either empty (whole mesh) or has exactly numTri entries. Mixed
    // populated/unpopulated inputs across a Boolean call put Manifold
    // in an undocumented state; uniform population avoids that. When
    // the producer didn't fill triangle_node (or filled it with the
    // wrong count, which is a producer bug), pad with 0 — losing
    // attribution for that mesh but keeping Manifold happy.
    const auto ntri = mesh.triangle_count();
    gl.faceID.reserve(ntri);
    if (mesh.triangle_node.size() == ntri) {
        for (const auto src : mesh.triangle_node) {
            gl.faceID.push_back(static_cast<std::uint64_t>(src));
        }
    } else {
        gl.faceID.assign(ntri, 0);
    }

    // Per-vertex properties may have been duplicated to keep sharp
    // edges separate (extrude/revolve currently emit one vertex per
    // ring sample with zero normals — same position can repeat).
    // Manifold requires a manifold input topology, so collapse them.
    gl.Merge();
    return gl;
}

FlatMesh from_meshgl(const manifold::MeshGL64& gl, std::uint32_t fallback_node) {
    FlatMesh m;
    if (gl.numProp < 3) {
        // Defensive — Manifold's contract says numProp >= 3, but if
        // a future version returned otherwise we'd silently misread
        // every vertex from offset 0. Better to surface it.
        throw std::runtime_error(
            "manifold returned mesh with numProp < 3");
    }

    const std::size_t nv = gl.NumVert();
    m.vertices.reserve(nv);
    m.normals.reserve(nv);
    for (std::size_t i = 0; i < nv; ++i) {
        const std::size_t off = i * gl.numProp;
        m.vertices.push_back({
            gl.vertProperties[off],
            gl.vertProperties[off + 1],
            gl.vertProperties[off + 2]
        });
        m.normals.push_back({ 0, 0, 0 });   // recomputed by a follow-up
                                              // pass; B2.x leaves zero
    }

    const std::size_t ntri = gl.NumTri();
    m.indices.reserve(ntri * 3);
    for (std::size_t i = 0; i < ntri * 3; ++i) {
        m.indices.push_back(static_cast<std::uint32_t>(gl.triVerts[i]));
    }

    m.triangle_node.reserve(ntri);
    if (gl.faceID.size() == ntri) {
        for (std::size_t i = 0; i < ntri; ++i) {
            m.triangle_node.push_back(
                static_cast<std::uint32_t>(gl.faceID[i]));
        }
    } else {
        // No faceID came back (e.g. all input meshes lacked it) —
        // attribute every triangle to the boolean op's own node.
        m.triangle_node.assign(ntri, fallback_node);
    }
    return m;
}

const char* status_to_string(manifold::Manifold::Error err) {
    switch (err) {
        case manifold::Manifold::Error::NoError:               return "no error";
        case manifold::Manifold::Error::NonFiniteVertex:       return "non-finite vertex";
        case manifold::Manifold::Error::NotManifold:           return "not manifold";
        case manifold::Manifold::Error::VertexOutOfBounds:     return "vertex index out of bounds";
        case manifold::Manifold::Error::PropertiesWrongLength: return "properties wrong length";
        case manifold::Manifold::Error::MissingPositionProperties:
            return "missing position properties";
        case manifold::Manifold::Error::MergeVectorsDifferentLengths:
            return "merge vectors different lengths";
        case manifold::Manifold::Error::MergeIndexOutOfBounds: return "merge index out of bounds";
        case manifold::Manifold::Error::TransformWrongLength:  return "transform wrong length";
        case manifold::Manifold::Error::RunIndexWrongLength:   return "run index wrong length";
        case manifold::Manifold::Error::FaceIDWrongLength:     return "face ID wrong length";
        default:                                                return "unknown error";
    }
}

manifold::OpType to_manifold_op(BoolOp op) {
    switch (op) {
        case BoolOp::Union:      return manifold::OpType::Add;
        case BoolOp::Difference: return manifold::OpType::Subtract;
        case BoolOp::Intersect:  return manifold::OpType::Intersect;
    }
    return manifold::OpType::Add;  // unreachable
}

}  // namespace

// Defined at detail scope (outside the anonymous namespace above) so
// flat_evaluator can call it, while still reusing this translation unit's
// to_meshgl / from_meshgl / status_to_string. to_meshgl already runs
// Manifold's vertex Merge(), so constructing a Manifold from the raw soup
// both welds coincident vertices and validates the topology in one step.
MeshImportResult weld_mesh(FlatMesh raw, std::uint32_t source_node) {
    MeshImportResult r;
    if (raw.indices.empty()) {
        r.error = "imported mesh is empty (no triangles)";
        return r;
    }

    // Attribute every imported triangle to the <stl> node — the same
    // contract native primitives uphold. to_meshgl copies triangle_node
    // into faceID, so from_meshgl reads the attribution back after the
    // weld, and the best-effort path below carries it directly. Restoring
    // the normals invariant here keeps downstream consumers (merge_mesh,
    // per-element analysis) positionally aligned on both paths.
    //
    // Points at exactly the same place become one first, in a single pass:
    // the kernel's own merge compares every pair of points that are close.
    struct SamePlace {
        std::size_t operator()(const Vec3& v) const {
            const std::hash<double> h{};   // + 0.0: -0 is the same place as 0
            return (h(v.x + 0.0) * 31 + h(v.y + 0.0)) * 31 + h(v.z + 0.0);
        }
        bool operator()(const Vec3& a, const Vec3& b) const {
            return a.x == b.x && a.y == b.y && a.z == b.z;
        }
    };
    std::unordered_map<Vec3, std::uint32_t, SamePlace, SamePlace> index_of;
    std::vector<Vec3> points;
    std::vector<std::uint32_t> indices;
    std::set<std::array<std::uint32_t, 3>> seen;
    for (std::size_t i = 0; i + 2 < raw.indices.size(); i += 3) {
        std::array<std::uint32_t, 3> corner;
        for (int k = 0; k < 3; ++k) {
            const Vec3 v = raw.vertices[raw.indices[i + k]];
            const auto [at, added] = index_of.try_emplace(
                v, static_cast<std::uint32_t>(points.size()));
            if (added) points.push_back(v);
            corner[k] = at->second;
        }
        // A triangle with two corners in one place covers nothing.
        if (corner[0] == corner[1] || corner[1] == corner[2] ||
            corner[2] == corner[0]) {
            continue;
        }
        // A repeated one adds nothing, and the kernel takes the square of
        // their number to sort them out. Two that face opposite ways are
        // where two solids meet.
        std::rotate(corner.begin(),
                    std::min_element(corner.begin(), corner.end()), corner.end());
        if (!seen.insert(corner).second) {
            ++r.repeated;
            continue;
        }
        indices.insert(indices.end(), corner.begin(), corner.end());
    }
    if (indices.empty()) {
        r.error = "imported mesh has no triangle with an area";
        return r;
    }
    raw.vertices = std::move(points);
    raw.indices  = std::move(indices);
    raw.triangle_node.assign(raw.triangle_count(), source_node);
    raw.normals.assign(raw.vertices.size(), Vec3{0, 0, 0});
    face_outward(raw);

    manifold::Manifold m(to_meshgl(raw));
    if (m.Status() != manifold::Manifold::Error::NoError) {
        r.mesh  = std::move(raw);   // best-effort — let the caller still
                                    // show the soup
        r.error = std::string("imported mesh is not a valid manifold "
                              "(not watertight — CSG may be unreliable): ") +
                  status_to_string(m.Status());
        return r;
    }
    r.mesh = from_meshgl(m.GetMeshGL64(), source_node);
    if (r.mesh.indices.empty()) {
        r.error = "nothing is left of the mesh once its points are joined";
        return r;
    }
    r.ok   = true;
    return r;
}

// ─── selector support (spec §13) ─────────────────────────────────────

namespace {

// Appends `b` to `a`.
void merge_into(FlatMesh& a, const FlatMesh& b) {
    const auto base = static_cast<std::uint32_t>(a.vertices.size());
    a.vertices.insert(a.vertices.end(), b.vertices.begin(), b.vertices.end());
    a.normals.insert(a.normals.end(), b.normals.begin(), b.normals.end());
    for (const auto i : b.indices) a.indices.push_back(i + base);
    a.triangle_node.insert(a.triangle_node.end(), b.triangle_node.begin(),
                           b.triangle_node.end());
}

// Build the §13 edge-property bundle for one topology edge so a parsed
// Selector can be evaluated against it. Direction is left un-normalised
// (Selector::matches normalises); dihedral is converted to degrees.
EdgeProps make_edge_props(const FlatMesh& mesh, const EdgeInfo& info) {
    const Vec3 v0 = mesh.vertices[info.key.v0];
    const Vec3 v1 = mesh.vertices[info.key.v1];
    EdgeProps p;
    p.direction    = v1 - v0;
    p.length       = (v1 - v0).length();
    p.midpoint     = { (v0.x + v1.x) * 0.5,
                       (v0.y + v1.y) * 0.5,
                       (v0.z + v1.z) * 0.5 };
    p.dihedral_deg = info.dihedral_rad * 180.0 / kPi;
    return p;
}

// Select the convex edges of `topo` that pass `sel`. `convex_total`
// receives the number of convex edges considered (so the caller can
// distinguish "no convex edges at all" from "the selector excluded
// them all" for a precise zero-match warning).
std::vector<std::uint32_t> select_convex_edges(const FlatMesh& mesh,
                                                const EdgeTopology& topo,
                                                const Selector& sel,
                                                std::uint32_t& convex_total) {
    std::vector<std::uint32_t> selected;
    convex_total = 0;
    selected.reserve(topo.edges.size());
    for (std::uint32_t i = 0; i < topo.edges.size(); ++i) {
        if (topo.edges[i].classification != EdgeClass::Convex) continue;
        ++convex_total;
        if (sel.is_all() || sel.matches(make_edge_props(mesh, topo.edges[i])))
            selected.push_back(i);
    }
    return selected;
}

}  // namespace

// ─── chamfer and fillet ──────────────────────────────────────────────
//
// Both subtract a cutter along each selected edge of a convex solid. A
// cutter runs the whole length of the solid, not only of its edge: the
// solid is convex, so the part of the cutter beyond the ends of the edge
// that is not outside the solid is what a corner of any angle has to lose.

namespace {

struct Bevel {
    const char* element;   // "fillet" or "chamfer"
    const char* attr;
    double      size;
    int         segments;  // sides of a full circle; 0 cuts flat
};

// The pieces of `mesh` that share no vertex.
std::vector<FlatMesh> pieces_of(const FlatMesh& mesh) {
    std::vector<std::uint32_t> root(mesh.vertices.size());
    std::iota(root.begin(), root.end(), 0u);
    auto find = [&](std::uint32_t v) {
        while (root[v] != v) v = root[v] = root[root[v]];
        return v;
    };
    for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        root[find(mesh.indices[i + 1])] = find(mesh.indices[i]);
        root[find(mesh.indices[i + 2])] = find(mesh.indices[i]);
    }
    const auto none = std::numeric_limits<std::uint32_t>::max();
    std::vector<std::uint32_t> piece(mesh.vertices.size(), none), index(mesh.vertices.size());
    std::vector<FlatMesh> out;
    for (std::uint32_t v = 0; v < mesh.vertices.size(); ++v) {
        const auto r = find(v);
        if (piece[r] == none) {
            piece[r] = static_cast<std::uint32_t>(out.size());
            out.emplace_back();
        }
        auto& m = out[piece[r]];
        index[v] = static_cast<std::uint32_t>(m.vertices.size());
        m.vertices.push_back(mesh.vertices[v]);
        m.normals.push_back(v < mesh.normals.size() ? mesh.normals[v] : Vec3{0, 0, 0});
    }
    for (std::size_t t = 0; t * 3 + 2 < mesh.indices.size(); ++t) {
        auto& m = out[piece[find(mesh.indices[t * 3])]];
        for (int k = 0; k < 3; ++k) m.indices.push_back(index[mesh.indices[t * 3 + k]]);
        m.triangle_node.push_back(t < mesh.triangle_node.size() ? mesh.triangle_node[t] : 0u);
    }
    return out;
}

// What the bevel removes along the edge from `a` to `b`, between the faces
// with outward normals `n1` and `n2`: `t1` and `t2` point from the edge
// into those faces, and the cut meets each face `reach` from the edge. The
// cutter starts and ends `beyond` past the edge.
FlatMesh edge_cutter(const Vec3& a, const Vec3& b,
                     const Vec3& n1, const Vec3& n2,
                     const Vec3& t1, const Vec3& t2,
                     double reach, double beyond, const Bevel& bevel,
                     std::uint32_t source_node) {
    // The section across the edge, from the edge: a point outside both
    // faces, then the cut from face 1 to face 2.
    std::vector<Vec3> section{ (n1 + n2) * bevel.size, t1 * reach };
    if (bevel.segments > 0) {
        const double turn = std::acos(std::clamp(n1.dot(n2), -1.0, 1.0));
        const int steps = std::max(1, static_cast<int>(
            std::ceil(bevel.segments * turn / (2 * kPi) - 1e-9)));
        const Vec3 centre = t1 * reach - n1 * bevel.size;
        for (int i = 1; i < steps; ++i) {
            const double s = turn * i / steps;
            section.push_back(centre + (n1 * std::sin(turn - s) + n2 * std::sin(s)) *
                                           (bevel.size / std::sin(turn)));
        }
    }
    section.push_back(t2 * reach);

    const Vec3 along = (b - a).normalized();
    if ((section[1] - section[0]).cross(section.back() - section[0]).dot(along) < 0)
        std::reverse(section.begin() + 1, section.end());

    FlatMesh m;
    const auto count = static_cast<std::uint32_t>(section.size());
    for (const Vec3& end : { a - along * beyond, b + along * beyond })
        for (const Vec3& p : section) m.vertices.push_back(end + p);
    m.normals.assign(m.vertices.size(), {0, 0, 0});
    auto emit = [&](std::uint32_t i, std::uint32_t j, std::uint32_t k) {
        m.indices.insert(m.indices.end(), { i, j, k });
        m.triangle_node.push_back(source_node);
    };
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t j = (i + 1) % count;
        emit(i, j, j + count);
        emit(i, j + count, i + count);
        if (i == 0 || j == 0) continue;
        emit(0, j, i);                       // the ends fan out from the
        emit(count, count + i, count + j);   // outside point, which sees all
    }
    return m;
}

// True when, on every face, the strips cut along its edges leave each side
// of the face some length, or exactly none. `strip` is the width cut along
// each edge of `topo`; `slack` is the length that counts as none.
bool strips_fit(const FlatMesh& mesh, const EdgeTopology& topo,
                const std::vector<double>& strip, double slack) {
    const std::size_t tris = mesh.triangle_count();
    std::vector<std::uint32_t> face(tris);
    std::iota(face.begin(), face.end(), 0u);
    auto find = [&](std::uint32_t t) {
        while (face[t] != t) t = face[t] = face[face[t]];
        return t;
    };
    for (const auto& e : topo.edges)
        if (e.classification == EdgeClass::Flat && e.triangles.size() == 2)
            face[find(e.triangles[1])] = find(e.triangles[0]);

    struct Side { std::uint32_t face, from, to, tri; double strip; };
    std::vector<Side> sides;
    for (std::uint32_t t = 0; t < tris; ++t) {
        for (int k = 0; k < 3; ++k) {
            const auto e = topo.triangle_edges[t][k];
            if (e < 0 || topo.edges[e].classification == EdgeClass::Flat) continue;
            sides.push_back({ find(t), mesh.indices[t * 3 + k],
                              mesh.indices[t * 3 + (k + 1) % 3], t, strip[e] });
        }
    }
    std::sort(sides.begin(), sides.end(), [](const Side& x, const Side& y) {
        return std::tie(x.face, x.from) < std::tie(y.face, y.from);
    });

    struct Line { double dx, dy, wx, wy, k, strip; };   // w . p = k, w inwards
    std::vector<Line> lines;
    for (std::size_t begin = 0, end = 0; begin < sides.size(); begin = end) {
        while (end < sides.size() && sides[end].face == sides[begin].face) ++end;
        const auto first = sides.begin() + begin, last = sides.begin() + end;
        if (std::none_of(first, last, [](const Side& s) { return s.strip > 0; })) continue;

        // The face in its own plane, walked once round.
        const Vec3 n = triangle_normal(mesh, first->tri);
        const Vec3 origin = mesh.vertices[first->from];
        const Vec3 e1 = (mesh.vertices[first->to] - origin).normalized();
        const Vec3 e2 = n.cross(e1);
        lines.clear();
        auto side = first;
        for (std::size_t walked = 0; walked < end - begin; ++walked) {
            const Vec3 p = mesh.vertices[side->from] - origin;
            const Vec3 d = (mesh.vertices[side->to] - mesh.vertices[side->from]).normalized();
            Line l{ d.dot(e1), d.dot(e2), -d.dot(e2), d.dot(e1), 0, side->strip };
            l.k = l.wx * p.dot(e1) + l.wy * p.dot(e2);
            // Edges in one line are one side, cut by the widest strip.
            if (!lines.empty() && std::abs(lines.back().dx * l.dy - lines.back().dy * l.dx) < 1e-9)
                lines.back().strip = std::max(lines.back().strip, l.strip);
            else
                lines.push_back(l);
            const auto next = std::lower_bound(first, last, side->to,
                [](const Side& s, std::uint32_t v) { return s.from < v; });
            if (next == last || next->from != side->to) { lines.clear(); break; }
            side = next;
        }
        if (lines.size() > 3 &&
            std::abs(lines.back().dx * lines[0].dy - lines.back().dy * lines[0].dx) < 1e-9) {
            lines[0].strip = std::max(lines[0].strip, lines.back().strip);
            lines.pop_back();
        }
        if (side != first || lines.size() < 3) continue;   // not one outline

        auto corner = [&](std::size_t i) {   // where side i starts once cut
            const Line& p = lines[(i + lines.size() - 1) % lines.size()];
            const Line& q = lines[i % lines.size()];
            const double det = p.wx * q.wy - p.wy * q.wx;
            const double pk = p.k + p.strip, qk = q.k + q.strip;
            return std::pair{ (pk * q.wy - qk * p.wy) / det, (p.wx * qk - q.wx * pk) / det };
        };
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const auto [x0, y0] = corner(i);
            const auto [x1, y1] = corner(i + 1);
            if ((x1 - x0) * lines[i].dx + (y1 - y0) * lines[i].dy < -slack) return false;
        }
    }
    return true;
}

ModifierResult bevel_edges(const FlatMesh& input, const Selector& sel,
                           const Bevel& bevel, std::uint32_t source_node) {
    const std::string name = bevel.element;
    ModifierResult r;
    if (bevel.size < 0) {
        r.error = name + ": negative " + bevel.attr + " is not supported";
        return r;
    }
    // A size that is zero but for rounding changes nothing.
    if (input.indices.empty() || bevel.size < 1e-9) {
        r.ok = true; r.mesh = input; return r;
    }

    bool fits = true;
    std::uint32_t convex_total = 0, selected_total = 0;
    for (const FlatMesh& piece : pieces_of(input)) {
        const auto topo = build_edge_topology(piece);
        std::uint32_t convex = 0;
        const auto selected = select_convex_edges(piece, topo, sel, convex);
        convex_total += convex;
        selected_total += static_cast<std::uint32_t>(selected.size());
        if (selected.empty()) { merge_into(r.mesh, piece); continue; }

        const auto check = check_bevel(piece, topo, selected);
        if (!check.ok) {
            r.error = name + ": " + check.reason;
            return r;
        }

        Vec3 lo = piece.vertices.front(), hi = lo;
        for (const auto& v : piece.vertices) {
            lo = { std::min(lo.x, v.x), std::min(lo.y, v.y), std::min(lo.z, v.z) };
            hi = { std::max(hi.x, v.x), std::max(hi.y, v.y), std::max(hi.z, v.z) };
        }
        const double extent = (hi - lo).length();

        std::vector<FlatMesh> cutters;
        std::vector<double> strip(topo.edges.size(), 0.0);
        for (const auto e : selected) {
            const auto& info = topo.edges[e];
            const bool forward = triangle_traverses_edge_forward(
                piece, info.triangles[0], info.key.v0, info.key.v1);
            const Vec3 n1 = triangle_normal(piece, info.triangles[forward ? 0 : 1]);
            const Vec3 n2 = triangle_normal(piece, info.triangles[forward ? 1 : 0]);
            const Vec3 a = piece.vertices[info.key.v0];
            const Vec3 b = piece.vertices[info.key.v1];
            const Vec3 along = (b - a).normalized();
            const Vec3 t1 = n1.cross(along);
            const Vec3 t2 = along.cross(n2);
            // A round of radius r touches each face r / tan(half the
            // angle between the faces) from the edge.
            const double cos_t = std::clamp(t1.dot(t2), -1.0, 1.0);
            const double sin_t = std::sqrt(1 - cos_t * cos_t);
            if (sin_t < 1e-9) continue;
            strip[e] = bevel.segments > 0 ? bevel.size * (1 + cos_t) / sin_t : bevel.size;
            cutters.push_back(edge_cutter(a, b, n1, n2, t1, t2, strip[e], extent,
                                          bevel, source_node));
        }
        if (cutters.empty()) { merge_into(r.mesh, piece); continue; }
        fits = fits && strips_fit(piece, topo, strip, 1e-7 * extent);

        cutters.insert(cutters.begin(), piece);
        auto cut = boolean_combine(cutters, BoolOp::Difference, source_node);
        if (!cut.ok) {
            r.error = name + ": " + cut.error;
            return r;
        }
        merge_into(r.mesh, cut.mesh);
    }

    const std::string given = name + ": `" + bevel.attr + "=\"" +
                              format_double_canonical(bevel.size, 6) + "\"`";
    if (r.mesh.vertices.empty()) {
        r.mesh = {};
        r.error = given + " is too large for this shape: nothing is left of it";
        return r;
    }
    if (selected_total == 0 && !sel.is_all() && convex_total > 0)
        r.warning = name + ": select matched no edges, so nothing is worked on";
    if (!fits)
        r.warning = given + " is too large for this shape: on one of its faces the"
                    " cuts meet or reach past the face; give a smaller one";
    r.ok = true;
    return r;
}

}  // namespace

ModifierResult chamfer(const FlatMesh& input, double width, const Selector& sel,
                       std::uint32_t source_node) {
    return bevel_edges(input, sel, { "chamfer", "distance", width, 0 }, source_node);
}

ModifierResult fillet(const FlatMesh& input, double radius, const Selector& sel,
                      int segments, std::uint32_t source_node) {
    return bevel_edges(input, sel, { "fillet", "radius", radius, segments }, source_node);
}


// ─── shell ────────────────────────────────────────────────────────────
//
// Hollow out an extruded prism by re-extruding the 2D-offset profile
// and subtracting it from the outer extrusion. Open faces extend the
// inner extrusion past the cap so Manifold's subtract removes that
// cap too.

namespace {

// Convert our Polygon2D → Clipper2's PathD type. Direct point-by-point
// copy; coordinates carry through as doubles.
Clipper2Lib::PathD polygon_to_clipper(const Polygon2D& p) {
    Clipper2Lib::PathD path;
    path.reserve(p.points.size());
    for (const auto& v : p.points) path.emplace_back(v.x, v.y);
    return path;
}

// Convert the first PathD in a PathsD back to Polygon2D. Returns
// nullopt if the result is empty (offset collapsed the polygon).
std::optional<Polygon2D> clipper_to_polygon(const Clipper2Lib::PathsD& paths) {
    if (paths.empty() || paths.front().size() < 3) return std::nullopt;
    Polygon2D p;
    p.points.reserve(paths.front().size());
    for (const auto& pt : paths.front()) p.points.push_back({ pt.x, pt.y });
    return p;
}

}  // namespace

ModifierResult shell_extrude(const Polygon2D& profile,
                              double height,
                              double thickness,
                              bool open_start,
                              bool open_end,
                              std::uint32_t source_node)
{
    ModifierResult r;
    if (profile.empty()) {
        r.error = "shell: empty profile";
        return r;
    }
    if (thickness <= 0) {
        r.error = "shell: thickness must be positive";
        return r;
    }
    if (height <= 0) {
        r.error = "shell: height must be positive";
        return r;
    }
    if (!is_convex(profile)) {
        r.error = "shell: the profile must be convex";
        return r;
    }

    // The offset library works in whole numbers. Give it the profile about
    // its middle and 2 across, to eight decimals, so that the wall is exact
    // at any size and in any units.
    Vec2 lo = profile.points.front(), hi = lo;
    for (const auto& p : profile.points) {
        lo = { std::min(lo.x, p.x), std::min(lo.y, p.y) };
        hi = { std::max(hi.x, p.x), std::max(hi.y, p.y) };
    }
    const Vec2 middle = (lo + hi) * 0.5;
    const double unit = std::max(hi.x - lo.x, hi.y - lo.y) * 0.5;
    Polygon2D scaled = profile;
    for (auto& p : scaled.points) p = (p - middle) * (1 / unit);
    auto offset_paths = Clipper2Lib::InflatePaths(
        { polygon_to_clipper(scaled) }, -thickness / unit,
        Clipper2Lib::JoinType::Miter,
        Clipper2Lib::EndType::Polygon, /*miter_limit=*/2.0, /*precision=*/8);
    auto inner_profile = clipper_to_polygon(offset_paths);
    if (inner_profile) {
        for (auto& p : inner_profile->points) p = p * unit + middle;
    }
    if (!inner_profile) {
        r.error = "shell: thickness "
                + format_double_canonical(thickness, 6)
                + " too large for the profile";
        return r;
    }

    // Outer mesh: full original prism.
    auto outer = extrude_linear(profile, height, source_node);
    if (outer.vertices.empty()) {
        r.error = "shell: outer extrude failed";
        return r;
    }

    // Inner mesh: offset profile, with z-range extended to subtract
    // the corresponding caps when those faces are open.
    //
    //   closed: inner z ∈ [thickness, height − thickness]
    //   start (bottom open): inner z ∈ [-pad, height − thickness]
    //   end (top open):     inner z ∈ [thickness, height + pad]
    //   both open:          inner z ∈ [-pad, height + pad]
    const double inner_z_min = open_start ? -kShellCapPad : thickness;
    const double inner_z_max = open_end   ? (height + kShellCapPad)
                                            : (height - thickness);
    // The hollow, without the pads that reach through an open end.
    if ((open_start ? 0 : thickness) + (open_end ? 0 : thickness) >= height) {
        r.error = "shell: thickness "
                + format_double_canonical(thickness, 6)
                + " too large for the height";
        return r;
    }
    auto inner = extrude_linear(*inner_profile,
                                  inner_z_max - inner_z_min, source_node);
    if (inner.vertices.empty()) {
        r.error = "shell: inner extrude failed";
        return r;
    }
    // Translate inner so its base sits at inner_z_min.
    for (auto& v : inner.vertices) v.z += inner_z_min;

    // Outer minus inner.
    auto subbed = boolean_combine({ outer, inner }, BoolOp::Difference,
                                    source_node);
    if (!subbed.ok) {
        r.error = "shell subtract: " + subbed.error;
        return r;
    }
    if (subbed.mesh.vertices.empty()) {
        r.error = "shell: result is empty";
        return r;
    }
    r.mesh = std::move(subbed.mesh);
    r.ok = true;
    return r;
}

BoolResult boolean_combine(const std::vector<FlatMesh>& inputs,
                            BoolOp op,
                            std::uint32_t source_node)
{
    BoolResult r;
    if (inputs.empty()) { r.ok = true; return r; }
    if (inputs.size() == 1) { r.mesh = inputs[0]; r.ok = true; return r; }

    try {
        std::vector<manifold::Manifold> solids;
        solids.reserve(inputs.size());
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            solids.emplace_back(to_meshgl(inputs[i]));
            if (solids.back().Status() != manifold::Manifold::Error::NoError) {
                r.error = std::string("boolean input ") + std::to_string(i) +
                          ": " + status_to_string(solids.back().Status());
                return r;
            }
        }
        // All at once: the kernel then joins small solids first, where one
        // at a time every step would go through the growing result again.
        const auto acc =
            manifold::Manifold::BatchBoolean(solids, to_manifold_op(op));
        if (acc.Status() != manifold::Manifold::Error::NoError) {
            r.error = std::string("boolean: ") + status_to_string(acc.Status());
            return r;
        }

        if (acc.IsEmpty()) {
            // Empty result is legitimate (e.g. no overlap on Intersect).
            r.ok = true;
            return r;
        }
        r.mesh = from_meshgl(acc.GetMeshGL64(), source_node);
        r.ok = true;
    } catch (const std::exception& e) {
        r.error = std::string("boolean exception: ") + e.what();
    }
    return r;
}

// ─── hull_combine ────────────────────────────────────────────────────

namespace {

// The largest coordinate of `points`, either way.
double extent(const std::vector<Vec3>& points) {
    double size = 0;
    for (const auto& p : points) {
        size = std::max({ size, std::abs(p.x), std::abs(p.y), std::abs(p.z) });
    }
    return size;
}

// How far `points` reach across the plane they lie nearest to: 0 for
// points in one plane or on one line.
double thickness(const std::vector<Vec3>& points) {
    if (points.empty()) return 0;
    const auto furthest = [&](auto&& distance) {
        return *std::max_element(points.begin(), points.end(),
            [&](const Vec3& a, const Vec3& b) {
                return distance(a) < distance(b);
            });
    };
    const Vec3 a = points.front();
    const Vec3 b = furthest([&](const Vec3& p) { return (p - a).length_sq(); });
    const Vec3 c = furthest([&](const Vec3& p) {
        return (p - a).cross(b - a).length_sq();
    });
    const Vec3 normal = (b - a).cross(c - a);
    const double length = normal.length();
    if (length == 0) return 0;
    double low = 0, high = 0;
    for (const auto& p : points) {
        const double d = (p - a).dot(normal) / length;
        low = std::min(low, d);
        high = std::max(high, d);
    }
    return high - low;
}

}  // namespace

BoolResult hull_combine(const std::vector<FlatMesh>& inputs,
                         std::uint32_t source_node)
{
    BoolResult r;
    if (inputs.empty()) { r.ok = true; return r; }

    try {
        // Build a Manifold per input, validate, then call the
        // multi-input static Hull. For a single input we use the
        // member Hull() which is what Manifold provides for the
        // 1-arg form.
        std::vector<manifold::Manifold> ms;
        ms.reserve(inputs.size());
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            manifold::Manifold m(to_meshgl(inputs[i]));
            if (m.Status() != manifold::Manifold::Error::NoError) {
                r.error = std::string("hull input ") + std::to_string(i) +
                          ": " + status_to_string(m.Status());
                return r;
            }
            ms.push_back(std::move(m));
        }

        // The kernel reads freed memory when every point is in one plane.
        std::vector<Vec3> points;
        for (const auto& input : inputs) {
            points.insert(points.end(), input.vertices.begin(),
                          input.vertices.end());
        }
        if (thickness(points) <= 1e-5 * extent(points)) {
            r.error = "hull: the shapes in it are flat, so there is no solid"
                      " to wrap; give them a height";
            return r;
        }

        manifold::Manifold acc =
            (ms.size() == 1)
                ? ms[0].Hull()
                : manifold::Manifold::Hull(ms);

        if (acc.Status() != manifold::Manifold::Error::NoError) {
            r.error = std::string("hull failed: ") +
                       status_to_string(acc.Status());
            return r;
        }
        if (acc.IsEmpty()) {
            // Legitimate outcome — degenerate inputs (collinear
            // points, zero-volume meshes) can produce an empty
            // hull. Caller decides whether to warn.
            r.ok = true;
            return r;
        }
        r.mesh = from_meshgl(acc.GetMeshGL64(), source_node);
        r.mesh.triangle_node.assign(r.mesh.indices.size() / 3, source_node);
        r.ok = true;
    } catch (const std::exception& e) {
        r.error = std::string("hull exception: ") + e.what();
    }
    return r;
}

// ─── intersect_volume ────────────────────────────────────────────────

IntersectVolumeResult intersect_volume(const FlatMesh& a, const FlatMesh& b) {
    IntersectVolumeResult r;
    if (a.vertices.empty() || b.vertices.empty()) {
        r.ok = true;   // either side empty → intersection is empty
        return r;
    }
    try {
        manifold::Manifold ma(to_meshgl(a));
        if (ma.Status() != manifold::Manifold::Error::NoError) {
            r.error = std::string("intersect_volume input A: ") +
                       status_to_string(ma.Status());
            return r;
        }
        manifold::Manifold mb(to_meshgl(b));
        if (mb.Status() != manifold::Manifold::Error::NoError) {
            r.error = std::string("intersect_volume input B: ") +
                       status_to_string(mb.Status());
            return r;
        }
        manifold::Manifold mr = ma.Boolean(mb, manifold::OpType::Intersect);
        if (mr.Status() != manifold::Manifold::Error::NoError) {
            r.error = std::string("intersect_volume result: ") +
                       status_to_string(mr.Status());
            return r;
        }
        if (mr.IsEmpty()) {
            r.ok = true;     // disjoint inputs — legitimate outcome
            return r;
        }
        // Manifold's Volume() is signed; absolute value matches what
        // an interference check intuitively wants ("how much do these
        // overlap").
        r.volume = std::abs(mr.Volume());
        r.ok = true;
    } catch (const std::exception& e) {
        r.error = std::string("intersect_volume exception: ") + e.what();
    }
    return r;
}

}  // namespace cadml::engine::detail
