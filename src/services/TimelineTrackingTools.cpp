// SPDX-License-Identifier: GPL-3.0-or-later

#include "services/ToolRegistryInternal.hpp"

#include <utility>

namespace palmier::services::detail {

Tool makeTrackPointTool(ProjectSession* session, ToolRegistryHooks::PointTrackingHook hook) {
    static constexpr char name[] = "timeline.track_point";
    Tool tool;
    tool.name = name;
    tool.description = "Track one seeded point on the composited timeline at exact timestamps. "
                       "Returns integer canvas coordinates, match confidence and lost samples.";
    tool.schema
        .arg(ArgSpec{.name = "positionsNs",
                     .kind = JsonKind::Array,
                     .required = true,
                     .description = "Strictly increasing timeline positions in nanoseconds. The "
                                    "first position supplies the seed frame.",
                     .minLength = kPointTrackMinSamples,
                     .maxLength = kPointTrackMaxSamples,
                     .minIntegerItem = 0})
        .arg(intArg("x", true, "Seed pixel column from the left of the full canvas.", 0))
        .arg(intArg("y", true, "Seed pixel row from the top of the full canvas.", 0))
        .arg(ArgSpec{.name = "patchRadius",
                     .kind = JsonKind::Integer,
                     .description = "Reference patch radius in canvas pixels. Defaults to 6.",
                     .minInt = kPointTrackMinPatchRadius,
                     .maxInt = kPointTrackMaxPatchRadius})
        .arg(ArgSpec{.name = "searchRadius",
                     .kind = JsonKind::Integer,
                     .description = "Maximum search offset on each axis in canvas pixels from "
                                    "the last match. Defaults to 24.",
                     .minInt = kPointTrackMinSearchRadius,
                     .maxInt = kPointTrackMaxSearchRadius});
    tool.handler = [session, hook = std::move(hook),
                    schema = tool.schema](const Json& args) -> Result<Json> {
        if (session == nullptr) return err<Json>(noProjectOpen(name));
        if (!hook) {
            return err<Json>(unsupported(
                "timeline.track_point is not available: no timeline renderer is configured"));
        }
        if (auto valid = schema.validate(args); valid.isError()) {
            return err<Json>(std::move(valid).error());
        }

        PointTrackRequest request;
        request.seed = {args.intOr("x"), args.intOr("y")};
        request.patchRadius = args.intOr("patchRadius", request.patchRadius);
        request.searchRadius = args.intOr("searchRadius", request.searchRadius);
        for (const Json& position : args.find("positionsNs")->asArray()) {
            request.positions.push_back(Duration::fromNanoseconds(position.asInt()));
        }
        const auto revision = static_cast<std::int64_t>(session->revision());
        const Project project = session->engine().snapshot();
        const auto tracked = hook(project, request);
        if (tracked.isError()) return err<Json>(tracked.error());

        const PointTrack& track = tracked.value();
        Json samples = Json::array();
        for (const PointTrackSample& sample : track.samples) {
            samples.push_back(Json::object({{"positionNs", sample.position.nanoseconds()},
                                            {"x", sample.pixel ? Json(sample.pixel->x) : Json{}},
                                            {"y", sample.pixel ? Json(sample.pixel->y) : Json{}},
                                            {"confidence", sample.confidence},
                                            {"lost", !sample.pixel.has_value()}}));
        }
        return Json::object({{"revision", revision},
                             {"width", static_cast<std::int64_t>(track.canvas.width)},
                             {"height", static_cast<std::int64_t>(track.canvas.height)},
                             {"trackedThroughNs", track.trackedThrough.nanoseconds()},
                             {"samples", std::move(samples)}});
    };
    return tool;
}

}  // namespace palmier::services::detail
