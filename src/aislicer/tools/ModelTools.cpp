// SPDX-License-Identifier: AGPL-3.0-only
// model.* tools (docs/plan/03-tool-catalog.md, "Model"). M1: model.import.
#include "Tools.hpp"

#include "../AutomationScope.hpp"
#include "../Dispatcher.hpp"
#include "../PathPolicy.hpp"
#include "../Registry.hpp"

#include <cstddef>
#include <chrono>
#include <libslic3r/BoundingBox.hpp>
#include <libslic3r/Format/ProjectStrategy.hpp>
#include <libslic3r/Utils.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/Point.hpp>
#include <slic3r/GUI/Plater.hpp>

#include <boost/filesystem/path.hpp>

#include <string>
#include <utility>
#include <vector>

namespace Slic3r::AISlicer {

namespace {

json vec3(const Vec3d& v) { return json::array({v.x(), v.y(), v.z()}); }

json object_json(const ModelObject& o)
{
    json j = {{"object_id", o.id().id}, {"name", o.name}, {"volumes", o.volumes.size()}, {"instances", o.instances.size()}};
    if (!o.instances.empty()) {
        const BoundingBoxf3 bb = o.instance_bounding_box(0);
        j["bbox"]              = {{"min", vec3(bb.min)}, {"max", vec3(bb.max)}};
    }
    return j;
}

} // namespace

void register_model_tools(Registry& registry)
{
    ToolDef t;
    t.name        = "model.import";
    t.title       = "Import model files";
    t.description = "Add the objects of STL, STEP, OBJ, 3MF or other model files to the plate, as File > Import does, "
                    "as one undo step named \"AI: model.import\". Paths are absolute or start with ~/ and must lie in "
                    "the home folder outside hidden folders. Only geometry is loaded, not a project's settings.";
    t.read_only    = false;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"paths"}},
                      {"properties",
                       {{"paths", {{"type", "array"}, {"minItems", 1}, {"maxItems", 100}, {"items", path_property()}}},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        const PathPolicy                     policy = default_path_policy(data_dir());
        std::vector<boost::filesystem::path> paths;
        for (const std::string p : args["paths"])
            paths.push_back(check_read_path(policy, p));

        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater&        p = plater();
                AutomationScope     scope(ctx, "model.import");
                std::vector<size_t> loaded = p.load_files(paths, LoadStrategy::LoadModel, /*ask_multi=*/false);
                if (loaded.empty())
                    throw ToolError("INVALID_ARGUMENT", "No object was loaded from the files", {{"diagnostics", ctx.diagnostics}});
                json objects = json::array();
                for (size_t idx : loaded)
                    if (idx < p.model().objects.size())
                        objects.push_back(object_json(*p.model().objects[idx]));
                return json{{"objects", objects}};
            },
            ctx, timeout_of(args, std::chrono::minutes(2)));
        return r;
    };
    registry.add(std::move(t));
}

} // namespace Slic3r::AISlicer
