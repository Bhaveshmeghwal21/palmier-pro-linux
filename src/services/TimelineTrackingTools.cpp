// SPDX-License-Identifier: GPL-3.0-or-later

#include "services/ToolRegistryInternal.hpp"

#include <utility>

namespace palmier::services::detail {
namespace {

ArgSpec positionsArg() {
    return {.name = "positionsNs",
            .kind = JsonKind::Array,
            .required = true,
            .description = "Strictly increasing timeline positions in nanoseconds. The "
                           "first position supplies the seed frame.",
            .minLength = kPointTrackMinSamples,
            .maxLength = kPointTrackMaxSamples,
            .minIntegerItem = 0};
}

void addRadiusArgs(ToolSchema& schema, std::string searchDescription) {
    schema
        .arg(ArgSpec{.name = "patchRadius",
                     .kind = JsonKind::Integer,
                     .description = "Reference patch radius in canvas pixels. Defaults to 6.",
                     .minInt = kPointTrackMinPatchRadius,
                     .maxInt = kPointTrackMaxPatchRadius})
        .arg(ArgSpec{.name = "searchRadius",
                     .kind = JsonKind::Integer,
                     .description = std::move(searchDescription),
                     .minInt = kPointTrackMinSearchRadius,
                     .maxInt = kPointTrackMaxSearchRadius});
}

template <typename Request>
void readTrackingArgs(const Json& args, Request& request) {
    request.patchRadius = args.intOr("patchRadius", request.patchRadius);
    request.searchRadius = args.intOr("searchRadius", request.searchRadius);
    for (const Json& position : args.find("positionsNs")->asArray()) {
        request.positions.push_back(Duration::fromNanoseconds(position.asInt()));
    }
}

Json trackingResult(std::int64_t revision, Resolution canvas, Duration trackedThrough,
                    Json samples) {
    return Json::object({{"revision", revision},
                         {"width", static_cast<std::int64_t>(canvas.width)},
                         {"height", static_cast<std::int64_t>(canvas.height)},
                         {"trackedThroughNs", trackedThrough.nanoseconds()},
                         {"samples", std::move(samples)}});
}

}  // namespace

Tool makeTrackPointTool(ProjectSession* session, ToolRegistryHooks::PointTrackingHook hook) {
    static constexpr char name[] = "timeline.track_point";
    Tool tool;
    tool.name = name;
    tool.description = "Track one seeded point on the composited timeline at exact timestamps. "
                       "Returns integer canvas coordinates, match confidence and lost samples.";
    tool.schema.arg(positionsArg())
        .arg(intArg("x", true, "Seed pixel column from the left of the full canvas.", 0))
        .arg(intArg("y", true, "Seed pixel row from the top of the full canvas.", 0));
    addRadiusArgs(tool.schema, "Maximum search offset on each axis in canvas pixels from "
                               "the last match. Defaults to 24.");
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
        readTrackingArgs(args, request);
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
        return trackingResult(revision, track.canvas, track.trackedThrough, std::move(samples));
    };
    return tool;
}

Tool makeTrackPlanarTool(ProjectSession* session, ToolRegistryHooks::PlanarTrackingHook hook) {
    static constexpr char name[] = "timeline.track_planar";
    constexpr auto cornerCount = PlanarQuad{}.size();
    Tool tool;
    tool.name = name;
    tool.description = "Track a seeded planar surface on the composited timeline at exact "
                       "timestamps. Returns four projected corners, confidence and lost samples.";
    tool.schema.arg(positionsArg())
        .arg(ArgSpec{.name = "corners",
                     .kind = JsonKind::Array,
                     .required = true,
                     .description = "Convex seed quadrilateral in clockwise order from top left, "
                                    "in full-canvas pixel coordinates.",
                     .minLength = cornerCount,
                     .maxLength = cornerCount,
                     .objectItemArgs = {
                         intArg("x", true, "Seed pixel column from the left of the canvas.", 0),
                         intArg("y", true, "Seed pixel row from the top of the canvas.", 0)}});
    addRadiusArgs(tool.schema, "Maximum search offset on each axis in canvas pixels from each "
                               "anchor's last projected position. Defaults to 24.");
    tool.handler = [session, hook = std::move(hook),
                    schema = tool.schema](const Json& args) -> Result<Json> {
        if (session == nullptr) return err<Json>(noProjectOpen(name));
        if (!hook) {
            return err<Json>(unsupported(
                "timeline.track_planar is not available: no timeline renderer is configured"));
        }
        if (auto valid = schema.validate(args); valid.isError()) {
            return err<Json>(std::move(valid).error());
        }

        PlanarTrackRequest request;
        readTrackingArgs(args, request);
        const auto& corners = args.find("corners")->asArray();
        for (std::size_t i = 0; i < corners.size(); ++i) {
            request.corners[i] = {corners[i].intOr("x"), corners[i].intOr("y")};
        }
        const auto revision = static_cast<std::int64_t>(session->revision());
        const Project project = session->engine().snapshot();
        const auto tracked = hook(project, request);
        if (tracked.isError()) return err<Json>(tracked.error());

        const PlanarTrack& track = tracked.value();
        Json samples = Json::array();
        for (const auto& sample : track.samples) {
            Json points;
            if (sample.corners) {
                points = Json::array();
                for (const auto& corner : *sample.corners) {
                    points.push_back(Json::object({{"x", corner.x}, {"y", corner.y}}));
                }
            }
            samples.push_back(Json::object({{"positionNs", sample.position.nanoseconds()},
                                            {"corners", std::move(points)},
                                            {"confidence", sample.confidence},
                                            {"lost", !sample.corners.has_value()}}));
        }
        return trackingResult(revision, track.canvas, track.trackedThrough, std::move(samples));
    };
    return tool;
}

}  // namespace palmier::services::detail
