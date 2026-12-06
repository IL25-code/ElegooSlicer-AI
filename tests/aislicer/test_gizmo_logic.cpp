// SPDX-License-Identifier: AGPL-3.0-only
// Model pulls in libslic3r's SVG import, which needs nanosvg's implementation in one file of the
// test binary, as in the libslic3r and fff_print suites; first, before anything includes the header.
#define NANOSVG_IMPLEMENTATION
#include <nanosvg/nanosvg.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "GizmoLogic.hpp"
#include "Registry.hpp"
#include "Schema.hpp"

#include <libslic3r/Geometry.hpp>
#include <libslic3r/LayOnFace.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/Point.hpp>
#include <libslic3r/TriangleMesh.hpp>
#include <libslic3r/TriangleSelector.hpp>
#include <libslic3r/libslic3r.h>

#include <functional>
#include <string>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::AISlicer;
using Catch::Matchers::WithinAbs;

namespace {

// A 20 mm cube from (0,0,0) to (20,20,20), 12 facets.
const TriangleMesh& cube()
{
    static const TriangleMesh mesh(its_make_cube(20, 20, 20));
    return mesh;
}

std::string error_code(const std::function<void()>& f)
{
    try {
        f();
    } catch (const ToolError& e) {
        return e.code();
    }
    return "";
}

std::vector<Vec3f> normals_of(const std::vector<int>& facets)
{
    std::vector<Vec3f> out;
    for (int f : facets)
        out.push_back(its_face_normal(cube().its, f));
    return out;
}

PaintArea paint(TriangleSelector& s, const json& rule, PaintCombine combine = PaintCombine::Add,
                EnforcerBlockerType state = EnforcerBlockerType::ENFORCER)
{
    paint_rule(s, cube().its, Transform3d::Identity(), rule, state, combine);
    return painted_area(s, Transform3d::Identity(), state);
}

} // namespace

TEST_CASE("Every rule variant passes the rule schema and malformed rules do not", "[AISlicer][GizmoLogic]")
{
    const json schema = paint_rule_property();
    for (const json& rule : {json{{"overhang", {{"max_angle_deg", 45}}}}, json{{"height", {{"z_min", 1}, {"z_max", 2}}}},
                             json{{"box", {{"min", {0, 0, 0}}, {"max", {1, 1, 1}}}}},
                             json{{"normal", {{"direction", {0, 0, 1}}, {"tolerance_deg", 5}}}}, json{{"facets", {{"indices", {1, 2}}}}},
                             json{{"seed", {{"point", {0, 0, 0}}, {"angle_deg", 30}}}}, json{{"all", true}}})
        CHECK_NOTHROW(validate(schema, rule));
    CHECK_THROWS_AS(validate(schema, json{{"overhang", {{"max_angle_deg", 91}}}}), ToolError);
    CHECK_THROWS_AS(validate(schema, json{{"facets", {{"indices", json::array()}}}}), ToolError);
    CHECK_THROWS_AS(validate(schema, json{{"all", false}}), ToolError);
    CHECK_THROWS_AS(validate(schema, json{{"all", true}, {"overhang", {{"max_angle_deg", 45}}}}), ToolError);
}

TEST_CASE("The overhang rule selects facets facing down within the angle", "[AISlicer][GizmoLogic]")
{
    const std::vector<int> down = rule_facets(cube().its, Transform3d::Identity(), {{"overhang", {{"max_angle_deg", 45}}}});
    REQUIRE(down.size() == 2);
    for (const Vec3f& n : normals_of(down))
        CHECK_THAT(n.z(), WithinAbs(-1, 1e-6));

    // Tilted 30° about X, the bottom faces 30° from straight down: in at 45°, out at 20°.
    const Transform3d tilted = Geometry::rotation_transform(Vec3d(30. * PI / 180., 0, 0));
    CHECK(rule_facets(cube().its, tilted, {{"overhang", {{"max_angle_deg", 45}}}}).size() == 2);
    CHECK(rule_facets(cube().its, tilted, {{"overhang", {{"max_angle_deg", 20}}}}).empty());
}

