// SPDX-License-Identifier: AGPL-3.0-only
#include "GizmoLogic.hpp"

#include "Registry.hpp"

#include <libslic3r/AABBMesh.hpp>
#include <libslic3r/LayOnFace.hpp>
#include <libslic3r/Point.hpp>
#include <libslic3r/TriangleMesh.hpp>
#include <libslic3r/TriangleSelector.hpp>
#include <libslic3r/libslic3r.h>

#include <admesh/stl.h>

#include <Eigen/Geometry>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <queue>
#include <set>
#include <string>
#include <vector>

namespace Slic3r::AISlicer {

namespace {

constexpr double COORD = 100000; // bound of a coordinate input, mm

double rad(double deg) { return deg * PI / 180.; }

Vec3d to_vec3(const json& a) { return {a[0].get<double>(), a[1].get<double>(), a[2].get<double>()}; }

json number(double min, double max) { return {{"type", "number"}, {"minimum", min}, {"maximum", max}}; }
json point_property()
{
    return {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", number(-COORD, COORD)}};
}
// {name: {properties...}} with every property required.
json rule_variant(const std::string& name, const json& properties)
{
    json required = json::array();
    for (const auto& [key, value] : properties.items())
        required.push_back(key);
    return {{"type", "object"},
            {"required", {name}},
            {"properties", {{name, {{"type", "object"}, {"required", required}, {"properties", properties}, {"additionalProperties", false}}}}},
            {"additionalProperties", false}};
}

// Unit facet normals in world coordinates.
std::vector<Vec3d> world_normals(const indexed_triangle_set& its, const Transform3d& world)
{
    const Matrix3d     m = world.linear().inverse().transpose();
    std::vector<Vec3d> out;
    out.reserve(its.indices.size());
    for (const Vec3f& n : its_face_normals(its))
        out.push_back((m * n.cast<double>()).normalized());
    return out;
}

std::vector<Vec3d> world_vertices(const indexed_triangle_set& its, const Transform3d& world)
{
    std::vector<Vec3d> out;
    out.reserve(its.vertices.size());
    for (const Vec3f& v : its.vertices)
        out.push_back(world * v.cast<double>());
    return out;
}

std::vector<int> seed_facets(const indexed_triangle_set& its, const Transform3d& world, const json& seed)
{
    indexed_triangle_set w;
    w.indices = its.indices;
    for (const Vec3d& v : world_vertices(its, world))
        w.vertices.push_back(v.cast<float>());
    const Vec3d point = to_vec3(seed["point"]);
    int         start = -1;
    Vec3d       closest;
    const double d2   = AABBMesh(w).squared_distance(point, start, closest);
    if (start < 0 || std::sqrt(d2) > SEED_TOLERANCE_MM)
        throw ToolError("INVALID_ARGUMENT", "The seed point is not on the surface of the part (within 1 mm)");
    // The gizmo's smart fill: spread to a neighbour whose normal is within the angle of this facet's.
    const std::vector<Vec3d>   normals   = world_normals(its, world);
    const std::vector<Vec3i32> neighbors = its_face_neighbors(its);
    const double               limit     = std::cos(rad(seed["angle_deg"].get<double>())) - EPSILON;
    std::vector<bool>          visited(its.indices.size(), false);
    std::queue<int>            queue;
    queue.push(start);
    visited[start] = true;
    std::vector<int> out;
    while (!queue.empty()) {
        const int f = queue.front();
        queue.pop();
        out.push_back(f);
        for (int n : neighbors[f])
            if (n >= 0 && !visited[n] && std::clamp(normals[n].dot(normals[f]), 0., 1.) >= limit) {
                visited[n] = true;
                queue.push(n);
            }
    }
    std::sort(out.begin(), out.end());
    return out;
}

} // namespace

json paint_rule_property()
{
    const json facets = {{"type", "array"},
                         {"minItems", 1},
                         {"maxItems", MAX_RULE_FACETS},
                         {"items", {{"type", "integer"}, {"minimum", 0}, {"maximum", std::numeric_limits<int>::max()}}}};
    return {{"oneOf", json::array({rule_variant("overhang", {{"max_angle_deg", number(0, 90)}}),
                                   rule_variant("height", {{"z_min", number(-COORD, COORD)}, {"z_max", number(-COORD, COORD)}}),
                                   rule_variant("box", {{"min", point_property()}, {"max", point_property()}}),
                                   rule_variant("normal", {{"direction", point_property()}, {"tolerance_deg", number(0, 180)}}),
                                   rule_variant("facets", {{"indices", facets}}),
                                   rule_variant("seed", {{"point", point_property()}, {"angle_deg", number(0, 180)}}),
                                   {{"type", "object"},
                                    {"required", {"all"}},
                                    {"properties", {{"all", {{"const", true}}}}},
                                    {"additionalProperties", false}}})}};
}

json paint_combine_property() { return {{"enum", {"add", "replace", "subtract"}}, {"default", "add"}}; }

PaintCombine parse_paint_combine(const std::string& name)
{
    return name == "replace" ? PaintCombine::Replace : name == "subtract" ? PaintCombine::Subtract : PaintCombine::Add;
}

std::vector<int> rule_facets(const indexed_triangle_set& its, const Transform3d& world, const json& rule)
{
    const int        count = int(its.indices.size());
    std::vector<int> out;
    if (rule.contains("all")) {
        for (int f = 0; f < count; ++f)
            out.push_back(f);
    } else if (rule.contains("facets")) {
        std::set<int> ids;
        for (const json& i : rule["facets"]["indices"]) {
            const long long f = i.get<long long>();
            if (f >= count)
                throw ToolError("INVALID_ARGUMENT", "Facet " + std::to_string(f) + " does not exist; the part has facets 0 to " +
                                                        std::to_string(count - 1));
            ids.insert(int(f));
        }
        out.assign(ids.begin(), ids.end());
    } else if (rule.contains("seed")) {
        out = seed_facets(its, world, rule["seed"]);
    } else if (rule.contains("box")) {
        const Vec3d              lo = to_vec3(rule["box"]["min"]), hi = to_vec3(rule["box"]["max"]);
        if ((hi - lo).minCoeff() < 0)
            throw ToolError("INVALID_ARGUMENT", "The box's min is above its max on some axis");
        const std::vector<Vec3d> v  = world_vertices(its, world);
        const Vec3d              e  = Vec3d::Constant(1e-6);
        for (int f = 0; f < count; ++f)
            if (std::all_of(its.indices[f].begin(), its.indices[f].end(), [&](int i) {
                    return (v[i] - (lo - e)).minCoeff() >= 0 && ((hi + e) - v[i]).minCoeff() >= 0;
                }))
                out.push_back(f);
    } else {
        // overhang and normal: the facet's normal within an angle of a direction (inclusive).
        Vec3d  dir   = -Vec3d::UnitZ();
        double angle = 0;
        if (rule.contains("overhang")) {
            angle = rule["overhang"]["max_angle_deg"];
        } else {
            dir   = to_vec3(rule["normal"]["direction"]);
            angle = rule["normal"]["tolerance_deg"];
            if (dir.norm() < 1e-9)
                throw ToolError("INVALID_ARGUMENT", "The normal rule's direction is a zero vector");
            dir.normalize();
        }
        const double             limit   = std::cos(rad(angle)) - 1e-6;
        const std::vector<Vec3d> normals = world_normals(its, world);
        for (int f = 0; f < count; ++f)
            if (normals[f].dot(dir) >= limit)
                out.push_back(f);
    }
    return out;
}

void paint_rule(TriangleSelector& selector, const indexed_triangle_set& its, const Transform3d& world, const json& rule,
                EnforcerBlockerType state, PaintCombine combine)
{
    if (combine == PaintCombine::Replace)
        selector.reset();
    const EnforcerBlockerType paint = combine == PaintCombine::Subtract ? EnforcerBlockerType::NONE : state;
    if (rule.contains("height")) {
        const double z0 = rule["height"]["z_min"], z1 = rule["height"]["z_max"];
        if (z1 <= z0)
            throw ToolError("INVALID_ARGUMENT", "The height rule's z_max must be above its z_min");
        if (its.indices.empty())
            return;
        // The height range brush: every facet crossing the slab, split along its faces.
        Transform3d no_translate = world;
        no_translate.translation() = Vec3d::Zero();
        selector.select_patch(0,
                              TriangleSelector::SinglePointCursor::cursor_factory(float(z0), Vec3f::Zero(), float(z1 - z0), world,
                                                                                  TriangleSelector::ClippingPlane()),
                              paint, no_translate, /*triangle_splitting=*/true);
        return;
    }
    for (int f : rule_facets(its, world, rule))
        selector.set_facet(f, paint);
}

PaintArea painted_area(const TriangleSelector& selector, const Transform3d& world, EnforcerBlockerType state)
{
    std::vector<int>           source;
    const indexed_triangle_set its = selector.get_facets_strict(state, &source);
    PaintArea                  a;
    for (const stl_triangle_vertex_indices& t : its.indices) {
        const Vec3d p0 = world * its.vertices[t[0]].cast<double>(), p1 = world * its.vertices[t[1]].cast<double>(),
                    p2 = world * its.vertices[t[2]].cast<double>();
        a.area_mm2 += 0.5 * (p1 - p0).cross(p2 - p0).norm();
    }
    a.facets = std::set<int>(source.begin(), source.end()).size();
    return a;
}

PaintArea rule_area(const TriangleMesh& mesh, const Transform3d& world, const json& rule)
{
    TriangleSelector selector(mesh);
    paint_rule(selector, mesh.its, world, rule, EnforcerBlockerType::ENFORCER, PaintCombine::Add);
    return painted_area(selector, world, EnforcerBlockerType::ENFORCER);
}

CutPlane parse_cut_plane(const json& plane)
{
    if (plane.contains("z"))
        return {Vec3d(0, 0, plane["z"].get<double>()), Vec3d::UnitZ()};
    const Vec3d n = to_vec3(plane["normal"]);
    if (n.norm() < 1e-9)
        throw ToolError("INVALID_ARGUMENT", "The cut plane's normal is a zero vector");
    return {to_vec3(plane["point"]), n.normalized()};
}

bool plane_crosses(const indexed_triangle_set& its, const Transform3d& world, const CutPlane& plane)
{
    bool above = false, below = false;
    for (const Vec3f& v : its.vertices) {
        const double d = (world * v.cast<double>() - plane.point).dot(plane.normal);
        above |= d > 1e-4;
        below |= d < -1e-4;
        if (above && below)
            return true;
    }
    return false;
}

Transform3d cut_matrix(const CutPlane& plane, const Vec3d& instance_offset)
{
    Transform3d m = Transform3d::Identity();
    m.translate(plane.point - instance_offset);
    m.rotate(Eigen::Quaterniond::FromTwoVectors(Vec3d::UnitZ(), plane.normal));
    return m;
}

int lay_flat_plane(const std::vector<LayOnFacePlane>& planes, const Transform3d& instance_matrix_no_offset, const std::string& face,
                   const Vec3d* world_normal, const Vec3d& centroid)
{
    if (planes.empty())
        return -1;
    if (world_normal != nullptr)
        // A normal n (object) points along M^-T n after the instance matrix M, so a world direction d is M^T d.
        return find_plane_by_normal(planes, instance_matrix_no_offset.linear().transpose() * *world_normal);
    if (face == "lowest_cg") {
        const Matrix3d m      = instance_matrix_no_offset.linear();
        const Matrix3d m_n    = m.inverse().transpose();
        int            best   = -1;
        double         best_h = std::numeric_limits<double>::max();
        for (size_t i = 0; i < planes.size(); ++i) {
            const double h = (m * (planes[i].center - centroid)).dot((m_n * planes[i].normal).normalized());
            if (h < best_h - 1e-9) {
                best_h = h;
                best   = int(i);
            }
        }
        return best;
    }
    return find_largest_plane(planes);
}

std::string paint_digest(const TriangleSelector::TriangleSplittingData& data)
{
    std::uint64_t h   = 1469598103934665603ULL;
    auto          mix = [&h](std::uint64_t v) {
        for (int i = 0; i < 8; ++i, v >>= 8) {
            h ^= v & 0xff;
            h *= 1099511628211ULL;
        }
    };
    for (const TriangleSelector::TriangleBitStreamMapping& t : data.triangles_to_split) {
        mix(std::uint64_t(t.triangle_idx));
        mix(std::uint64_t(t.bitstream_start_idx));
    }
    mix(data.bitstream.size());
    for (bool b : data.bitstream)
        mix(b ? 1 : 0);
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(h));
    return buf;
}

Vec3d mesh_centroid(const indexed_triangle_set& its)
{
    // Signed tetrahedra from the origin to each facet.
    double volume = 0;
    Vec3d  sum    = Vec3d::Zero();
    for (const stl_triangle_vertex_indices& t : its.indices) {
        const Vec3d  a = its.vertices[t[0]].cast<double>(), b = its.vertices[t[1]].cast<double>(), c = its.vertices[t[2]].cast<double>();
        const double v = a.dot(b.cross(c)) / 6.;
        volume += v;
        sum += v * (a + b + c) / 4.;
    }
    if (std::abs(volume) > 1e-12)
        return sum / volume;
    Vec3d mean = Vec3d::Zero();
    for (const Vec3f& v : its.vertices)
        mean += v.cast<double>();
    return its.vertices.empty() ? mean : Vec3d(mean / double(its.vertices.size()));
}

} // namespace Slic3r::AISlicer
