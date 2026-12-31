// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 miosal@cadml.org

#include "assembly_compiler.hpp"

#include "subtree_ops.hpp"

#include <cadml/compile/bundler.hpp>
#include <cadml/expression.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <queue>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

namespace cadml::compile::detail {

namespace {

void push_error(std::vector<CompileError>& errors_out,
                 CompileError::Category cat,
                 std::string msg, SourceRange src) {
    errors_out.push_back({ cat, std::move(msg), src });
}

// What the assemblies of one document share.
struct Solver {
    Document&           doc;
    const ParamsByFile& scopes;
    const Modules&      modules;
    Diagnostics         out;
    // Where each instance of a compiled assembly sits in it, by its <group>.
    std::unordered_map<std::uint32_t, Mat4> placed;
    // Assemblies being compiled now: an import cycle must not recurse.
    std::unordered_set<std::uint32_t> open;
};

void compile_one_assembly(Solver& s, std::uint32_t asm_idx);

// ─── Find the def for an instance ────────────────────────────────────

// An imported assembly is compiled first, so that its instances have
// their places.
std::int64_t find_def_idx(Solver& s, const std::string& name) {
    auto it = s.doc.defs.find(name);
    if (it == s.doc.defs.end()) return -1;
    if (s.doc.nodes[it->second].type == NodeType::Assembly &&
        !s.open.count(it->second)) {
        compile_one_assembly(s, it->second);
        it = s.doc.defs.find(name);
    }
    return static_cast<std::int64_t>(it->second);
}

// ─── Collect ports from a def, evaluating expressions ───────────────

struct ResolvedPort {
    std::string name;
    Vec3        position;
    Vec3        normal;
    Vec3        up;
    SourceRange source;
};

// Evaluate `<port>` children of the def, producing numeric positions.
// The def sees its own file's params, its own <param> children, and the
// RESULTS of the instance's overrides. Override expressions themselves
// evaluate in the scope of `caller_idx`, the node holding the instance.
std::vector<ResolvedPort> collect_ports(
    const Document& doc, std::uint32_t def_idx, std::uint32_t caller_idx,
    const ParamsByFile& scopes, const Modules& modules,
    const std::unordered_map<std::string, std::string>& extra_params,
    Diagnostics diagnostics)
{
    std::vector<ResolvedPort> out;

    // Build the eval scope: file params, then <param> children, with
    // instance overrides in place of their defaults.
    auto caller = scope_of(doc, caller_idx, scopes);
    std::unordered_map<std::string, double> overrides;
    for (const auto& [name, expr] : extra_params) {
        std::vector<ExpressionError> errs;
        if (auto v = caller.evaluate_number(expr, {}, errs)) {
            overrides[name] = *v;
        }
    }
    auto e = scope_of(doc, def_idx, scopes, overrides);

    for (auto& child : doc.children(def_idx)) {
        if (child.dead) continue;
        if (child.type != NodeType::Port) continue;
        const auto& pa = std::get<PortAttrs>(child.attrs);

        ResolvedPort rp;
        rp.name = pa.name;
        rp.source = child.source;

        // A port that cannot be read stays, so that nothing calls it missing.
        const auto read = [&](const char* name, const std::string& expr,
                              Vec3 otherwise) {
            std::vector<ExpressionError> errs;
            if (const auto v = e.evaluate_vector(expr, child.source, errs)) return *v;
            push_error(diagnostics.errors, CompileError::Composition,
                "port `" + pa.name + "`: invalid `" + name + "` (" + expr + ")",
                child.source);
            return otherwise;
        };
        rp.position = read("position", pa.position_expr, {});
        rp.normal   = read("normal", pa.normal_expr, { 0, 0, 1 });
        if (rp.normal.length() == 0) {
            report_by_version(diagnostics, modules, module_of(modules, child),
                CompileError::Composition, "port `" + pa.name + "`: `normal`"
                " comes to 0 0 0, which is no direction", child.source);
        }

        // As for a sketch (spec §5.2): +z laid into the port's plane, or +y
        // when the normal runs along z.
        const Vec3 n = rp.normal.normalized();
        Vec3 derived = Vec3{0, 0, 1} - n * n.z;
        if (std::abs(n.z) > 1 - 1e-9) derived = Vec3{0, 1, 0};
        rp.up = pa.up_expr.empty() ? derived : read("up", pa.up_expr, derived);
        if (rp.up.cross(n).length() <= 1e-9 * rp.up.length()) {
            // A normal of 0 0 0 has been reported above.
            if (rp.normal.length() != 0) {
                report_by_version(diagnostics, modules, module_of(modules, child),
                    CompileError::Composition, "port `" + pa.name + "`: `up`"
                    " is 0 0 0 or runs along `normal`, so it does not say how"
                    " a mated part is turned; give a direction across the"
                    " normal, or leave `up` out", child.source);
            }
            rp.up = derived;
        }

        out.push_back(rp);
    }
    return out;
}

const ResolvedPort* find_port(const std::vector<ResolvedPort>& ports,
                                const std::string& name) {
    for (const auto& p : ports) {
        if (p.name == name) return &p;
    }
    return nullptr;
}

// ─── Dotted port-path resolution (sub-assembly traversal) ────────────
//
// `at="a.b.c"` means: starting from an instance's def, walk through the
// instances named by the leading segments (by id, or by tag when there is
// none), then look the last segment up as a port of the deepest def. An
// instance of a compiled assembly sits in a <group> at its solved place; a
// bare instance in a <def> sits at identity. The port comes back in the
// frame of the def the walk started from.
std::optional<ResolvedPort> resolve_dotted_port(
    Solver& s,
    std::int64_t def_root_idx,
    const std::vector<std::string>& segments,
    std::uint32_t caller_idx,
    SourceRange src)
{
    if (def_root_idx < 0 || segments.empty()) return std::nullopt;
    const Document& doc = s.doc;

    struct Step { std::int64_t inst = -1; Mat4 place = Mat4::identity(); };
    auto find_subinst = [&](std::uint32_t current_def, const std::string& seg_id)
        -> Step {
        for (auto& child : doc.children(current_def)) {
            if (child.dead) continue;
            const auto idx = static_cast<std::uint32_t>(&child - &doc.nodes[0]);
            if (child.type == NodeType::Group) {
                const auto at = s.placed.find(idx);
                if (at != s.placed.end() &&
                    std::get<GroupAttrs>(child.attrs).id == seg_id) {
                    return { child.first_child, at->second };
                }
            }
            if (child.type != NodeType::Instance) continue;
            const auto& ia = std::get<InstanceAttrs>(child.attrs);
            if ((ia.id.empty() ? ia.tag() : ia.id) == seg_id) return { idx, {} };
        }
        return {};
    };

    auto current_def = static_cast<std::uint32_t>(def_root_idx);
    Mat4 place = Mat4::identity();
    // Track the deepest sub-instance encountered: its param_overrides are
    // what bind into the leaf def's port-expression scope, NOT the outer
    // caller's overrides (which apply to a different def).
    std::unordered_map<std::string, std::string> leaf_overrides;

    // Walk all but the last segment, descending one Instance per step.
    for (std::size_t i = 0; i + 1 < segments.size(); ++i) {
        const auto step = find_subinst(current_def, segments[i]);
        if (step.inst < 0) {
            push_error(s.out.errors, CompileError::Composition,
                "dotted port path: cannot find sub-instance `" + segments[i] +
                "` inside def", src);
            return std::nullopt;
        }
        // Copied: compiling the next def below may move the nodes.
        const auto sub_ia = std::get<InstanceAttrs>(doc.nodes[step.inst].attrs);
        if (!sub_ia.at.empty() || !sub_ia.port.empty()) {
            push_error(s.out.errors, CompileError::Composition,
                "dotted port path: sub-instance `" + segments[i] +
                "` is mated inside a <def>; only an <assembly> places"
                " mated instances", src);
            return std::nullopt;
        }

        const auto next_def_idx = find_def_idx(s, sub_ia.ref_name);
        if (next_def_idx < 0) {
            push_error(s.out.errors, CompileError::Composition,
                "dotted port path: sub-instance `" + segments[i] +
                "` references unknown def `" + sub_ia.ref_name + "`", src);
            return std::nullopt;
        }
        leaf_overrides = sub_ia.param_overrides;
        const double scale = import_scale(s.modules,
            module_of(s.modules, doc.nodes[next_def_idx]),
            module_of(s.modules, doc.nodes[current_def]));
        place = place * step.place * Mat4::scaling(scale, scale, scale);
        caller_idx = current_def;
        current_def = static_cast<std::uint32_t>(next_def_idx);
    }

    // Terminal segment is a port name on the deepest def.
    auto leaf_ports = collect_ports(doc, current_def, caller_idx, s.scopes,
                                    s.modules, leaf_overrides, s.out);
    const auto* leaf = find_port(leaf_ports, segments.back());
    if (!leaf) {
        push_error(s.out.errors, CompileError::Composition,
            "dotted port path: port `" + segments.back() +
            "` not found on terminal def", src);
        return std::nullopt;
    }

    ResolvedPort out = *leaf;
    out.position = place.transform_point(leaf->position);
    out.normal   = place.transform_direction(leaf->normal);
    out.up       = place.transform_direction(leaf->up);
    return out;
}

std::vector<std::string> split_dots(const std::string& s) {
    std::vector<std::string> out;
    std::size_t start = 0;
    for (std::size_t i = 0; i <= s.size(); ++i) {
        if (i == s.size() || s[i] == '.') {
            out.push_back(s.substr(start, i - start));
            start = i + 1;
        }
    }
    return out;
}

// ─── Instance bookkeeping ────────────────────────────────────────────

struct InstanceInfo {
    std::uint32_t            node_idx;
    std::string              id;            // explicit or auto-generated
    std::string              ref;           // alias name
    std::string              at;            // parent port (if mating)
    std::string              port;          // own port (if mating)
    std::uint32_t            parent_inst;   // index into instances vector;
                                             // UINT32_MAX if top-level
    std::unordered_map<std::string, std::string> param_overrides;
    SourceRange              source;
    // The <group>s with a transform around it, outermost first. They place
    // it, so it takes no part in mates.
    std::vector<std::uint32_t> frames;
};

// Ids written on the instances of an assembly, each with its first use.
void collect_explicit_ids(const Document& doc, std::uint32_t parent_xml,
                           std::vector<std::pair<std::string, SourceRange>>& out)
{
    for (auto& child : doc.children(parent_xml)) {
        if (child.dead) continue;
        if (child.type == NodeType::Instance) {
            const auto& id = std::get<InstanceAttrs>(child.attrs).id;
            if (!id.empty()) out.emplace_back(id, child.source);
        } else if (child.type != NodeType::Group) {
            continue;
        }
        collect_explicit_ids(doc, static_cast<std::uint32_t>(&child - &doc.nodes[0]),
                             out);
    }
}

// Recursively collect instances within an assembly subtree, building
// parent links between mating instances and assigning auto-ids. `taken`
// starts as the ids the author wrote; a generated id steps past them.
// A <group>, which is also what a <for> or <pattern> has become, is looked
// into. `stray` gets every other element: an assembly draws nothing itself.
struct Collected {
    std::vector<InstanceInfo>            instances;
    std::unordered_map<std::string, int> id_counters;
    std::unordered_set<std::string>      taken;
    std::vector<std::uint32_t>           stray;
};

void collect_instances(const Document& doc, std::uint32_t parent_xml,
                        std::uint32_t parent_inst,
                        const std::vector<std::uint32_t>& frames,
                        Collected& out)
{
    for (auto& child : doc.children(parent_xml)) {
        if (child.dead) continue;
        const auto child_idx = static_cast<std::uint32_t>(&child - &doc.nodes[0]);
        if (child.type == NodeType::Group) {
            auto inner = frames;
            if (!std::get<GroupAttrs>(child.attrs).transform.empty()) {
                inner.push_back(child_idx);
            }
            collect_instances(doc, child_idx, parent_inst, inner, out);
            continue;
        }
        if (child.type != NodeType::Instance) {
            if (child.type != NodeType::Connect && child.type != NodeType::Port &&
                child.type != NodeType::Param) out.stray.push_back(child_idx);
            continue;
        }

        const auto& ia = std::get<InstanceAttrs>(child.attrs);

        InstanceInfo info;
        info.node_idx = child_idx;
        info.ref = ia.ref_name;
        info.at = ia.at;
        info.port = ia.port;
        info.parent_inst = parent_inst;
        info.param_overrides = ia.param_overrides;
        info.source = child.source;
        info.frames = frames;

        // ID: explicit, or counter-suffixed alias name (stable per file).
        if (!ia.id.empty()) {
            info.id = ia.id;
        } else {
            do {
                const int n = out.id_counters[ia.tag()]++;
                info.id = (n == 0) ? ia.tag()
                                    : ia.tag() + "#" + std::to_string(n + 1);
            } while (!out.taken.insert(info.id).second);
        }

        const auto inst_idx = static_cast<std::uint32_t>(out.instances.size());
        out.instances.push_back(std::move(info));

        // Recurse into the instance's body for nested mating instances.
        collect_instances(doc, child_idx, inst_idx, {}, out);
    }
}

// ─── Connect representation ──────────────────────────────────────────

struct Connect {
    std::uint32_t inst_a;
    std::string   port_a;
    std::uint32_t inst_b;
    std::string   port_b;
    SourceRange   source;
    bool          allow_interference = false;
};

}  // namespace

// ─── Per-assembly compilation ────────────────────────────────────────

namespace {

void compile_one_assembly(Solver& s, std::uint32_t asm_idx)
{
    Document& doc = s.doc;
    const ParamsByFile& scopes = s.scopes;
    auto& errors_out = s.out.errors;
    auto& warnings_out = s.out.warnings;
    s.open.insert(asm_idx);

    const auto asm_source = doc.nodes[asm_idx].source;
    const auto asm_attrs = std::get<AssemblyAttrs>(doc.nodes[asm_idx].attrs);
    const std::string asm_name =
        asm_attrs.name.empty() ? "<anonymous-assembly>" : asm_attrs.name;

    auto fail = [&](std::string msg, SourceRange src = {}) {
        if (!src.valid()) src = asm_source;
        push_error(errors_out, CompileError::Composition, std::move(msg), src);
    };

    // 1. Collect all instances with auto-id assignment.
    std::vector<std::pair<std::string, SourceRange>> written;
    collect_explicit_ids(doc, asm_idx, written);
    Collected found;
    const auto asm_file = module_of(s.modules, doc.nodes[asm_idx]);
    for (const auto& [id, source] : written) {
        if (found.taken.insert(id).second) continue;
        report_by_version(s.out, s.modules, asm_file, CompileError::Composition,
            "instance id `" + id + "` is used twice in assembly `" + asm_name +
            "`; give each instance its own id", source);
    }
    collect_instances(doc, asm_idx, UINT32_MAX, {}, found);
    const auto& instances = found.instances;
    for (const auto idx : found.stray) {
        report_by_version(s.out, s.modules, asm_file, CompileError::Composition,
            "<" + std::string(builtin_name_from_node_type(doc.nodes[idx].type)) + "> in"
            " assembly `" + asm_name + "` is not drawn: an assembly holds"
            " instances only. Put the solid in a <part> or <def> and place"
            " an instance of it", doc.nodes[idx].source);
    }
    // A transform and a mate would both say where the instance goes.
    auto placed_by_group = [&](std::uint32_t i, SourceRange src) {
        if (instances[i].frames.empty()) return false;
        fail("instance `" + instances[i].id + "` is placed by the transform"
              " of the <group> or <pattern> around it, so it cannot take part"
              " in a mate; move it out of there to mate it, or place what"
              " mates with it by a transform too", src);
        return true;
    };

    // Build id → instance index map (for connect resolution).
    std::unordered_map<std::string, std::uint32_t> id_map;
    for (std::uint32_t i = 0; i < instances.size(); ++i) {
        id_map[instances[i].id] = i;
    }

    // 2. Lower nested at/port mates into Connect entries.
    std::vector<Connect> connects;
    for (std::uint32_t i = 0; i < instances.size(); ++i) {
        const auto& inst = instances[i];
        if (inst.at.empty() && inst.port.empty()) continue;
        if (placed_by_group(i, inst.source)) continue;
        if (inst.at.empty() || inst.port.empty()) {
            fail("instance `" + inst.id +
                  "` requires both `at` and `port` (or neither) for mating",
                  inst.source);
            continue;
        }
        Connect c;
        c.inst_a = i;
        c.port_a = inst.port;
        c.source = inst.source;
        if (inst.parent_inst != UINT32_MAX) {
            // The `at` may be a dotted path for sub-assembly reach (e.g.
            // "plate-bottom.top"). Dotted resolution happens after step 4
            // once each instance's def-local ports are computed.
            c.inst_b = inst.parent_inst;
            c.port_b = inst.at;
        } else {
            // Not nested: `at` starts with the id of the instance it mates to.
            const auto dot = inst.at.find('.');
            const auto to = id_map.find(inst.at.substr(0, dot));
            if (dot == std::string::npos || to == id_map.end() || to->second == i) {
                fail("mating instance `" + inst.id + "` at the top level of"
                      " <assembly> must say which instance it mates to:"
                      " at=\"<instance id>.<port>\", or nest it under that"
                      " instance", inst.source);
                continue;
            }
            c.inst_b = to->second;
            c.port_b = inst.at.substr(dot + 1);
        }
        if (placed_by_group(c.inst_b, inst.source)) continue;
        connects.push_back(c);
    }

    // 3. Collect explicit <connect> elements (direct children of the asm).
    for (auto& child : doc.children(asm_idx)) {
        if (child.dead) continue;
        if (child.type != NodeType::Connect) continue;
        const auto& ca = std::get<ConnectAttrs>(child.attrs);
        const auto split = [](const std::string& s)
            -> std::pair<std::string, std::string> {
            const auto dot = s.find('.');
            if (dot == std::string::npos) return { s, {} };
            return { s.substr(0, dot), s.substr(dot + 1) };
        };
        const auto [id_a, port_a] = split(ca.a);
        const auto [id_b, port_b] = split(ca.b);
        if (!id_map.count(id_a)) {
            fail("<connect>: unknown instance id `" + id_a + "`", child.source);
            continue;
        }
        if (!id_map.count(id_b)) {
            fail("<connect>: unknown instance id `" + id_b + "`", child.source);
            continue;
        }
        if (id_a == id_b) {
            // Self-mate is nonsense in the rigid port-mate model — every
            // instance is rigidly defined, so mating to itself either
            // collapses to identity (vacuous) or over-constrains the
            // single body (impossible). Reject explicitly so it doesn't
            // slip past D3's `cur < other` dedup as a silent no-op.
            fail("<connect>: cannot mate instance `" + id_a +
                  "` to itself", child.source);
            continue;
        }
        Connect c;
        c.inst_a = id_map[id_a]; c.port_a = port_a;
        c.inst_b = id_map[id_b]; c.port_b = port_b;
        c.source = child.source;
        if (placed_by_group(c.inst_a, c.source) ||
            placed_by_group(c.inst_b, c.source)) continue;
        c.allow_interference = ca.allow_interference;
        connects.push_back(c);

        // `cadmlcheck` leaves this pair of instances alone.
        if (ca.allow_interference) {
            auto& pairs = doc.meta.allow_interference_pairs;
            const std::pair<std::string, std::string> p{id_a, id_b};
            if (std::find(pairs.begin(), pairs.end(), p) == pairs.end() &&
                std::find(pairs.begin(), pairs.end(),
                           std::pair{id_b, id_a}) == pairs.end()) {
                pairs.push_back(p);
            }
        }
    }

    // 4. For each instance, validate its def exists and pre-compute its
    // resolved ports, in this file's units.
    auto unit_scale = [&](std::int64_t def_idx) {
        return import_scale(s.modules,
                            module_of(s.modules, doc.nodes[def_idx]), asm_file);
    };
    std::vector<std::vector<ResolvedPort>> instance_ports(instances.size());
    for (std::uint32_t i = 0; i < instances.size(); ++i) {
        const auto& inst = instances[i];
        const auto def_idx = find_def_idx(s, inst.ref);
        if (def_idx < 0) {
            fail("instance `" + inst.id + "` references unknown def `" +
                  inst.ref + "`", inst.source);
            continue;
        }
        instance_ports[i] = collect_ports(
            doc, static_cast<std::uint32_t>(def_idx), asm_idx,
            scopes, s.modules, inst.param_overrides, s.out);
        for (auto& port : instance_ports[i]) {
            port.position = port.position * unit_scale(def_idx);
        }
    }

    // 4b. Resolve dotted port paths (sub-assembly traversal).
    // For every connect side whose name contains a dot, resolve the
    // path against that instance's def and append the result to
    // instance_ports[that_inst] under the dotted name. find_port then
    // works for both direct and dotted names without further changes.
    auto resolve_side = [&](std::uint32_t inst_i, const std::string& port_name) {
        if (port_name.find('.') == std::string::npos) return;
        if (find_port(instance_ports[inst_i], port_name)) return; // already resolved
        const auto def_idx = find_def_idx(s, instances[inst_i].ref);
        if (def_idx < 0) return; // already reported in step 4
        auto resolved = resolve_dotted_port(
            s, def_idx, split_dots(port_name), asm_idx,
            instances[inst_i].source);
        if (resolved) {
            resolved->position = resolved->position * unit_scale(def_idx);
            resolved->name = port_name;
            instance_ports[inst_i].push_back(*resolved);
        }
    };
    for (const auto& c : connects) {
        resolve_side(c.inst_a, c.port_a);
        resolve_side(c.inst_b, c.port_b);
    }

    // 5. Solve the connect graph. Anchor first instance at identity;
    // BFS outward placing each connected instance.
    std::vector<Mat4> transforms(instances.size(), Mat4::identity());
    std::vector<bool> placed(instances.size(), false);

    // Build adjacency: for each instance, list connects that touch it.
    std::vector<std::vector<std::uint32_t>> adj(instances.size());
    for (std::uint32_t k = 0; k < connects.size(); ++k) {
        adj[connects[k].inst_a].push_back(k);
        adj[connects[k].inst_b].push_back(k);
    }

    // Compute the transform that placing `target_inst` via connect `c`
    // (anchored on the already-placed `source_inst`) would produce.
    // Returns nullopt and pushes an error on missing-port failures.
    // No state is modified — caller decides whether to apply the
    // transform (forward edge) or just compare it (back edge / D3).
    auto compute_placement_via_connect =
        [&](std::uint32_t target_inst,
             std::uint32_t source_inst,
             const Connect& c) -> std::optional<Mat4> {
        const std::string& target_port_name =
            (c.inst_a == target_inst) ? c.port_a : c.port_b;
        const std::string& source_port_name =
            (c.inst_a == target_inst) ? c.port_b : c.port_a;
        const auto* tp = find_port(instance_ports[target_inst], target_port_name);
        const auto* sp = find_port(instance_ports[source_inst], source_port_name);
        if (!tp) {
            fail("instance `" + instances[target_inst].id + "`: port `" +
                  target_port_name + "` not found on def `" +
                  instances[target_inst].ref + "`", c.source);
            return std::nullopt;
        }
        if (!sp) {
            fail("instance `" + instances[source_inst].id + "`: port `" +
                  source_port_name + "` not found on def `" +
                  instances[source_inst].ref + "`", c.source);
            return std::nullopt;
        }
        return compute_port_alignment(
            tp->position, tp->normal, tp->up,
            sp->position, sp->normal, sp->up,
            transforms[source_inst]);
    };

    auto place_via_connect = [&](std::uint32_t target_inst,
                                   std::uint32_t source_inst,
                                   const Connect& c) -> bool {
        auto t = compute_placement_via_connect(target_inst, source_inst, c);
        if (!t) return false;
        transforms[target_inst] = *t;
        placed[target_inst] = true;
        return true;
    };

    // True iff back-edge connect `c` is consistent with the BFS
    // placements transforms[c.inst_a] and transforms[c.inst_b] —
    // i.e., the two ports COINCIDE in world space (the port-mate
    // constraint itself: positions equal, normals anti-parallel,
    // up-vectors aligned).
    auto connect_consistent = [&](const Connect& c) -> std::optional<bool> {
        const auto* pa = find_port(instance_ports[c.inst_a], c.port_a);
        const auto* pb = find_port(instance_ports[c.inst_b], c.port_b);
        if (!pa) {
            fail("instance `" + instances[c.inst_a].id + "`: port `" +
                  c.port_a + "` not found on def `" +
                  instances[c.inst_a].ref + "`", c.source);
            return std::nullopt;
        }
        if (!pb) {
            fail("instance `" + instances[c.inst_b].id + "`: port `" +
                  c.port_b + "` not found on def `" +
                  instances[c.inst_b].ref + "`", c.source);
            return std::nullopt;
        }
        auto vec_close = [](Vec3 u, Vec3 v) {
            constexpr double kTol = 1e-3;
            return std::abs(u.x - v.x) <= kTol &&
                    std::abs(u.y - v.y) <= kTol &&
                    std::abs(u.z - v.z) <= kTol;
        };
        // Position coincidence.
        const Vec3 pos_a_w =
            transforms[c.inst_a].transform_point(pa->position);
        const Vec3 pos_b_w =
            transforms[c.inst_b].transform_point(pb->position);
        if (!vec_close(pos_a_w, pos_b_w)) return false;
        // Normal anti-parallel (the port-mate flip).
        const Vec3 nA_w = transforms[c.inst_a]
            .transform_direction(pa->normal.normalized());
        const Vec3 nB_w = transforms[c.inst_b]
            .transform_direction(pb->normal.normalized());
        if (!vec_close(nA_w + nB_w, Vec3{0, 0, 0})) return false;
        // Up-vectors aligned (after Gram-Schmidt against each normal,
        // matching what compute_port_alignment does internally).
        Vec3 ua = pa->up - pa->normal * (pa->up.dot(pa->normal));
        ua = ua.normalized();
        Vec3 ub = pb->up - pb->normal * (pb->up.dot(pb->normal));
        ub = ub.normalized();
        const Vec3 ua_w = transforms[c.inst_a].transform_direction(ua);
        const Vec3 ub_w = transforms[c.inst_b].transform_direction(ub);
        if (!vec_close(ua_w, ub_w)) return false;
        return true;
    };

    // BFS from each connected component's seed (instance 0 first).
    // `component_id[i]` records which component each instance landed
    // in — used below for disconnected-instance reporting.
    //
    // **Edge case**: if a connect's port resolution fails inside
    // `place_via_connect`, that target stays unplaced and is later
    // picked up as a fresh seed — getting counted as a spurious extra
    // component. In practice `place_via_connect` failure already
    // pushes a hard error onto `errors_out`, so the compile fails and
    // the spurious-disconnect warning is moot.
    // Track connect indices that close a cycle (over-constrained-mate
    // back edges). BFS doesn't use them for placement; later we test
    // whether each back edge is *consistent* with the BFS placement
    // and warn if not.
    std::vector<std::uint32_t> back_edges;

    std::vector<std::uint32_t> component_id(instances.size(), UINT32_MAX);
    std::uint32_t next_component = 0;
    for (std::uint32_t seed = 0; seed < instances.size(); ++seed) {
        if (placed[seed]) continue;
        // If the seed has no incoming connects to a placed instance,
        // use it as a fresh anchor at identity.
        placed[seed] = true;
        transforms[seed] = Mat4::identity();
        component_id[seed] = next_component;
        std::queue<std::uint32_t> q;
        q.push(seed);
        while (!q.empty()) {
            const auto cur = q.front(); q.pop();
            for (auto k : adj[cur]) {
                const auto& c = connects[k];
                const auto other = (c.inst_a == cur) ? c.inst_b : c.inst_a;
                if (placed[other]) {
                    // Back edge — both endpoints already placed by an
                    // earlier BFS path. Record for D3 cycle-consistency
                    // analysis below. Skip set-insertion duplicates by
                    // only recording from the lower-indexed side.
                    //
                    // Cross-component guard: if `cur` and `other` are in
                    // different BFS components, this connect is the one
                    // whose forward placement failed (the only way a
                    // would-be neighbor ends up as a separate seed). It
                    // already pushed an error from `place_via_connect`;
                    // re-running the lookup in the D3 loop below would
                    // double-report the same missing-port error.
                    if (cur < other &&
                        component_id[cur] == component_id[other]) {
                        back_edges.push_back(k);
                    }
                    continue;
                }
                if (place_via_connect(other, cur, c)) {
                    component_id[other] = next_component;
                    q.push(other);
                }
            }
        }
        ++next_component;
    }

    // Disconnected-instance detection.
    //
    // A multi-component assembly means the user authored multiple
    // sub-trees that aren't bound by any <connect> or at/port mate.
    // The bundler still places them (each component anchored at
    // identity), but they pile up at the origin and visually overlap.
    // This is almost always unintentional — flag it as a warning so
    // cadml_check can surface it without failing the build.
    //
    // Single-instance assemblies and assemblies that resolve to one
    // component are clean. Component count > 1 → warn, listing the
    // instance IDs in each component beyond the first.
    // An instance that a transform places is where its author put it.
    std::vector<std::vector<std::string>> by_component;
    for (std::uint32_t c = 0; c < next_component; ++c) {
        std::vector<std::string> ids;
        for (std::uint32_t i = 0; i < instances.size(); ++i) {
            if (component_id[i] == c && instances[i].frames.empty()) {
                ids.push_back(instances[i].id);
            }
        }
        if (!ids.empty()) by_component.push_back(std::move(ids));
    }
    if (by_component.size() > 1) {
        std::string msg = "assembly `" + asm_name + "` has " +
            std::to_string(by_component.size()) +
            " disconnected sub-trees (no <connect> or at/port mating"
            " links them; each component anchored at the origin and"
            " will visually overlap):";
        for (std::size_t c = 0; c < by_component.size(); ++c) {
            msg += (c ? "; component " : " component ") + std::to_string(c) + ": ";
            for (std::size_t k = 0; k < by_component[c].size(); ++k) {
                if (k) msg += ", ";
                msg += "`" + by_component[c][k] + "`";
            }
        }
        CompileError w;
        w.category = CompileError::Composition;
        w.message  = std::move(msg);
        w.source   = asm_source;
        warnings_out.push_back(std::move(w));
    }

    // Over-constrained mate detection.
    //
    // Each back edge in the connect graph implies a placement for
    // its target via the source, in addition to whatever the BFS
    // already assigned. If those placements DISAGREE, the user has
    // an over-constrained design — multiple connects forcing
    // inconsistent transforms. ("Under-constrained" in the rigid
    // port-mate model is the same as disconnected, which the
    // disconnected-instance check already catches; the meaningful
    // inverse check is detecting redundant constraints that conflict.)
    //
    // Consistent cycles (the closing edge agrees with the BFS path)
    // are a feature — they document the structure without breaking
    // it. One that does not close can't be built as written.
    for (const auto k : back_edges) {
        const auto& c = connects[k];
        auto consistent = connect_consistent(c);
        if (!consistent) continue;       // port-not-found already errored
        if (*consistent) continue;       // cycle closes consistently

        report_by_version({ errors_out, warnings_out }, s.modules,
            module_of(s.modules, doc.nodes[asm_idx]), CompileError::Composition,
            "assembly `" + asm_name + "`: <connect a=`" +
            instances[c.inst_a].id + "." + c.port_a + "` b=`" +
            instances[c.inst_b].id + "." + c.port_b + "`> closes a cycle whose"
            " closing transform disagrees with the rest of the connect graph"
            " (over-constrained design); remove one of the mates, or correct"
            " the ports", c.source);
    }

    // 6. Build the output: a <part>, or a <def> for an imported assembly.
    const auto as_def = doc.defs.find(asm_attrs.name);
    const bool imported = as_def != doc.defs.end() && as_def->second == asm_idx;
    Node part_node;
    if (imported) {
        part_node.type = NodeType::Def;
        DefAttrs da; da.name = asm_attrs.name;
        part_node.attrs = da;
    } else {
        part_node.type = NodeType::Part;
        PartAttrs pa; pa.name = asm_name;
        part_node.attrs = pa;
    }
    part_node.parent = doc.nodes[asm_idx].parent;
    part_node.source = asm_source;
    const auto part_idx = static_cast<std::uint32_t>(doc.nodes.size());
    doc.nodes.push_back(part_node);
    if (imported) as_def->second = part_idx;

    std::uint32_t prev_child = NO_NODE;
    std::uint32_t first_child = NO_NODE;
    auto append = [&](std::uint32_t child) {
        if (first_child == NO_NODE) first_child = child;
        if (prev_child != NO_NODE) doc.nodes[prev_child].next_sibling = child;
        prev_child = child;
    };

    // The assembly's params stay with it.
    std::vector<Node> params;
    for (const auto& child : doc.children(asm_idx)) {
        if (!child.dead && child.type == NodeType::Param) params.push_back(child);
    }
    for (auto& param : params) {
        param.parent = part_idx;
        param.next_sibling = NO_NODE;
        append(static_cast<std::uint32_t>(doc.nodes.size()));
        doc.nodes.push_back(std::move(param));
    }

    for (std::uint32_t i = 0; i < instances.size(); ++i) {
        const auto& inst = instances[i];

        // The <group>s that place it, as written.
        std::uint32_t holder = part_idx;
        std::uint32_t outermost = NO_NODE;
        for (const auto frame : inst.frames) {
            Node around;
            around.type = NodeType::Group;
            GroupAttrs ga;
            ga.transform = std::get<GroupAttrs>(doc.nodes[frame].attrs).transform;
            around.attrs = ga;
            around.parent = holder;
            around.source = doc.nodes[frame].source;
            const auto idx = static_cast<std::uint32_t>(doc.nodes.size());
            doc.nodes.push_back(around);
            if (holder != part_idx) doc.nodes[holder].first_child = idx;
            if (outermost == NO_NODE) outermost = idx;
            holder = idx;
        }

        // <group id="..." transform="..."> with the solved place.
        Node group_node;
        group_node.type = NodeType::Group;
        GroupAttrs ga;
        ga.id = inst.id;
        ga.transform = mat4_to_transform_string(transforms[i]);
        group_node.attrs = ga;
        group_node.parent = holder;
        group_node.source = inst.source;
        const auto group_idx = static_cast<std::uint32_t>(doc.nodes.size());
        doc.nodes.push_back(group_node);
        if (holder != part_idx) doc.nodes[holder].first_child = group_idx;

        // Bare instance reference inside the group.
        Node inst_node;
        inst_node.type = NodeType::Instance;
        InstanceAttrs ia;
        ia.ref_name = inst.ref;
        ia.param_overrides = inst.param_overrides;
        inst_node.attrs = ia;
        inst_node.parent = group_idx;
        inst_node.source = inst.source;
        const auto inst_idx = static_cast<std::uint32_t>(doc.nodes.size());
        doc.nodes.push_back(inst_node);
        doc.nodes[group_idx].first_child = inst_idx;
        if (outermost == NO_NODE) s.placed.emplace(group_idx, transforms[i]);
        append(outermost == NO_NODE ? group_idx : outermost);
    }
    doc.nodes[part_idx].first_child = first_child;
    doc.meta.assembly_parts.push_back(asm_name);

    // 7. Splice the part in place of the assembly.
    const auto parent_idx = doc.nodes[asm_idx].parent;
    const auto following_idx = doc.nodes[asm_idx].next_sibling;
    std::uint32_t synthetic_head = NO_NODE;
    for (std::uint32_t j = 0; j < doc.nodes.size(); ++j) {
        if (doc.nodes[j].parent == NO_NODE && !doc.nodes[j].dead) {
            synthetic_head = j; break;
        }
    }
    std::uint32_t* hp = (parent_idx == NO_NODE) ? &synthetic_head : nullptr;
    const auto anchor = unlink_from_parent(doc, asm_idx, hp);
    splice_after(doc, parent_idx, hp, anchor, part_idx, part_idx, following_idx);

    // Update doc.exports if the assembly was an export.
    if (asm_attrs.name.empty()) {
        // anonymous assembly — replace <anonymous> entry if present
        if (auto it = doc.exports.find("<anonymous>"); it != doc.exports.end()
            && it->second == asm_idx) {
            doc.exports["<anonymous>"] = part_idx;
        }
    } else {
        if (auto it = doc.exports.find(asm_attrs.name); it != doc.exports.end()
            && it->second == asm_idx) {
            doc.exports[asm_attrs.name] = part_idx;
        }
    }

    // Mark the entire original assembly subtree dead — its nodes
    // (instances with at/port, original <connect>s, etc.) have been
    // replaced by the synthesised <part>'s structure.
    for (auto idx : collect_subtree(doc, asm_idx)) {
        doc.nodes[idx].dead = true;
    }
    s.open.erase(asm_idx);
}

}  // namespace

void compile_assemblies(Document& doc, const ParamsByFile& scopes,
                         const Modules& modules, Diagnostics out) {
    // Inside-out for nested <assembly> elements. An imported assembly is
    // compiled into a <def>, before any assembly that reaches into it.
    Solver s{ doc, scopes, modules, out, {}, {} };
    while (true) {
        std::uint32_t target = NO_NODE;
        for (std::uint32_t i = 0; i < doc.nodes.size(); ++i) {
            if (doc.nodes[i].dead) continue;
            if (doc.nodes[i].type != NodeType::Assembly) continue;
            bool has_nested = false;
            for (auto idx : collect_subtree(doc, i)) {
                if (idx != i && !doc.nodes[idx].dead &&
                    doc.nodes[idx].type == NodeType::Assembly) {
                    has_nested = true; break;
                }
            }
            if (!has_nested) { target = i; break; }
        }
        if (target == NO_NODE) break;
        compile_one_assembly(s, target);
    }
}

}  // namespace cadml::compile::detail