TEST_CASE("The normal, box, facets and all rules select the expected facets", "[AISlicer][GizmoLogic]")
{
    const Transform3d      I  = Transform3d::Identity();
    const std::vector<int> px = rule_facets(cube().its, I, {{"normal", {{"direction", {2, 0, 0}}, {"tolerance_deg", 10}}}});
    REQUIRE(px.size() == 2);
    for (const Vec3f& n : normals_of(px))
        CHECK_THAT(n.x(), WithinAbs(1, 1e-6));
    CHECK(rule_facets(cube().its, I, {{"box", {{"min", {-1, -1, -1}}, {"max", {21, 21, 0.5}}}}}).size() == 2);
    CHECK(rule_facets(cube().its, I, {{"box", {{"min", {-1, -1, -1}}, {"max", {21, 21, 21}}}}}).size() == 12);
    CHECK(rule_facets(cube().its, I, {{"facets", {{"indices", {3, 0, 3}}}}}) == std::vector<int>{0, 3});
    CHECK(rule_facets(cube().its, I, {{"all", true}}).size() == 12);
    CHECK(error_code([&] { rule_facets(cube().its, I, {{"facets", {{"indices", {12}}}}}); }) == "INVALID_ARGUMENT");
    CHECK(error_code([&] { rule_facets(cube().its, I, {{"box", {{"min", {1, 0, 0}}, {"max", {0, 1, 1}}}}}); }) == "INVALID_ARGUMENT");
    CHECK(error_code([&] { rule_facets(cube().its, I, {{"normal", {{"direction", {0, 0, 0}}, {"tolerance_deg", 1}}}}); }) ==
          "INVALID_ARGUMENT");
}

TEST_CASE("The seed rule fills across edges within the angle from the facet at the point", "[AISlicer][GizmoLogic]")
{
    const Transform3d      I   = Transform3d::Identity();
    const std::vector<int> top = rule_facets(cube().its, I, {{"seed", {{"point", {10, 10, 20}}, {"angle_deg", 30}}}});
    REQUIRE(top.size() == 2);
    for (const Vec3f& n : normals_of(top))
        CHECK_THAT(n.z(), WithinAbs(1, 1e-6));
    CHECK(rule_facets(cube().its, I, {{"seed", {{"point", {10, 10, 20.5}}, {"angle_deg", 90}}}}).size() == 12);
    CHECK(error_code([&] { rule_facets(cube().its, I, {{"seed", {{"point", {10, 10, 30}}, {"angle_deg", 30}}}}); }) == "INVALID_ARGUMENT");
}

TEST_CASE("Painted areas follow the rule and the world scale", "[AISlicer][GizmoLogic]")
{
    CHECK_THAT(rule_area(cube(), Transform3d::Identity(), {{"all", true}}).area_mm2, WithinAbs(2400, 1e-3));
    CHECK(rule_area(cube(), Transform3d::Identity(), {{"all", true}}).facets == 12);
    CHECK_THAT(rule_area(cube(), Geometry::scale_transform(2.), {{"all", true}}).area_mm2, WithinAbs(9600, 1e-2));
    // The height brush splits the side walls at the slab: 4 sides x 20 mm x 5 mm, within the split resolution.
    const PaintArea slab = rule_area(cube(), Transform3d::Identity(), {{"height", {{"z_min", 5}, {"z_max", 10}}}});
    CHECK_THAT(slab.area_mm2, WithinAbs(400, 20));
    CHECK(slab.facets == 8);
    CHECK(rule_area(cube(), Transform3d::Identity(), {{"height", {{"z_min", 30}, {"z_max", 40}}}}).facets == 0);
    CHECK(error_code([] { rule_area(cube(), Transform3d::Identity(), {{"height", {{"z_min", 5}, {"z_max", 5}}}}); }) == "INVALID_ARGUMENT");
}

TEST_CASE("Combine modes add to, replace and subtract from the existing paint", "[AISlicer][GizmoLogic]")
{
    const json       top    = {{"normal", {{"direction", {0, 0, 1}}, {"tolerance_deg", 1}}}};
    const json       bottom = {{"overhang", {{"max_angle_deg", 1}}}};
    TriangleSelector s(cube());
    CHECK(paint(s, top).facets == 2);
    CHECK(paint(s, bottom).facets == 4);
    CHECK(paint(s, bottom, PaintCombine::Replace).facets == 2);
    CHECK(paint(s, bottom, PaintCombine::Subtract).facets == 0);
    // Subtract clears whatever state the matched area has; the rest keeps its paint.
    paint(s, {{"all", true}}, PaintCombine::Add, EnforcerBlockerType::BLOCKER);
    paint(s, top, PaintCombine::Subtract);
    CHECK(painted_area(s, Transform3d::Identity(), EnforcerBlockerType::BLOCKER).facets == 10);
}

TEST_CASE("The paint digest changes with the paint and only with it", "[AISlicer][GizmoLogic]")
{
    TriangleSelector a(cube()), b(cube());
    CHECK(paint_digest(a.serialize()) == paint_digest(b.serialize()));
    paint(a, {{"facets", {{"indices", {0}}}}});
    CHECK(paint_digest(a.serialize()) != paint_digest(b.serialize()));
    paint(b, {{"facets", {{"indices", {0}}}}});
    CHECK(paint_digest(a.serialize()) == paint_digest(b.serialize()));
}

