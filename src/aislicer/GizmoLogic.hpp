// SPDX-License-Identifier: AGPL-3.0-only
// The parts of the semantic gizmo tools (docs/plan/03-tool-catalog.md, "Painting" and model.cut,
// model.lay_flat) that need no GUI: which facets a paint rule selects, painting them into a
// volume's TriangleSelector, painted areas, the cut plane and the lay-flat face choice.
// "World" coordinates are the volume's mesh coordinates mapped by `world`: the first instance's
// matrix times the volume's.
#pragma once

#include "Registry.hpp"

#include <libslic3r/LayOnFace.hpp>
#include <libslic3r/Point.hpp>
#include <libslic3r/TriangleMesh.hpp>
#include <libslic3r/TriangleSelector.hpp>

#include <cstddef>
#include <string>
#include <vector>

namespace Slic3r::AISlicer {

// The most facet indices a `facets` rule takes.
constexpr std::size_t MAX_RULE_FACETS = 100000;
// How far (mm) a `seed` point may lie from the surface.
constexpr double SEED_TOLERANCE_MM = 1.0;

// The JSON Schema of the shared `rule` input, and of `combine`.
json paint_rule_property();
json paint_combine_property();

enum class PaintCombine { Add, Replace, Subtract };
PaintCombine parse_paint_combine(const std::string& name);

// The original-mesh facets that a rule other than `height` selects, ascending. Throws ToolError
// INVALID_ARGUMENT for an index out of range or a seed point off the surface.
std::vector<int> rule_facets(const indexed_triangle_set& its, const Transform3d& world, const json& rule);

// Paints `rule` into `selector` (a selector of the volume's mesh holding its current paint):
// `state` on the matched area, or NONE when combine is Subtract; Replace resets the selector first.
// Whole facets of the original mesh are set, except by the `height` rule, which splits facets at
// the slab's faces as the gizmo's height range tool does.
void paint_rule(TriangleSelector& selector, const indexed_triangle_set& its, const Transform3d& world, const json& rule,
                EnforcerBlockerType state, PaintCombine combine);

struct PaintArea
{
    std::size_t facets   = 0; // original-mesh facets with some of the area
    double      area_mm2 = 0; // world area
};
// The area of `selector` painted in `state`.
PaintArea painted_area(const TriangleSelector& selector, const Transform3d& world, EnforcerBlockerType state);
// The area `rule` selects on an unpainted copy of the mesh.
PaintArea rule_area(const TriangleMesh& mesh, const Transform3d& world, const json& rule);

// A cut plane in world coordinates; `normal` is a unit vector towards the upper part.
struct CutPlane
{
    Vec3d point;
    Vec3d normal;
};
// model.cut's `plane`: {point, normal} or {z}. INVALID_ARGUMENT for a zero normal.
CutPlane parse_cut_plane(const json& plane);
// Whether the plane has some of the mesh (mapped by `world`) on each side.
bool plane_crosses(const indexed_triangle_set& its, const Transform3d& world, const CutPlane& plane);
// The matrix Cut takes (as GLGizmoCut3D::get_cut_matrix builds it): the plane relative to the
// instance offset, its Z axis along the normal.
Transform3d cut_matrix(const CutPlane& plane, const Vec3d& instance_offset);

// The face model.lay_flat lays an object on, an index into `planes` (lay_on_face_planes, computed
// with `instance_matrix_no_offset`): "largest" is find_largest_plane, the gizmo's largest face;
// "lowest_cg" the face whose plane is nearest to `centroid` (object coordinates); with
// `world_normal`, the face whose normal is nearest to it after the instance rotation. -1 when
// there is no face.
int lay_flat_plane(const std::vector<LayOnFacePlane>& planes, const Transform3d& instance_matrix_no_offset, const std::string& face,
                   const Vec3d* world_normal, const Vec3d& centroid);
// A digest of painted data (hex FNV-1a of its split triangles and bitstream): equal data, equal
// digest. project.state reports it so a client can tell whether paint changed.
std::string paint_digest(const TriangleSelector::TriangleSplittingData& data);

// The centre of mass of a closed mesh, or the mean of its vertices when it encloses no volume.
Vec3d mesh_centroid(const indexed_triangle_set& its);

} // namespace Slic3r::AISlicer
