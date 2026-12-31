// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#pragma once

#include <cstddef>
#include <cstdint>

namespace cadml {

// ── Mathematical constants ────────────────────────────────────────────

inline constexpr double kPi  = 3.14159265358979323846;
inline constexpr double kTau = 6.28318530717958647693;     // 2π

// ── Tessellation defaults ─────────────────────────────────────────────
//
// Documents older than 0.4 keep the facets they always had: a sagitta of
// kCircleSagitta in the document's own units for <circle> and <path>, and
// fixed counts for rounded corners, <revolve> and <sweep>.

inline constexpr double      kCircleSagitta     = 0.005;   // doc units
inline constexpr int         kCircleSegmentsMin = 8;
inline constexpr int         kCircleSegmentsMax = 256;
inline constexpr double      kPathTolerance     = kCircleSagitta;
inline constexpr int         kBezierMaxSubdivDepth = 18;
inline constexpr int         kRectCornerSegments     = 8;
inline constexpr int         kRevolveSegmentsDefault = 32;
inline constexpr int         kSweepSegmentsPerTurn   = 32;

// From 0.4 every curve stays within kCurveToleranceMm of the true one,
// whatever the document's units, with at most kCurveSegmentsMax segments
// in a full turn. An explicit `segments` wins over both.
inline constexpr double      kCurveToleranceMm  = 0.005;
inline constexpr int         kCurveSegmentsMax  = 1024;
// Halvings of one Bezier curve of a <path>: 2^8 pieces at most.
inline constexpr int         kCurveSubdivDepth  = 8;

// Range of an explicit `segments` on <circle> and <revolve>.
inline constexpr int         kSegmentsMin       = 3;
inline constexpr int         kSegmentsMax       = 4096;

// ── Safety / DoS budgets ──────────────────────────────────────────────
//
// Enforced upstream of the engine to refuse pathological inputs from
// untrusted CADML sources.

inline constexpr std::size_t kMaxSourceBytes      = 64ull * 1024 * 1024;
// Files one compile may import, and their size together. Import chains
// are bounded by depth alone, which a folder that links to its parent
// turns into a tree of 2^64 names for one file.
inline constexpr std::size_t kMaxImportedFiles    = 1000;
inline constexpr std::size_t kMaxImportedBytes    = 256ull * 1024 * 1024;
// Cap on one texture image referenced by `texture="…"` (spec 0.3). The
// bundler embeds the file as base64 in the flat document, so an
// oversize image would bloat every consumer; 16 MiB is generous for a
// tiling surface texture (a 4096² PNG is typically well under that).
inline constexpr std::size_t kMaxTextureBytes     = 16ull * 1024 * 1024;
inline constexpr int         kMaxXmlDepth         = 256;
inline constexpr int         kMaxExpressionDepth  = 256;
inline constexpr int         kMaxForSteps         = 100000;
inline constexpr int         kMaxPatternCount     = 10000;
// Attribute text in all the copies that loops and patterns make.
inline constexpr std::uint64_t kMaxUnrolledText   = 64ull * 1024 * 1024;
inline constexpr int         kMaxInstanceDepth    = 64;

// Limits of one evaluation. Going over any of them is an error in every
// spec version.
inline constexpr double      kMaxHelixTurns       = 10000;
// Triangles of all the solids that are made. A solid counts once, however
// many groups, defs and loops it stands in; a boolean makes a new one.
inline constexpr std::size_t kMaxEvalTriangles    = 2'000'000;
// Solids given to union, difference, intersect and hull, all together.
inline constexpr std::size_t kMaxBooleanOperands  = 10'000;
// Points of all the outlines of one <path>, curves cut into pieces.
inline constexpr std::size_t kMaxProfilePoints    = 30'000;
// Elements inside each other, counting those of every def on the way: the
// evaluation recurses once for each.
inline constexpr int         kMaxEvalDepth        = 256;
inline constexpr std::size_t kMaxStlTriangles     = 1'000'000;
// Larger coordinates overflow inside the boolean kernel.
inline constexpr double      kMaxCoordinate       = 1e12;
// Text quoted from the document in one diagnostic, and diagnostics kept
// from one evaluation; the rest are counted.
inline constexpr std::size_t kMaxQuotedChars      = 120;
inline constexpr std::size_t kMaxDiagnostics      = 200;

// What all the Lua scripts of one compile may use together. Counted, not
// timed, so a compile fails the same way on every machine.
inline constexpr std::int64_t  kLuaMaxInstructions   = 100'000'000;
inline constexpr std::size_t   kLuaMaxLiveBytes      = 64ull * 1024 * 1024;
inline constexpr std::uint64_t kLuaMaxAllocatedBytes = 1024ull * 1024 * 1024;

// ── Modifier tolerances ───────────────────────────────────────────────

// Threshold (radians) at which a dihedral angle is considered "sharp"
// by <chamfer> and <fillet>, which refuse a curved face. Wider
// than ±5° to allow 12-segment cylinders (30°/segment) through.
inline constexpr double      kSharpDihedralRad   = 2.6179938779914944;  // π − π/6

}  // namespace cadml