TEST_CASE("Cut planes parse, normalise and tell whether they cross a mesh", "[AISlicer][GizmoLogic]")
{
    const CutPlane z = parse_cut_plane({{"z", 5}});
    CHECK_THAT(z.point.z(), WithinAbs(5, 1e-12));
    CHECK_THAT(z.normal.z(), WithinAbs(1, 1e-12));
    const CutPlane tilted = parse_cut_plane({{"point", {10, 10, 10}}, {"normal", {0, 2, 2}}});
    CHECK_THAT(tilted.normal.norm(), WithinAbs(1, 1e-12));
    CHECK(error_code([] { parse_cut_plane({{"point", {0, 0, 0}}, {"normal", {0, 0, 0}}}); }) == "INVALID_ARGUMENT");

    const Transform3d I = Transform3d::Identity();
    CHECK(plane_crosses(cube().its, I, parse_cut_plane({{"z", 10}})));
    CHECK_FALSE(plane_crosses(cube().its, I, parse_cut_plane({{"z", 25}})));
    CHECK_FALSE(plane_crosses(cube().its, I, parse_cut_plane({{"z", 0}}))); // touching is not cutting
    CHECK(plane_crosses(cube().its, I, tilted));
    CHECK(plane_crosses(cube().its, Geometry::translation_transform(Vec3d(0, 0, 20)), parse_cut_plane({{"z", 25}})));
}

TEST_CASE("The cut matrix puts the plane at its point relative to the instance, Z along the normal", "[AISlicer][GizmoLogic]")
{
    const Transform3d m = cut_matrix(parse_cut_plane({{"point", {10, 20, 30}}, {"normal", {1, 0, 0}}}), Vec3d(10, 0, 0));
    CHECK((m * Vec3d::Zero() - Vec3d(0, 20, 30)).norm() < 1e-12);
    CHECK((m.linear() * Vec3d::UnitZ() - Vec3d::UnitX()).norm() < 1e-12);
    // A horizontal plane gives the matrix Plater::cut_horizontal builds.
    const Transform3d h = cut_matrix(parse_cut_plane({{"z", 7}}), Vec3d(50, 60, 0));
    CHECK(h.isApprox(Geometry::translation_transform(Vec3d(0, 0, 7) - Vec3d(50, 60, 0))));
}

TEST_CASE("Lay flat picks the gizmo's largest face, a face by normal, or the lowest centre of mass", "[AISlicer][GizmoLogic]")
{
    Model        model;
    ModelObject* o = model.add_object();
    // A roof prism 10 wide, 40 long, 20 high: each roof (825 mm²) is larger than the base (400 mm²).
    o->add_volume(TriangleMesh(its_make_prism(10, 40, 20)), ModelVolumeType::MODEL_PART, false);
    o->add_instance();
    const Transform3d                 inst   = o->instances.front()->get_matrix_no_offset();
    const std::vector<LayOnFacePlane> planes = lay_on_face_planes(*o, inst);
    REQUIRE(planes.size() >= 3);
    const int largest = lay_flat_plane(planes, inst, "largest", nullptr, Vec3d::Zero());
    REQUIRE(largest >= 0);
    CHECK(largest == find_largest_plane(planes));
    CHECK(planes[largest].normal.z() > 0.2); // a roof, not the base
    const Vec3d down(0, 0, -1);
    const int   base = lay_flat_plane(planes, inst, "largest", &down, Vec3d::Zero());
    REQUIRE(base >= 0);
    CHECK_THAT(planes[base].normal.z(), WithinAbs(-1, 1e-6));

    // A 10 x 10 x 40 column has its centre of mass lowest on a long side.
    Model        m2;
    ModelObject* col = m2.add_object();
    col->add_volume(TriangleMesh(its_make_cube(10, 10, 40)), ModelVolumeType::MODEL_PART, false);
    col->add_instance();
    const Transform3d                 ci = col->instances.front()->get_matrix_no_offset();
    const std::vector<LayOnFacePlane> cp = lay_on_face_planes(*col, ci);
    const Vec3d                       cg = mesh_centroid(col->raw_indexed_triangle_set());
    CHECK((cg - Vec3d(5, 5, 20)).norm() < 1e-6);
    const int low = lay_flat_plane(cp, ci, "lowest_cg", nullptr, cg);
    REQUIRE(low >= 0);
    CHECK_THAT(cp[low].normal.z(), WithinAbs(0, 1e-6));
    CHECK(lay_flat_plane({}, ci, "largest", nullptr, cg) == -1);
}
