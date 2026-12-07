// SPDX-License-Identifier: GPL-3.0-or-later
//
// services/TrackTools.cpp — the track tools and the undo/redo tools.
//
// Split out of services/ToolRegistry.cpp, which held the entire tool surface in
// one 2767-line translation unit. The internal contract these units share is
// services/ToolRegistryInternal.hpp; the public one is unchanged and remains
// services/ToolRegistry.hpp. Every definition below was moved rather than
// rewritten, so the surface this file contributes is byte-identical to before.
//
// One include, because ToolRegistryInternal.hpp states the surface's shared
// dependency set once for all of these files.

#include "services/ToolRegistryInternal.hpp"

#include <algorithm>

namespace palmier::services::detail {
namespace {

bool equivalentJson(const Json& left, const Json& right) {
    if (left.isObject() && right.isObject()) {
        if (left.asObject().size() != right.asObject().size()) return false;
        return std::ranges::all_of(left.asObject(), [&right](const Json::Member& field) {
            const Json* value = right.find(field.first);
            return value != nullptr && equivalentJson(field.second, *value);
        });
    }
    if (left.isArray() && right.isArray()) {
        return std::ranges::equal(left.asArray(), right.asArray(), equivalentJson);
    }
    return left == right;
}

}  // namespace

Tool makeApplyBatchTool(ProjectSession* session, const ToolRegistry& registry) {
    constexpr char name[] = "edit.apply_batch";
    // Only commands that mutate the timeline through TimelineEngine::apply can
    // participate. Project loads, file operations and hosted jobs have separate
    // lifecycles and cannot be rolled back by the timeline.
    const char* const batchable[] = {
        kAddTrack,           kRemoveTrack,
        kSetTrackMuted,      kAddMarker,
        kRemoveMarker,       kAddClip,
        kDeleteClip,         kMoveClip,
        kSetClipProperties,  kApplyLayout,
        kSetKeyframes,       kTrimClip,
        kSplitClip,          kReorderClips,
        kRippleDelete,       kRippleTrim,
        kCloseGap,           kAddEffect,
        kRemoveEffect,       kReorderEffects,
        kSetEffectParameter, kSetEffectParameterKeyframes,
        kEditCurvePoint,     kAddTransition,
        kAddTextClip,        kSetTextContent,
        kSetTextStyle,       kAddCaptionCue,
        kSetCaptionText,     kRetimeCaptionCue,
        kRemoveCaptionCue,   kSlipClip,
        kRollEdit,
    };
    ToolRegistry editTools;
    for (const char* editName : batchable) {
        if (const Tool* tool = registry.find(editName); tool != nullptr) {
            editTools.add(*tool);
        }
    }

    Tool tool;
    tool.name = name;
    tool.description = "Apply up to 32 timeline tool calls as one undoable edit. "
                       "Read the revision from timeline.read before applying.";
    tool.schema.arg(intArg("expectedRevision", true, "Revision from timeline.read.", 0))
        .arg(ArgSpec{.name = "edits",
                     .kind = JsonKind::Array,
                     .required = true,
                     .description = "Ordered list of {name, arguments} timeline tool calls.",
                     .minLength = 1,
                     .maxLength = 32})
        .arg(uuidArg("requestId", false, "Repeat the same request to recover its recent reply."));
    struct Receipt {
        Json input;
        Json output;
        std::uint64_t revision;
    };
    tool.handler = [session, editTools = std::move(editTools), schema = tool.schema,
                    receipt = std::optional<Receipt>{}](const Json& input) mutable -> Result<Json> {
        if (session == nullptr) return err<Json>(noProjectOpen("edit.apply_batch"));
        if (auto valid = schema.validate(input); valid.isError()) {
            return err<Json>(std::move(valid).error());
        }
        const std::string requestId = input.stringOr("requestId");
        if (!requestId.empty() && receipt.has_value() &&
            receipt->input.stringOr("requestId") == requestId &&
            receipt->revision == session->revision()) {
            if (!equivalentJson(receipt->input, input)) {
                return err<Json>(failedPrecondition("requestId already used with different edits"));
            }
            return receipt->output;
        }
        const auto revision = static_cast<std::uint64_t>(input.intOr("expectedRevision"));
        if (revision != session->revision()) {
            return err<Json>(
                failedPrecondition("project revision is " + std::to_string(session->revision()) +
                                   "; read timeline.read again before applying edits"));
        }

        Json results = Json::array();
        const CommandResult applied = session->engine().applyBatch([&]() -> Result<void> {
            std::size_t index = 0;
            for (const Json& edit : input.find("edits")->asArray()) {
                const std::string prefix = "edit " + std::to_string(++index) + ": ";
                const Json* arguments = edit.find("arguments");
                if (!edit.isObject() || edit.asObject().size() != 2 || arguments == nullptr ||
                    !arguments->isObject()) {
                    return invalidArgument(prefix + "expected a name and arguments object");
                }
                const std::string editName = edit.stringOr("name");
                const Tool* entry = editTools.find(editName);
                if (entry == nullptr) {
                    return invalidArgument(prefix + "tool '" + editName + "' cannot be batched");
                }
                if (auto valid = entry->schema.validate(*arguments); valid.isError()) {
                    return makeError(valid.error().code(), prefix + valid.error().message());
                }
                auto result = editTools.invoke(editName, *arguments);
                if (result.isError()) {
                    return makeError(result.error().code(), prefix + result.error().message());
                }
                results.push_back(std::move(result).value());
            }
            return ok();
        });
        if (applied.isError()) return err<Json>(applied.error());

        Json result = Json::object();
        result.set("revision", static_cast<std::int64_t>(session->revision()));
        result.set("results", std::move(results));
        if (!requestId.empty()) {
            receipt = Receipt{input, result, session->revision()};
        }
        return result;
    };
    return tool;
}

// ---------------------------------------------------------------------------
// Track tools (task 4.5) — timeline.add_track / timeline.remove_track
//
// Unlike the session tools above, these two ARE ordinary edits: they are applied
// as the core AddTrackCommand / RemoveTrackCommand through TimelineEngine::apply,
// so they are atomic, invariant-checked, observable and undoable through exactly
// the same path as every clip edit (Requirements 3.3, 3.10).
// ---------------------------------------------------------------------------

Tool makeAddTrackTool(ProjectSession* session) {
    Tool t;
    t.name = kAddTrack;
    t.description = "Append a video or audio track after the last existing track of that "
                    "kind.";
    // `kind` is the closed set `parseTrackKind` accepts. NOT expressible: the
    // 64-tracks-per-kind cap of Requirement 3.8 counts the project's existing
    // tracks, which the schema never sees, so AddTrackCommand remains its
    // enforcement point.
    t.schema.arg(ArgSpec{.name = "kind",
                         .kind = JsonKind::String,
                         .required = true,
                         .description = "Track kind: 'video' or 'audio'.",
                         .enumValues = trackKindValues()});
    t.handler = [session](const Json& in) -> Result<Json> {
        if (session == nullptr) return err<Json>(noProjectOpen(kAddTrack));
        TimelineEngine& engine = session->engine();
        Result<std::string> kindStr = requireString(in, "kind");
        if (kindStr.isError()) return err<Json>(std::move(kindStr).error());
        const std::optional<TrackKind> kind = parseTrackKind(kindStr.value());
        if (!kind) {
            return err<Json>(invalidArgument("rejected argument 'kind': '" + kindStr.value() +
                                             "' is not a track kind ('video' or 'audio')"));
        }

        auto cmd = std::make_unique<AddTrackCommand>(*kind);
        AddTrackCommand* raw = cmd.get();  // owned by the undo stack after a successful apply
        CommandResult result = engine.apply(std::move(cmd));
        if (result.isError()) return err<Json>(result.error());

        const Project project = engine.snapshot();
        Json out = Json::object();
        out.set("trackId", raw->trackId().toString());
        out.set("kind", std::string(trackKindName(*kind)));
        out.set("index", static_cast<std::int64_t>(raw->insertedIndex().value_or(0)));
        out.set("trackCount", static_cast<std::int64_t>(project.tracks.size()));
        out.set("status", "applied");
        return out;
    };
    return t;
}

Tool makeRemoveTrackTool(ProjectSession* session) {
    Tool t;
    t.name = kRemoveTrack;
    t.description = "Remove a track and every clip on it, preserving the order of the "
                    "remaining tracks.";
    // NOT expressible: "the track is present in the current project" is a
    // state-dependent rule (Requirement 3.8), enforced by RemoveTrackCommand.
    t.schema.arg(uuidArg("trackId", true, "UUID of the track to remove."));
    t.handler = [session](const Json& in) -> Result<Json> {
        if (session == nullptr) return err<Json>(noProjectOpen(kRemoveTrack));
        TimelineEngine& engine = session->engine();
        Result<Uuid> trackId = requireUuid(in, "trackId");
        if (trackId.isError()) return err<Json>(std::move(trackId).error());

        CommandResult result = engine.apply(std::make_unique<RemoveTrackCommand>(trackId.value()));
        if (result.isError()) return err<Json>(result.error());

        const Project project = engine.snapshot();
        Json out = Json::object();
        out.set("trackId", trackId.value().toString());
        out.set("trackCount", static_cast<std::int64_t>(project.tracks.size()));
        out.set("clipCount", static_cast<std::int64_t>(countClips(project)));
        out.set("status", "applied");
        return out;
    };
    return t;
}

// ---------------------------------------------------------------------------
// Track mute tool (task 10.1) — timeline.set_track_muted
//
// The third track edit, and like the other two an ordinary undoable edit: it is
// applied as the core SetTrackMutedCommand through TimelineEngine::apply, so a
// mute is reversed by exactly one undo like any other edit. It exists because the
// offline interpreter's documented "mute track N" / "unmute track N" phrases must
// resolve to a tool that is actually in the Tool_Surface (Requirements 11.2,
// 11.3); the phrase's 1-based track ordinal is resolved to this identifier by the
// interpreter, which is the only party that knows the current project's tracks.
// ---------------------------------------------------------------------------

Tool makeSetTrackMutedTool(ProjectSession* session) {
    Tool t;
    t.name = kSetTrackMuted;
    t.description = "Mute or unmute a track, leaving its clips and every other track "
                    "untouched.";
    // NOT expressible: "the track is present in the current project" is a
    // state-dependent rule, enforced by SetTrackMutedCommand.
    t.schema.arg(uuidArg("trackId", true, "UUID of the track to mute or unmute."))
        .arg(ArgSpec{.name = "muted",
                     .kind = JsonKind::Bool,
                     .required = true,
                     .description = "True to mute the track, false to unmute it."});
    t.handler = [session](const Json& in) -> Result<Json> {
        if (session == nullptr) return err<Json>(noProjectOpen(kSetTrackMuted));
        TimelineEngine& engine = session->engine();
        Result<Uuid> trackId = requireUuid(in, "trackId");
        if (trackId.isError()) return err<Json>(std::move(trackId).error());
        const Json* muted = in.find("muted");
        if (muted == nullptr || !muted->isBool()) {
            return err<Json>(invalidArgument("field 'muted' is required and must be a boolean"));
        }

        Json out = Json::object();
        out.set("trackId", trackId.value().toString());
        out.set("muted", muted->asBool());
        return applyCommand(
            engine, std::make_unique<SetTrackMutedCommand>(trackId.value(), muted->asBool()),
            std::move(out));
    };
    return t;
}

// ---------------------------------------------------------------------------
// History tools (task 10.1) — edit.undo / edit.redo
//
// These two are NOT EditCommands: they drive the engine's existing undo/redo
// stack, which is what makes them the tool-surface expression of Requirement 2.9.
// They exist for the same reason the mute tool does — the offline interpreter's
// documented `undo` and `redo` phrases have to resolve to real tools.
//
// An empty history is the engine's documented no-op-with-an-indication
// (Requirement 2.10), not a failure: the tool succeeds and reports `undone`/
// `redone` false plus the engine's indication, so a caller can tell "there was
// nothing to undo" from "the undo failed" without either being an error the
// executor would roll back.
// ---------------------------------------------------------------------------

Tool makeUndoTool(ProjectSession* session) {
    Tool t;
    t.name = kUndo;
    t.description = "Revert the most recently applied edit; reports a no-op when the undo "
                    "history is empty.";
    // No arguments.
    t.handler = [session](const Json&) -> Result<Json> {
        if (session == nullptr) return err<Json>(noProjectOpen(kUndo));
        TimelineEngine& engine = session->engine();
        const CommandResult result = engine.undo();
        if (result.isError()) return err<Json>(result.error());

        Json out = Json::object();
        out.set("undone", result.changed());
        out.set("indication", result.message());
        out.set("undoDepth", static_cast<std::int64_t>(engine.undoDepth()));
        out.set("redoDepth", static_cast<std::int64_t>(engine.redoDepth()));
        return out;
    };
    return t;
}

Tool makeRedoTool(ProjectSession* session) {
    Tool t;
    t.name = kRedo;
    t.description = "Re-apply the most recently undone edit; reports a no-op when the redo "
                    "history is empty.";
    // No arguments.
    t.handler = [session](const Json&) -> Result<Json> {
        if (session == nullptr) return err<Json>(noProjectOpen(kRedo));
        TimelineEngine& engine = session->engine();
        const CommandResult result = engine.redo();
        if (result.isError()) return err<Json>(result.error());

        Json out = Json::object();
        out.set("redone", result.changed());
        out.set("indication", result.message());
        out.set("undoDepth", static_cast<std::int64_t>(engine.undoDepth()));
        out.set("redoDepth", static_cast<std::int64_t>(engine.redoDepth()));
        return out;
    };
    return t;
}

}  // namespace palmier::services::detail
