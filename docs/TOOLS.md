<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

# Tool reference

This is the Requirement 16.4 document: every tool `tools/list` returns, with its description, each
argument's JSON type and required/optional marking, and every field of a success result.

Every name below was read out of `src/services/ToolRegistry.cpp` (the registrations, the argument
declarations and the result objects each handler builds) and `src/services/ToolSchema.cpp` (how a
declaration becomes a published schema and a validator). It is a **checked** document: task 12.7's
consistency checker compares the names here two-way against the live `ToolRegistry::describe()` and
each `ToolSchema`, so a tool, argument or result field that this file and the running system disagree
about fails the Verification_Suite.

For how to reach the endpoint at all, see [`MCP_CLIENTS.md`](MCP_CLIENTS.md).

## Rules that hold for every tool

**The published schema is the validator.** Each tool declares its arguments once as a `ToolSchema`;
`inputSchema` is rendered from that declaration and the same declaration is enforced before the
handler runs. So the schema in `tools/list` accepts exactly the argument objects the tool accepts.

**`additionalProperties` is `false` everywhere.** An undeclared member is rejected with
`unknown field '<name>' is not accepted by this tool` — including on the six tools that take no
arguments at all, whose schema is an empty object schema.

**An optional argument may be omitted, never sent as `null`.** Absence is accepted; a `null` fails
the type check for the declared type.

**Types are exact.** An `integer` argument rejects a fractional payload; a `number` argument accepts
either. A `string` marked *uuid* below publishes `"format": "uuid"` and rejects anything
`core::Uuid::parse` will not accept.

**No project open is a refusal, not a partial edit.** Every tool except `project.create` and
`project.open` answers `no project is open: cannot execute tool '<name>'` before it parses an
argument, applies a command or touches the media library, so nothing has changed when that error
comes back.

**`status` versus `noOp`.** Tools marked *(command result)* report either
`"status": "applied"` or the pair `"noOp": true` and `"indication": "<engine message>"` — a request
that was legal but changed nothing. The two are mutually exclusive and only one of them appears.
Tools carrying this pair are marked *(command result)* below.

**Some tools depend on a collaborator** the composition root
installs. Absent it they return `Unsupported`, after the no-project check:
`media.import is not available: no media import service is configured`,
`media.relink is not available: no media import service is configured`,
`generation.generate is not available: no generative backend is configured`,
`generation.list_models is not available: no model catalog is configured`,
`timeline.export is not available: no export engine is configured`. The session and media-listing
tools do have built-in implementations, which the GUI may override (for example to interpose a save
destination prompt) without changing their arguments or results.

The order below is the order `tools/list` publishes, which is the registration order in
`buildDefaultToolRegistry`.

### Extraction contract for task 12.7

The consistency checker reads this file mechanically, so the layout below is a contract, not a style
preference. Changing it changes what the checker sees.

- A **tool section** is an `## ` heading whose only content is the backticked tool name. The prose
  sections (`Rules that hold for every tool`, `Next`) carry no backticked dotted name and are
  therefore not tool sections.
- **Arguments** come from the table whose first header cell is `Argument`: the backticked name in the
  first cell, the JSON type in the `Type` cell, and `**yes**` / `no` in the `Required` cell. The
  `*uuid*` marker in a `Type` cell means the published schema carries `"format": "uuid"`. A tool that
  accepts no arguments must say `No arguments.` on a line of its own — silence would be
  indistinguishable from an omission.
- **Result fields** come from the table whose first header cell is `Field`, or from a paragraph that
  begins with the word `Result`. Either way a field is written as a backticked name followed
  immediately by its type in parentheses — `` `durationNs` (integer) `` — because that is the shape
  the checker matches. Grouping several names under one parenthesised type hides all but the last
  from the checker, so each field carries its own.
- A field is **conditional** — exempt from "some invocation must return it" — when its note, its
  `Notes` cell, or the sentence declaring it says when it is present (`present only`, `present when`,
  `only when`, `absent`). A conditional field declared outside the `Result` paragraph, as
  `media.import`'s resolution fields are, must sit in a sentence that states its condition; otherwise
  the checker will not read it as a field at all.
- `*(command result)*` stands for the `status` / `noOp` + `indication` trio described above. All
  three count as documented and all three are conditional, since a single invocation shows only one
  arm.
- A name mentioned in ordinary prose is never read as a field or an argument, because it is not
  followed by a parenthesised type. Prose is free.

## `timeline.read`

Read the current project timeline (tracks, clips, effects, transitions).

An empty argument object reads the whole timeline. Optionally set `rangeStartNs` and
`rangeEndNs` to return only clips and markers intersecting a half-open timeline interval.
The start defaults to zero and an omitted end leaves the range open. The response keeps the
original clip positions, the full project duration and the project revision.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `rangeStartNs` | integer | no | Included start, at least 0 |
| `rangeEndNs` | integer | no | Excluded end, greater than the start |

Result:

| Field | Type | Notes |
|---|---|---|
| `id` | string | project UUID |
| `name` | string | |
| `timelineFps` | object | `{ "numerator": int, "denominator": int }` |
| `canvas` | object | `{ "width": int, "height": int }` |
| `colorSpace` | string | e.g. `Rec.709` |
| `version` | string | document schema version |
| `revision` | integer | current session revision for edits made against this read |
| `tracks` | array | see below |
| `assets` | array | each `{ "assetId": string, "sourcePath": string }` |
| `markers` | array | each `{ "markerId": string, "timelineNs": integer, "label": string }` |
| `durationNs` | integer | timeline duration in nanoseconds |

Each `tracks` entry: `id` (string), `kind` (`"video"` or `"audio"`), `muted` (bool), `locked`
(bool), `clips` (array).

Each `clips` entry: `id`, `assetId`, `sourcePath` (strings), `timelineStartNs`, `sourceInNs`,
`sourceOutNs`, `durationNs`, `fadeInNs`, `fadeOutNs` (integers), `opacity`, `gain`, `speed`
(numbers), `blendMode` (string), `transform` (object), `effects` and `keyframes` (arrays), and
`transitionIn` (object or JSON `null`). A caption cue carries `captionText`. A title carries
`textStyle` with its text, font, color, alignment and position.

Each `effects` entry: `id` (string), `type` (string), `parameters` (object of name → number).
Its `animatableParameters` array lists numeric controls accepted by
`timeline.set_effect_parameter_keyframes`. Its `parameterKeyframes` object maps each animated
parameter to an array of points in the same format accepted by that tool. The object is empty
when the effect has no animation. `parameterKeyframeDomains` maps each animated parameter to
`timeline`, `clip`, or `source`. Send the corresponding domain when replacing its points.
A transition object: `id` (string), `kind` (string), `durationNs` (integer).

Each `keyframes` entry contains a `property` and an array of `keyframes`. Supply those fields
with the clip ID to `timeline.set_keyframes` to edit the track. An unanimated clip has an empty
`keyframes` array.

## `project.create`

Create a new project with the given name, frame rate, canvas and colour space, and make it the
current project. One of the two tools exempt from the no-project refusal.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `name` | string | **yes** | 1–128 characters |
| `fps` | number | **yes** | 1–240 |
| `width` | integer | **yes** | 16–7680 pixels |
| `height` | integer | **yes** | 16–4320 pixels |
| `colorSpace` | string | no | `sRGB`, `Rec.709`, `Rec.2020`, `Rec.2100 PQ`, `Rec.2100 HLG`, `Display P3`, `Linear sRGB`; defaults to `Rec.709` |

A whole `fps` becomes the exact rational `n/1`. The three broadcast pull-down rates are recognised
within half a thousandth and become their exact NTSC ratios (`29.97` → `30000/1001`); any other
fractional value is taken to a thousandth (`n/1000`).

Result: `projectId` (string), `name` (string), `fps` (object), `canvas` (object), `colorSpace`
(string), `modified` (bool), `documentPath` (string or `null` — a new project has never been
written).

## `project.open`

Open a `.palmier` document and make it the current project. The second tool exempt from the
no-project refusal.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `path` | string | **yes** | 1–4096 characters |

The open is all-or-nothing: a missing, unreadable, malformed or unsupported-schema document is
reported with the path and the reason, and the project that was current stays current with its
document path, modified flag and undo history intact.

Result: `projectId` (string), `name` (string), `trackCount` (integer), `clipCount` (integer),
`documentPath` (string or `null`), `modified` (bool).

## `project.save`

Write the current project to a `.palmier` document (defaults to its recorded document path).

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `path` | string | no | 1–4096 characters; omitted means the recorded document path |

Omitting `path` on a project that has never been written is a `FailedPrecondition`, not a guess:
`project.save needs a destination: the project has no recorded document path, so 'path' is required`.

Result: `documentPath` (string — the path actually written), `bytesWritten` (integer), `modified`
(bool — normally `false`; `true` only when the project was edited *while* the write was running, in
which case the written document is still valid and the session is legitimately still dirty).

## `project.info`

Report the current project's identity, settings, counts, modified state, document path and undo
depth.

No arguments.

Result: `projectId` (string), `name` (string), `fps` (object), `canvas` (object), `colorSpace`
(string), `trackCount` (integer), `clipCount` (integer), `assetCount` (integer), `durationNs`
(integer), `modified` (bool), `documentPath` (string or `null`), `undoDepth` (integer).

`assetCount` is read from the media library, which is the same source `media.list` reads, so the two
always agree.

## `project.set_settings`

Change the current project's frame rate, canvas and/or colour space after creation, accepting the
same ranges `project.create` accepts (usable-editor Phase 3 task 10; Requirement 7).

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `fps` | number | no | 1..240 |
| `width` | integer | no | 16..7680; must be given together with `height` |
| `height` | integer | no | 16..4320; must be given together with `width` |
| `colorSpace` | string | no | the same closed set `project.create`'s `colorSpace` accepts |

Every argument is optional, but at least one of `fps`, `width`/`height` or `colorSpace` must be
given. A field left out is left exactly as it was; any combination that IS supplied changes in one
undoable edit. No clip is touched by an `fps` change: every clip's timeline position and source
range is stored as an absolute duration with no embedded frame rate, so there is nothing to migrate.

Result: *(command result)*. `fps` (object, present only when changed), `canvas` (object, present
only when changed) and `colorSpace` (string, present only when changed) are each reported only when
that particular setting was the one changed.

## `media.import`

Probe, validate and register a media file as an asset of the current project's media library.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `path` | string | **yes** | 1–4096 characters |

Result: `assetId` (string), `sourcePath` (string), `containerFormat` (string), `durationMs`
(integer), `hasVideo` (bool), `hasAudio` (bool), `duplicate` (bool — the file was already
registered).

`width` (integer) and `height` (integer) are present only for an asset carrying a decodable video
stream, and `fps` (number) only when a frame rate was determined. They are **absent**, not `null`,
otherwise, so a caller can distinguish an audio-only asset from an unknown one.

## `media.list`

List the assets registered in the current project's media library.

No arguments.

Result: `assets` (array of `{ "assetId": string, "sourcePath": string, "displayName": string,
"tags": array of string, "missing": bool }`, where `displayName` is the source path's filename
and `missing` indicates that the source path does not name a regular file) and `count`
(integer).

## `media.relink`

Find the `assetId` of an offline source with `media.list` and supply the replacement file. The edit
keeps the existing asset and clip IDs, source ranges, and timeline edits. A known replacement stream
duration must cover every source out-point that uses it, and video and audio clips require their
respective decodable streams. The replacement path must be available to the editor and may only be
registered to the specified asset. `edit.undo` restores the previous path and `edit.redo` reapplies
the relink. Save the project to persist the change.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `assetId` | string *uuid* | **yes** | must name an asset in the current media library |
| `path` | string | **yes** | 1–4096 characters |

Result: `assetId` (string), `sourcePath` (string), `containerFormat` (string), `durationMs`
(integer), `hasVideo` (bool), `hasAudio` (bool). `width` (integer) and `height` (integer) are
present only when a decodable video stream declares its resolution. `fps` (number) is present only
when a frame rate was determined.

## `media.set_tags`

Replace a media asset's tag list wholesale (usable-editor tasks.md task 15; no dedicated
Requirement). Not an undoable edit: tags are informational project state, like an asset's
`sourcePath`, not a timeline edit — they do not appear in the undo/redo history.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `assetId` | string *uuid* | **yes** | must name an asset in `Project.assets` |
| `tags` | array | **yes** | the asset's complete new tag list (strings); replaces any existing tags |

Result: `assetId` (string).

## `timeline.add_track`

Append a video or audio track after the last existing track of that kind.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `kind` | string | **yes** | `video`, `audio`, `text`, `caption` |

The 64-tracks-per-kind cap is enforced by the command, not the schema, because it counts the
project's existing tracks.

Result: `trackId` (string), `kind` (string), `index` (integer — where the track was inserted),
`trackCount` (integer), `status` (`"applied"`).

## `timeline.remove_track`

Remove a track and every clip on it, preserving the order of the remaining tracks.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `trackId` | string *uuid* | **yes** | |

Result: `trackId` (string), `trackCount` (integer), `clipCount` (integer — the project total after
the removal), `status` (`"applied"`).

## `timeline.set_track_muted`

Mute or unmute a track, leaving its clips and every other track untouched. Undone by exactly one
`edit.undo` like any other edit.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `trackId` | string *uuid* | **yes** | |
| `muted` | boolean | **yes** | |

Result: `trackId` (string), `muted` (bool), *(command result)*.

## `timeline.add_marker`

Add a named marker at a position on the shared timeline. A marker belongs to no track or
clip — it annotates a moment, and survives clips moving, trimming or being deleted around it.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `timelineNs` | integer | **yes** | ≥ 0 |
| `label` | string | no | defaults to `""` |
| `markerId` | string *uuid* | no | generated when omitted |

Result: `markerId` (string), *(command result)*.

## `timeline.remove_marker`

Remove one timeline marker by id.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `markerId` | string *uuid* | **yes** | |

Result: `markerId` (string), *(command result)*.

Markers are listed under `markers` in `timeline.read`'s result — each an object with
`markerId`, `timelineNs` and `label` — rather than through a dedicated listing tool.

## `timeline.add_clip`

Add a clip referencing an asset onto a track at a timeline position.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `trackId` | string *uuid* | **yes** | |
| `assetId` | string *uuid* | **yes** | |
| `sourceOutNs` | integer | **yes** | must be greater than `sourceInNs` |
| `sourcePath` | string | no | informational source path/locator |
| `clipId` | string *uuid* | no | generated when omitted |
| `timelineStartNs` | integer | no | ≥ 0; defaults to 0 |
| `sourceInNs` | integer | no | defaults to 0 |
| `opacity` | number | no | 0–1; defaults to 1.0 |
| `gain` | number | no | ≥ 0; defaults to 1.0 |

`sourceOutNs > sourceInNs` is a relation between two arguments, which the schema vocabulary cannot
express, so it is enforced by the handler: `sourceOutNs must be greater than sourceInNs`.

Result: `clipId` (string), *(command result)*.

## `timeline.delete_clip`

Delete a clip by id from whichever track holds it.

| Argument | Type | Required |
|---|---|---|
| `clipId` | string *uuid* | **yes** |

Result: `clipId` (string), *(command result)*.

## `timeline.move_clip`

Move a clip to a new timeline start on its track (rejects overlaps).

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipId` | string *uuid* | **yes** | |
| `timelineStartNs` | integer | **yes** | ≥ 0 |

Whether the destination overlaps another clip depends on project state and is enforced by the
command.

Result: `clipId` (string), `timelineStartNs` (integer), *(command result)*.

## `timeline.set_clip_properties`

Change a clip's properties, including opacity, gain, and blend mode.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipId` | string *uuid* | **yes** | |
| `opacity` | number | no | 0.0 .. 1.0 |
| `gain` | number | no | >= 0, unity = 1.0 |
| `centerX` | number | no | -10.0 .. 10.0; picture centre across the canvas, 0.5 is the middle |
| `centerY` | number | no | -10.0 .. 10.0; picture centre down the canvas |
| `scale` | number | no | 0.001 .. 100.0; multiplies the aspect-preserving fitted size |
| `rotationDegrees` | number | no | -360.0 .. 360.0, clockwise about the picture's own centre |
| `flipHorizontal` | boolean | no | mirror left to right |
| `flipVertical` | boolean | no | mirror top to bottom |
| `fadeInNs` | integer | no | >= 0; ramp up over this long at the clip's leading edge |
| `fadeOutNs` | integer | no | >= 0; ramp down over this long at the trailing edge |
| `speed` | number | no | 0.01 .. 100.0; playback rate, 2.0 plays twice as fast |
| `blendMode` | string | no | `normal`, `multiply`, `screen`, `overlay`, `add`, `difference` |

Result: `clipId` (string), `opacity` (number), `gain` (number), `blendMode` (string), *(command result)*.

An absent argument leaves that property unchanged, and a call naming none is an accepted
no-op. `opacity`, `gain`, and `blendMode` appear in the result only when they were given.

The default `normal` mode uses standard clip opacity. The other modes combine the clip's color
with the composite below it, where their coverage overlaps. Clip opacity and fades still control
how much of the result is visible. Saving a non-normal mode uses project schema 1.10.

**Placement.** A clip's default placement fits it to the canvas preserving aspect ratio and
centres it, which is what `centerX` 0.5, `centerY` 0.5, `scale` 1.0 mean. `scale` multiplies
that fitted size, so 0.5 is a half-size inset suitable for picture-in-picture. Scale is
uniform: upstream Palmier Pro carries independent `width` and `height` and so also permits a
non-uniform stretch, whereas a single factor cannot distort a source by accident. A
split-screen half is expressed here by cropping the source with `crop_transform` and moving
what remains with `centerX`.

**Speed.** `speed` rescales how much timeline the clip occupies for the same span of source: at
2.0 it plays twice as fast and is half as long, at 0.5 half as fast and twice as long. Its
audio changes with it, pitch included, the way a tape played faster does; there is no pitch
correction. Trimming, splitting and rippling all keep working in their own space, so a split
one timeline second into a clip at speed 2 cuts the source two seconds in.

**Fades.** `fadeInNs` and `fadeOutNs` ramp a clip's own edges, attenuating both its picture
and its audio by the identical curve, computed from one function so the two cannot drift
apart. They are independent of `timeline.add_transition`: a transition belongs to the boundary
between two clips and is stored on the incoming one, whereas a fade belongs to one clip's own
edges and needs no neighbour, so a clip may carry both and is then attenuated by both. A fade
longer than half the clip is clamped, so two overlapping ramps cannot produce a clip that
never reaches full brightness.

Both properties can also be supplied to `timeline.add_clip`. This tool exists because they
could previously *only* be supplied there, which made them write-once: adjusting a composite's
blend or a music bed's level meant deleting the clip and adding it again, losing its identifier
along with any effects, transition or text style attached to it.


## `timeline.apply_layout`

Arrange several clips on the canvas in a named layout.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipIds` | array | **yes** | clip UUID strings, in the order they should be placed; at least one |
| `layout` | string | **yes** | `side_by_side`, `picture_in_picture`, `grid` |

Result: `clipCount` (integer), *(command result)*.

One edit covering every named clip, so undoing an arrangement restores all of their placements
together. Refused with the project unchanged if any named clip does not exist, checked before the
first clip is moved so a bad identifier cannot leave a half-applied arrangement.

| Layout | Arrangement |
|---|---|
| `side_by_side` | Equal columns across the middle, each scaled to `1/n`. A single clip is left filling the frame. |
| `picture_in_picture` | The first clip keeps the frame; the rest are quarter-size insets walking the corners clockwise from the top right. A fifth clip returns to the first corner rather than shrinking further. |
| `grid` | The squarest grid that holds them all, filled left to right and top to bottom, every cell at one uniform scale. |

Every layout positions and scales only, so each participant keeps its aspect ratio and is
letterboxed within its share of the canvas. A full-bleed split screen, where each half fills its
side edge to edge, additionally needs the source cropped with a `crop_transform` effect: scaling
is uniform and cannot stretch a 16:9 source into a half-width box.

## `timeline.set_keyframes`

Animate one of a clip's properties over the timeline.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipId` | string *uuid* | **yes** | |
| `property` | string | **yes** | `opacity`, `gain`, `centerX`, `centerY`, `scale`, `rotationDegrees` |
| `keyframes` | array | **yes** | objects with `timeNs` (integer >= 0), `value` (number), optional `interpolation` (`linear`, `smooth`, `hold`, `bezier`), and `bezier` controls for `bezier` interpolation |

Result: `clipId` (string), `property` (string), `keyframeCount` (integer), *(command result)*.

Replaces the named property's whole keyframe list, so sending the same list twice leaves the same
animation and a caller never has to reason about the identity of a keyframe it did not create. **An
empty array clears the animation**, returning the property to the clip's static value, which is the
only way back.

`timeNs` is a **timeline** position, not an offset into the clip, so it is independent of the clip's
speed: changing a clip's speed does not redistribute its keyframes. Keyframes given out of order are
sorted, and two sharing an instant collapse to the last given, because a property cannot hold two
values at one moment.

Each keyframe sets the interpolation to the next one. `linear` is the default. `smooth` eases
both ends, and `hold` keeps the current value until the next keyframe, where it jumps to the new
value. `bezier` takes a `bezier` object such as `{"x1": 0.25, "y1": 0.1, "x2": 0.75, "y2": 1.0}`.
The x coordinates are fractions of elapsed segment time and must be in `[0, 1]`. The y coordinates
are fractions of the change in value. They must be finite and can extend outside `[0, 1]` to
overshoot. For example, a `y2` greater than `1` can carry a scale animation past its target before
settling on it at the next keyframe.

Outside the keyframed span the nearest value holds — before the first keyframe the first value,
after the last the last — so a property never falls to an implied zero beyond the keyframes you set.

A property with no keyframes uses the clip's static value from `timeline.set_clip_properties`, so an
unanimated clip behaves exactly as it did before this tool existed. Keyframed `opacity` multiplies
with any edge fade and any transition rather than replacing them.

## `timeline.trim_clip`

Trim a clip's start or end edge to a new source boundary.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipId` | string *uuid* | **yes** | |
| `edge` | string | **yes** | `start`, `end` |
| `boundaryNs` | integer | **yes** | any; the command *clamps* it into the legal range rather than rejecting it |
| `sourceDurationNs` | integer | no | ≥ 0; defaults to the clip's current out-point |

Result: `clipId` (string), *(command result)*.

## `timeline.slip_clip`

Shift a media clip's in-point and out-point by the same amount. The position and duration on the
timeline stay fixed. A request outside the source range fails without editing the clip.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipId` | string *uuid* | **yes** | media clip to slip |
| `deltaNs` | integer | **yes** | signed shift in source nanoseconds |
| `sourceDurationNs` | integer | **yes** | full source duration, ≥ 1 nanosecond |

Result: `clipId` (string), *(command result)*.

## `timeline.roll_edit`

Move the cut between two consecutive media clips on the same track. The left clip's start and the
right clip's end stay fixed. The cut must have no gap or transition. The new cut must leave each
clip at least one timeline frame, fit the available source handles, and map exactly at both clips'
playback speeds.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `leftClipId` | string *uuid* | **yes** | clip before the cut |
| `rightClipId` | string *uuid* | **yes** | clip after the cut |
| `boundaryNs` | integer | **yes** | new cut position on the timeline, ≥ 0 |
| `leftSourceDurationNs` | integer | **yes** | full duration of the left clip's source, ≥ 1 nanosecond |

Result: `leftClipId` (string), `rightClipId` (string), *(command result)*.

## `timeline.split_clip`

Split a clip at an interior playhead into two contiguous clips.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipId` | string *uuid* | **yes** | |
| `playheadNs` | integer | **yes** | ≥ 0, and strictly inside the clip (enforced by the command) |

Result: `clipId` (string — the left clip), `rightClipId` (string, present when the split produced
one), `status` (`"applied"`). This tool always reports `status`; it has no `noOp` form.

## `timeline.reorder_clips`

Reorder a track's clips into a new sequence (preserves clip count).

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `trackId` | string *uuid* | **yes** | |
| `order` | array | **yes** | clip UUID strings, a permutation of the track's current clips |

The schema constrains `order` to an array; that every entry is a UUID string is checked by the
handler and that the entries are a permutation of the track's clips by the command.

Result: `trackId` (string), *(command result)*.

## `timeline.ripple_delete`

Delete a clip and shift every later clip on the same track earlier by the removed clip's duration,
closing the gap it leaves (usable-editor Phase 3 task 8; Requirement 5.1).

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipId` | string *uuid* | **yes** | |

How far the track closes up is not a caller's choice: it is exactly the removed clip's own duration.
Clips on other tracks keep their absolute positions.

Result: `clipId` (string), *(command result)*.

## `timeline.ripple_trim`

Trim a clip's edge and shift every later clip on the same track by the change in duration, so the
trim leaves neither a gap nor an overlap (usable-editor Phase 3 task 8; Requirement 5.2).

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipId` | string *uuid* | **yes** | |
| `edge` | string | **yes** | `start`, `end` |
| `boundaryNs` | integer | **yes** | any; the command *clamps* it into the legal range rather than rejecting it |
| `sourceDurationNs` | integer | no | ≥ 0; defaults to the clip's current out-point |

`end` moves the out-point and leaves the clip's leading edge fixed, so later clips move by the
change in duration. `start` moves the in-point and shifts the clip's leading edge by the same
amount, leaving the trailing edge — and therefore every later clip — where it was.

When the trimmed clip belongs to a `clipGroups` entry, the identical source-time trim is applied to
every other member of that group and each member's own track is rippled the same way, so grouped
multicam angles that started aligned stay aligned (upstream PR 397). A grouped clip that cannot
absorb the same trim while keeping one frame inside its source refuses the whole operation, leaving
the project unchanged.

Result: `clipId` (string), *(command result)*.

## `timeline.close_gap`

Close the gap immediately following a clip by shifting later clips on the same track earlier,
leaving every clip's duration unchanged (usable-editor Phase 3 task 8; Requirement 5.5).

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipId` | string *uuid* | **yes** | |

Only positions change; no duration or source range is touched. The operation is refused, with the
project unchanged, when the clip is the last on its track or when its successor already begins at or
before the clip's end — in both cases there is no gap to close.

Result: `clipId` (string), *(command result)*.

## `timeline.add_effect`

Append an effect to a clip's effect chain.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipId` | string *uuid* | **yes** | |
| `type` | string | **yes** | `brightness`, `contrast`, `blur`, `crop_transform`, `color_grade`, `invert_colors`, `tone_curve`, `lut`, `denoise`, `secondary_grade`, `chroma_key`, `corner_pin`, `shape_mask`, `custom` |
| `parameters` | object | no | named numeric effect parameters; non-numeric members are ignored |

An unknown `type` is rejected rather than silently becoming `custom`.

Result: `effectId` (string), *(command result)*.

### Effect parameters

Each effect type reads a fixed set of numeric parameters. **A name the effect does not read is
silently ignored** — there is no error — so a misspelled or invented parameter renders as if it
had never been passed. The defaults below are what an absent parameter falls back to.

Built-in effects also accept `mix` in the range 0–1 (default 1). Set it to 0 to bypass the effect.
Intermediate levels blend the input and processed RGBA layer.

| Type | Parameter | Default | Meaning |
|---|---|---|---|
| `brightness` | `amount` | 0.0 | Added to each channel, as a fraction of full scale. |
| `contrast` | `amount` | 0.0 | Applied as `1.0 + amount`, so `0.15` is +15% and `1.0` is +100%. |
| `blur` | `radius` | 0.0 | Blur radius in source pixels. |
| `crop_transform` | `cropLeft` | 0.0 | Left edge of the visible rectangle. |
| | `cropTop` | 0.0 | Top edge. |
| | `cropRight` | 1.0 | Right edge. |
| | `cropBottom` | 1.0 | Bottom edge. |
| `color_grade` | `liftR` `liftG` `liftB` | 0.0 | Per-channel lift; the legacy scalar `lift` applies to all three. |
| | `gammaR` `gammaG` `gammaB` | 1.0 | Per-channel gamma. |
| | `gainR` `gainG` `gainB` | 1.0 | Per-channel gain. |
| | `saturation` | 1.0 | 0.0 is monochrome, 1.0 unchanged. |
| | `shadowsHue` `shadowsAmount` | 0.0, 0.0 | Shadows colour wheel: hue in degrees, deflection 0.0–1.0. |
| | `midtonesHue` `midtonesAmount` | 0.0, 0.0 | Midtones colour wheel. |
| | `highlightsHue` `highlightsAmount` | 0.0, 0.0 | Highlights colour wheel. |
| `invert_colors` | — | | No parameters. |
| `tone_curve` | *(written by `timeline.edit_curve_point`)* | | Do not set these by hand. |
| `lut` | *(the cube file is set by `timeline.set_effect_resource`)* | | An unreadable path renders un-graded. |
| `denoise` | `strength` | 0.0 | Edge-preserving noise reduction, 0.0–1.0. `0.0` is an exact no-op. |
| | `radius` | 1 | Window half-width in source pixels, rounded and clamped to 16. |
| `secondary_grade` | *(every `color_grade` name)* | *(as above)* | The correction to apply where the qualifier selects. |
| | `hueCenter` | 0.0 | Centre of the selected hue arc, in degrees. Wraps. |
| | `hueWidth` | 360.0 | Width of that arc, in degrees. `360` selects every hue. |
| | `satMin` `satMax` | 0.0, 1.0 | Selected saturation band (HSV saturation). |
| | `lumaMin` `lumaMax` | 0.0, 1.0 | Selected luma band (Rec.601). |
| | `softness` | 0.0 | Feathering outside each band, 0.0–1.0. `0.0` is a hard edge. |
| `chroma_key` | `keyR` `keyG` `keyB` | 0.0, 1.0, 0.0 | The background color to key in normalized RGB, clamped to 0–1. |
| | `tolerance` | 0.1 | Fully transparent radius around the key chroma, clamped to 0–1. |
| | `softness` | 0.1 | Width of the transition from transparent to original alpha, clamped to 0–1. |
| | `spill` | 0.0 | Suppression of the dominant key color channel on soft edges, clamped to 0–1. |
| `corner_pin` | `topLeftX` `topLeftY` | 0.0, 0.0 | Upper-left corner of the projected layer. Coordinates are normalized within the layer before timeline placement. |
| | `topRightX` `topRightY` | 1.0, 0.0 | Upper-right corner. |
| | `bottomRightX` `bottomRightY` | 1.0, 1.0 | Lower-right corner. |
| | `bottomLeftX` `bottomLeftY` | 0.0, 1.0 | Lower-left corner. The area outside the quadrilateral is transparent. |
| `shape_mask` | `shape` | 0.0 | Rectangle below 0.5, ellipse from 0.5 upward. |
| | `centerX` `centerY` | 0.5, 0.5 | Center measured from the upper-left of the clip frame. Each coordinate is clamped to 0–1. |
| | `width` `height` | 1.0, 1.0 | Fractions of the clip frame's width and height, clamped to 0–1. A zero dimension produces an empty mask. |
| | `feather` | 0.0 | Width of the transition centered on the edge, as a fraction of the shorter clip-frame dimension. Clamped to 0–1. |
| | `invert` | 0.0 | Values from 0.5 upward reverse the mask coverage. |
| `custom` | *(any)* | | Carries parameters for a kernel this build does not implement. |

There is no `temperature`, `tint`, `scale`, `rotation` or `opacity` among these. Clip opacity is
a property of the clip, set by `timeline.add_clip` or `timeline.set_clip_properties`.

`corner_pin` expects four convex corners in clockwise order. The effect passes the layer
through at its original shape when the corners cross or collapse.

`shape_mask` multiplies the clip's existing alpha by the mask coverage. The default rectangle
covers the whole clip frame. Add Shape Mask in the Inspector to edit these settings on a clip.

#### `denoise` is not `blur`

Both average a `(2·radius+1)²` window, and that is where the similarity ends. `blur` weights every
neighbour equally, so it removes noise and detail together. `denoise` weights each neighbour by a
Gaussian of its luma distance from the centre pixel, so neighbours across an edge contribute almost
nothing and the edge survives while noise in a flat region averages away.

`strength` is that Gaussian's width: at `0.05` only near-identical pixels are mixed, and at `1.0`
even strongly differing ones are. Cost grows with `radius²`, which is why `radius` is clamped to 16
rather than rejected above it.

#### The three colour wheels

`shadowsHue`/`shadowsAmount`, `midtonesHue`/`midtonesAmount` and
`highlightsHue`/`highlightsAmount` are a colour wheel expressed as its two polar coordinates: the
hue is the angle, and the amount is the distance from the centre. Each wheel drives the control its
band is conventionally shaped by — shadows through lift, midtones through gamma, highlights through
gain — and no wheel touches another band's control.

A wheel's three per-channel offsets always **sum to zero**, so it shifts the balance between
channels without also changing overall level. That is what makes it a colour balance rather than a
second brightness control.

Wheels are folded into the nine `lift`/`gamma`/`gain` values before rendering, which has two
consequences worth relying on: an `amount` of `0.0` resolves bit-for-bit to what the same project
resolved to before wheels existed, and a wheel composes with an explicit `gainR` (or `liftR`)
rather than replacing it. `secondary_grade` shares this correction vocabulary, so the wheels work
inside a qualifier too.

Set them with `timeline.set_effect_parameter`, one coordinate per call. There is no dedicated
graphical wheel widget in the Inspector; the resolved per-channel values are what it displays.

#### `secondary_grade` is `color_grade` with a qualifier

It reads the same ten correction parameters and applies them the same way, in the same order, but
only in proportion to how strongly its HSL qualifier selects each pixel. With the qualifier left at
its defaults it selects everything, so a `secondary_grade` and a `color_grade` carrying identical
correction parameters produce identical pixels — a test asserts that byte for byte.

The defaults are the widest values on purpose. A qualifier's job is to *narrow* a correction, so an
unset one means "not yet narrowed" rather than "selects nothing"; otherwise setting a gain and
seeing no change would be indistinguishable from a broken effect.

Two details worth knowing before relying on it:

- The qualifier is evaluated on the **ungraded** pixel, so raising a gain cannot pull further pixels
  into its own selection.
- `softness` feathers each band outwards — 0–60° for hue, 0–0.5 for the saturation and luma bands —
  so a selection fades out instead of showing the hard edge of its own boundary.

#### `crop_transform` coordinates

`cropLeft`/`cropTop`/`cropRight`/`cropBottom` are **absolute normalized edges** of the visible
rectangle, not insets: `{cropLeft: 0.5, cropRight: 1.0}` keeps the right half, and the defaults
`0, 0, 1, 1` keep everything. Everything outside the rectangle becomes transparent, so it shows
whatever is on a lower track or the canvas's clear colour.

The coordinates are relative to the **source frame**, and the source is fitted to the canvas
before compositing, so the same values land in the same place on the canvas whatever the source's
resolution. A right-half crop of a 1920x1080 source and of a 3840x2160 source both occupy canvas
x 0.500..1.000.

> **Divergence from upstream Palmier Pro.** Upstream's `crop` names the same four edges but means
> **insets from each edge**, where all zeros keep the full source. The two conventions are
> inverses of each other: `{left: 0.5, right: 0.05}` keeps the middle in upstream and would be an
> almost-empty rectangle here, while this port's defaults (`0, 0, 1, 1`) would be read upstream as
> cropping everything but a sliver. An agent written against upstream's semantics must convert.

## `timeline.remove_effect`

Remove one effect from a clip's effect chain by id (usable-editor Phase 3 task 9; Requirement 6.1).

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipId` | string *uuid* | **yes** | |
| `effectId` | string *uuid* | **yes** | |

Refused, with the project unchanged, when the clip or the named effect is not found.

Result: `clipId` (string), `effectId` (string), *(command result)*.

## `timeline.reorder_effects`

Reorder a clip's effect chain (usable-editor Phase 3 task 9; Requirement 6.1).

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipId` | string *uuid* | **yes** | |
| `order` | array | **yes** | effect UUID strings, a permutation of the clip's current effects |

The schema constrains `order` to an array; that every entry is a UUID string is checked by the
handler and that the entries are a permutation of the clip's effects by the command. The rendered
result of the effect chain depends on this order (Requirement 6.4): unlike `timeline.reorder_clips`,
no field of an effect is recomputed by the reorder itself, since an effect carries no timeline
geometry of its own.

Result: `clipId` (string), *(command result)*.

## `timeline.set_effect_parameter`

Set, or insert, a named numeric parameter on one of a clip's effects (usable-editor Phase 3 task 9;
Requirement 6.1).

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipId` | string *uuid* | **yes** | |
| `effectId` | string *uuid* | **yes** | |
| `parameter` | string | **yes** | |
| `value` | number | **yes** | |

Refused, with the project unchanged, when the clip or the named effect is not found. A parameter
that did not previously exist on the effect is created; undoing removes it entirely rather than
leaving it at `0`.

Result: `clipId` (string), `effectId` (string), *(command result)*.

## `timeline.set_effect_parameter_keyframes`

Replace or clear one named effect parameter's animation. The timeline preview and export evaluate
the same track, and the edit is undoable, including inside `edit.apply_batch`.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipId` | string *uuid* | **yes** | |
| `effectId` | string *uuid* | **yes** | |
| `parameter` | string | **yes** | One of the effect's `animatableParameters` in `timeline.read`. |
| `keyframes` | array | **yes** | Objects with integer `timeNs` ≥ 0, numeric `value`, optional `interpolation`, and `bezier` for Bézier segments. An empty array clears the track. |
| `timeDomain` | string | no | `timeline` (default), `clip`, `source` |

- `timeline` uses absolute timeline positions. The animation stays at those positions when the
  clip moves.
- `clip` measures elapsed timeline time from the clip's current leading edge. Moving the clip
  carries the animation with it. A trim or split that creates a new leading edge restarts this
  clock there. Use this for an entrance timed from the start of a clip.
- `source` uses timestamps from the start of the source media, including the clip's in-point
  and playback speed. The animation follows the same source frames through moves, trims, splits,
  and speed changes. Use this for a mask or correction that follows footage on that clip.

The point format and interpolation modes are the same as in `timeline.set_keyframes`.
The most recent entry at a duplicate time wins. Before the first point and after the last point
the closest value holds. Clearing the track restores the effect's static parameter or default.
Project files using clip or source time require schema 1.12. Timeline-only effect tracks retain
their existing 1.11 representation.

Result: `clipId` (string), `effectId` (string), `parameter` (string), `timeDomain` (string), `keyframeCount` (integer), *(command result)*.

### Drive a corner pin from a planar track

For an untransformed overlay that fills the canvas, add a `corner_pin` effect and mute the
overlay track before measuring the plate with `timeline.track_planar`.

1. Read the tracked samples in timeline order. Check for lost samples before applying them.
2. Convert each corner from a canvas pixel-center index to the normalized coordinates of the
   overlay. For a full-canvas overlay, use `(x + 0.5) / width` and `(y + 0.5) / height`.
   An overlay with a separate transform, crop, or aspect fit requires the corresponding
   conversion to its pre-transform image coordinates.
3. Use clip time for the overlay to carry the pin along when moved. Subtract the overlay's
   `timelineStartNs` from each sample's `positionNs` and keep samples inside its timeline span.
4. Set the matching `topLeftX`, `topLeftY`, `topRightX`, `topRightY`, `bottomRightX`,
   `bottomRightY`, `bottomLeftX`, and `bottomLeftY` tracks. Apply all eight tracks and unmute
   the overlay in one `edit.apply_batch`, using the tracker's revision to detect intervening edits.
5. Capture frames across the shot to check alignment. Revise the affected points in the
   existing tracks if the overlay drifts.

## `timeline.edit_curve_point`

Add, move or remove one control point on a tone-curve effect's master, red, green or blue curve, as
a single undoable edit (monitoring-and-grading Requirement 5.7).

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipId` | string *uuid* | **yes** | |
| `effectId` | string *uuid* | **yes** | |
| `channel` | string | **yes** | `master`, `red`, `green`, `blue` |
| `operation` | string | **yes** | `add`, `move`, `remove` |
| `index` | integer | for `move`/`remove` | ≥ 0 |
| `x` | number | for `add`/`move` | 0.0 – 1.0 |
| `y` | number | for `add`/`move` | 0.0 – 1.0 |

`add` appends a point; `index` is ignored, because rendering sorts the points by `x` regardless, so
an insertion position would be a distinction without a difference. A point's index *is* its identity
for a later `move` or `remove`, which is why those two require one and refuse rather than defaulting
to point `0`.

`remove` renumbers the points after the removed one so the indices stay contiguous, which matters
because a curve is read as a contiguous run and stops at the first gap. Undo restores the whole
channel — including the numbering — in one step.

Refused, with the project unchanged, when the clip or effect is not found, or when `index` names a
point the chosen curve does not have.

Result: `clipId` (string), `effectId` (string), `channel` (string), `operation` (string), *(command result)*.

## `timeline.set_effect_resource`

Point one of a clip's effects at an external resource file, such as a `.cube` LUT, or clear it with an
empty path (monitoring-and-grading Requirement 7.9).

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipId` | string *uuid* | **yes** | |
| `effectId` | string *uuid* | **yes** | |
| `path` | string | **yes** | a filesystem path, or `""` to clear |

The path is **not** checked for existence. A referenced LUT that is missing or unreadable leaves the
effect in the chain and renders the clip un-graded, reporting the path — it does not fail the project
open, drop the effect, or block editing. Refusing an unreadable path here would instead make a project
that opens on one machine un-editable on another.

Clearing the path removes the LUT without removing the effect. Undo restores the previous path,
including when that path was empty — which is the common case, since an effect just added has none.

Result: `clipId` (string), `effectId` (string), `path` (string), *(command result)*.

## `timeline.add_transition`

Set a clip's incoming transition (crossfade, wipe, slide, fade, ...).

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipId` | string *uuid* | **yes** | |
| `kind` | string | **yes** | `crossfade`, `dip_to_color`, `wipe`, `slide`, `fade` |
| `durationNs` | integer | **yes** | ≥ 0 |

Result: `transitionId` (string), *(command result)*.

The transition region is `[clip.timelineStart, clip.timelineStart + durationNs)` — at the
**incoming** clip's leading edge — and it is the one place two clips on a track may overlap.

**Arranging an overlap takes three calls, in this order.** `timeline.add_clip` refuses an
overlapping placement with *"clips overlap outside an explicit transition region"*, and a
transition can only be attached to a clip that already exists, so add the clip contiguously
first, attach the transition, then move it back over its neighbour:

```jsonc
{"tool": "timeline.add_clip",       "args": {"timelineStartNs": 2000000000, "...": "..."}}
{"tool": "timeline.add_transition", "args": {"clipId": "<id>", "kind": "crossfade",
                                             "durationNs": 1000000000}}
{"tool": "timeline.move_clip",      "args": {"clipId": "<id>", "timelineStartNs": 1000000000}}
```

What each kind does over the region, where *p* runs 0 to 1 across it:

| Kind | Behaviour |
|---|---|
| `crossfade` | The incoming clip's coverage ramps 0 to 1, dissolving over whatever is beneath. |
| `fade` | Identical arithmetic; with no overlapping neighbour this is a fade up from the render target's clear colour. |
| `dip_to_color` | The outgoing clip fades out over the first half and the incoming rises over the second, so the frame passes through the clear colour at the midpoint. |
| `wipe` | A hard vertical edge travels left to right, revealing the incoming clip. |
| `slide` | The incoming clip travels in from the right edge at full coverage. |

An overlap is not required: a transition on a clip with no neighbour blends against the clear
colour, which is what makes `fade` useful at the head of a track. `dip_to_color` dips to the
render target's clear colour because `Transition` carries no colour field of its own yet.

## `timeline.add_text_clip`

Add a text clip — a title or lower third — onto a text track at a timeline position
(usable-editor Phase 4 task 12; Requirement 9). The clip carries no source media: it is placed
through the same `AddClipCommand` every media clip uses, but with no asset reference, and it must
land on a `TrackKind::Text` track (create one with `timeline.add_track` and `kind: "text"`).

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `trackId` | string *uuid* | **yes** | must name a text track |
| `clipId` | string *uuid* | no | generated when omitted |
| `timelineStartNs` | integer | no | ≥ 0; default 0 |
| `durationNs` | integer | **yes** | ≥ 1 |
| `content` | string | **yes** | |
| `fontFamily` | string | no | default `sans-serif`; substituted and reported when unavailable |
| `pointSize` | number | no | ≥ 1; default 24 |
| `colorR` | number | no | 0..1; default 1 |
| `colorG` | number | no | 0..1; default 1 |
| `colorB` | number | no | 0..1; default 1 |
| `colorA` | number | no | 0..1; default 1 |
| `alignment` | string | no | `left`, `center`, `right`; default `center` |
| `x` | number | no | 0..1 (normalized anchor); default 0.5 |
| `y` | number | no | 0..1 (normalized anchor); default 0.5 |

Refused, with the project unchanged, when the resulting style is not internally well-formed (a
non-positive `pointSize`, or a colour/position value outside its declared range would already be
rejected by the declared bounds above).

Result: `clipId` (string), *(command result)*.

## `timeline.set_text_content`

Change a text clip's displayed string (usable-editor Phase 4 task 12; Requirement 9.2).

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipId` | string *uuid* | **yes** | must name a text clip |
| `content` | string | **yes** | |

Refused, with the project unchanged, when the named clip does not exist or is not a text clip.

Result: `clipId` (string), *(command result)*.

## `timeline.set_text_style`

Change a text clip's font, size, colour, alignment and/or screen position (usable-editor Phase 4
task 12; Requirement 9.2). Every argument but `clipId` is optional; a field left out is left exactly
as it was, and any combination that IS supplied changes in one undoable edit.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipId` | string *uuid* | **yes** | must name a text clip |
| `fontFamily` | string | no | |
| `pointSize` | number | no | ≥ 1 |
| `colorR` | number | no | 0..1 |
| `colorG` | number | no | 0..1 |
| `colorB` | number | no | 0..1 |
| `colorA` | number | no | 0..1 |
| `alignment` | string | no | `left`, `center`, `right` |
| `x` | number | no | 0..1 (normalized anchor) |
| `y` | number | no | 0..1 (normalized anchor) |

Refused, with the project unchanged, when the named clip does not exist or is not a text clip.

Result: `clipId` (string), *(command result)*.

## `timeline.add_caption_cue`

Add a caption cue onto a caption track at a timeline position (usable-editor Phase 4 task 13;
Requirement 10). The cue carries no source media and no styling of its own: it is placed through
the same `AddClipCommand` every media/text clip uses, but with no asset reference, and it must land
on a `TrackKind::Caption` track (create one with `timeline.add_track` and `kind: "caption"`).

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `trackId` | string *uuid* | **yes** | must name a caption track |
| `clipId` | string *uuid* | no | generated when omitted |
| `timelineStartNs` | integer | no | ≥ 0; default 0 |
| `durationNs` | integer | **yes** | ≥ 1 |
| `text` | string | **yes** | must not be empty |

Result: `clipId` (string), *(command result)*.

## `timeline.import_captions`

Import up to 512 cues onto an existing caption track in one undoable edit. Palmier preserves
millisecond timing and line breaks. Cue identifiers, positioning settings and document-level style
blocks are skipped. Inline markup remains literal caption text. If any cue overlaps another cue
on the destination track, the entire import is rejected.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `trackId` | string *uuid* | **yes** | Existing caption track |
| `format` | string | **yes** | `srt` or `webvtt` |
| `content` | string | **yes** | UTF-8 document text, up to 128 KiB |
| `offsetNs` | integer | no | Non-negative offset added to every cue time, defaults to 0 |

Result: `count` (integer), `clipIds` (array, in document order).

## `timeline.set_caption_text`

Change a caption cue's displayed text.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipId` | string *uuid* | **yes** | must name a caption cue |
| `text` | string | **yes** | must not be empty |

Refused, with the project unchanged, when the named clip does not exist, is not a caption cue, or
`text` is empty.

Result: `clipId` (string), *(command result)*.

## `timeline.retime_caption_cue`

Change a caption cue's start position and/or duration in one undoable edit. At least one of
`timelineStartNs` or `durationNs` must be given; either changes in the same single edit.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipId` | string *uuid* | **yes** | must name a caption cue |
| `timelineStartNs` | integer | no | ≥ 0 |
| `durationNs` | integer | no | ≥ 1 |

Refused, with the project unchanged, when neither argument is given, when the resulting duration
would be non-positive, or when the new timing would overlap another cue on the same track.

Result: `clipId` (string), *(command result)*.

## `timeline.remove_caption_cue`

Remove a caption cue by id from whichever track holds it.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `clipId` | string *uuid* | **yes** | |

Result: `clipId` (string), *(command result)*.

## `edit.undo`

Revert the most recently applied edit; reports a no-op when the undo history is empty.

No arguments.

Result: `undone` (bool), `indication` (string — the engine's message), `undoDepth` (integer),
`redoDepth` (integer).

An empty history is a **success** with `undone: false` and the engine's indication, not an error, so
a caller can tell "there was nothing to undo" from "the undo failed".

## `edit.redo`

Re-apply the most recently undone edit; reports a no-op when the redo history is empty.

No arguments.

Result: `redone` (bool), `indication` (string), `undoDepth` (integer), `redoDepth` (integer). The
empty-history rule is the same as `edit.undo`'s.

## `edit.apply_batch`

Apply an ordered group of up to 32 timeline edits as one undo step. Read `timeline.read` immediately
before planning the edit and pass its `revision` as `expectedRevision`. The tool rejects a stale
revision before applying anything. Use `requestId` to recover the reply to the most recent batch
after a disconnect. Retry with the same arguments and ID while the project remains at the
resulting revision.

Each element of `edits` is an object with the tool `name` and its `arguments` object. The batch
supports track, marker, clip, layout, keyframe, effect, transition, title and caption edits that use
the timeline engine. File operations, external media jobs and history operations use their own
tools. Supply explicit clip IDs when a later call needs to refer to a clip created earlier in the
batch.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `expectedRevision` | integer | **yes** | Current revision from `timeline.read` |
| `edits` | array | **yes** | 1 to 32 timeline tool calls in execution order |
| `requestId` | string *uuid* | no | Client-generated ID for retrying the same batch |

A failed edit reports its one-based index and leaves the timeline and undo/redo history intact.

Result: `revision` (integer), `results` (array of individual tool replies in execution order).

## `generation.generate`

Trigger generative media (image/video) from a prompt and place it. Hook-backed: requires a
configured generative backend, and an unmet account/credential precondition is reported as a
`FailedPrecondition` naming what is missing.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `prompt` | string | **yes** | 1–2000 characters |
| `model` | string | **yes** | a model id the configured backend serves |
| `trackId` | string *uuid* | **yes** | the track to place the generated clip on |
| `mediaType` | string | no | `video`, `image`, `audio`; defaults to `video` |
| `mode` | string | no | `generate`, `upscale`; defaults to `generate` |
| `sourceAssetId` | string *uuid* | no | the clip to upscale (`mode: "upscale"`), or the clip audio is generated FROM rather than from `prompt` alone |
| `targetWidth` | integer | no | ≥ 1, requested output width in pixels for `mode: "upscale"` |
| `targetHeight` | integer | no | ≥ 1, requested output height in pixels for `mode: "upscale"` |
| `requestedDurationTicks` | integer | no | ≥ 1, nanoseconds, requested audio duration for `mediaType: "audio"` |
| `params` | object | no | model-specific **string** parameters; non-string members are ignored |
| `framePosition` | integer | no | ≥ 0, frames from timeline start; defaults to 0 |
| `sourceInTicks` | integer | no | ≥ 0, nanoseconds; defaults to 0 |
| `sourceOutTicks` | integer | no | ≥ 1, nanoseconds, greater than `sourceInTicks` |

Whether `model` is one the backend serves is an open, backend-defined set, and
`sourceOutTicks > sourceInTicks` is a cross-field relation; neither is expressible in the schema, so
both are enforced downstream. The model catalog (`generation.list_models`) is what makes `model`,
`mode: "upscale"` and an audio duration range checkable at all: naming a model absent from the
catalog, a mode a named model does not serve, or an audio duration outside a named model's declared
range is refused before submission, naming the offending value.

Result: `assetId` (string), `sourcePath` (string), `clipId` (string), `timelineStartTicks`
(integer).

## `generation.list_models`

List every model in the generation model catalog, grouped by provider (usable-editor Phase 2 task 7;
PR 406).

No arguments.

Result: `providers` (object) — each member key is a provider name and its value is an array of that
provider's models. Each model entry carries the fields id, mediaType and servesUpscale and, only for an
audio-generation model, minDurationTicks and maxDurationTicks (integer nanosecond values).

## `timeline.transcribe_to_captions`

Transcribe a clip's audio and place the resulting segments as caption cues on a caption track
(usable-editor Phase 4 task 13; Requirement 10.4). Hook-backed: requires a configured recognizer
backend; absent one, refused by name — hand-authored caption editing through the other four caption
tools remains available either way (Requirement 10.5).

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `sourceClipId` | string *uuid* | **yes** | must name a clip with decodable audio |
| `captionTrackId` | string *uuid* | **yes** | must name a caption track |

A clip with no detectable audio track produces zero cues and `status: "no_audio_found"` rather than
an error (mirroring `services::TranscriptionService`'s own Requirement 4.4 indication) — a caption
track with nothing to transcribe is a normal outcome, not a failure.

Result: `status` (string — `"transcribed"` or `"no_audio_found"`), `cuesAdded` (integer).

## `timeline.capture_frame`

Capture the composited frame at a timeline position as a file or an inline PNG preview. Both modes
use the live preview compositor and require the corresponding image encoder.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `outputPath` | string | no | required in file mode, omitted in image mode. At least 1 character |
| `positionNs` | integer | **yes** | ≥ 0 |
| `mode` | string | no | `file` (default) or `image` |

Image mode is for vision-capable MCP clients. It returns the PNG in `result.content` as an MCP
`image` block alongside a text summary. It preserves the canvas aspect ratio and uses a longest
edge of up to 640 pixels. The encoder reduces the edge further when needed to fit the 512 KiB PNG
limit. Each call inspects one position.

| Field | Notes |
|---|---|
| `outputPath` (string) | Present only in file mode. Destination path for the full-size capture. |
| `positionNs` (integer) | Present only in image mode. Timeline position rendered for the preview. |
| `revision` (integer) | Present only in image mode. Project revision rendered for the preview. |
| `width` (integer) | Present only in image mode. Encoded preview width in pixels. |
| `height` (integer) | Present only in image mode. Encoded preview height in pixels. |

## `timeline.capture_contact_sheet`

Render frames from one project revision and return a two-column PNG contact sheet as an MCP image.
The tiles follow request order from left to right, then top to bottom. Each tile preserves the canvas
aspect ratio. The sheet fits within a 640-pixel longest edge and a 512 KiB PNG.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `positionsNs` | array | **yes** | 2–6 non-negative integer timeline positions in nanoseconds |

| Field | Type | Notes |
|---|---|---|
| `revision` | integer | Project revision rendered for the contact sheet |
| `width` | integer | Encoded sheet width in pixels |
| `height` | integer | Encoded sheet height in pixels |
| `tiles` | array | One entry per requested position, in request order |

Each tile contains `positionNs`, `x`, `y`, `width`, and `height`. Tile coordinates are measured in
encoded image pixels from the top-left corner of the PNG.

## `timeline.track_point`

Follow a visible point through the composited timeline. The tool renders the requested timestamps
from one project revision and looks for the seed's luminance pattern near the last successful match.
Coordinates use integer columns and rows of the full project canvas, with `(0, 0)` at the top left.
When seeding from a scaled frame preview, scale the coordinates to the canvas dimensions first.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `positionsNs` | array | **yes** | 2–24 strictly increasing non-negative integer nanosecond positions. The first position is the seed frame. |
| `x` | integer | **yes** | Seed column in canvas pixels. The full patch must fit on the canvas. |
| `y` | integer | **yes** | Seed row in canvas pixels. The full patch must fit on the canvas. |
| `patchRadius` | integer | no | 2–10 canvas pixels. Defaults to 6. The square patch is `2 * patchRadius + 1` pixels wide. |
| `searchRadius` | integer | no | 1–48 canvas pixels on each axis, measured from the last match. Defaults to 24. |

Choose a textured seed with a distinctive surrounding pattern. The tool returns an error when the
seed lacks texture or a frame fails to render. Use timestamps close enough together that the feature
stays in the search window. Tracking estimates translation at integer-pixel precision.

| Field | Type | Notes |
|---|---|---|
| `revision` | integer | Project revision rendered for the samples |
| `width` | integer | Full canvas width in pixels |
| `height` | integer | Full canvas height in pixels |
| `trackedThroughNs` | integer | Last successfully located timestamp, or the seed timestamp if the next sample was lost |
| `samples` | array | One entry per requested timestamp, in request order |

Each sample contains `positionNs`, `x`, `y`, `confidence`, and `lost`. The seed has confidence 1.
For subsequent matches, the score ranges from 0 to 1 based on pattern similarity and how clearly the
best match outranks competing locations. A weak or ambiguous match has `lost` set to `true` and
null coordinates. Later samples are marked lost with confidence 0. The tool leaves the project
revision and undo history intact.

## `timeline.track_planar`

Track a flat surface through the composited timeline using a convex quadrilateral on the seed
frame. The tracker selects up to nine textured patches fully inside the quad and estimates a
projective transform from their matches. The projected corners can follow perspective changes
and remain usable when a minority of anchors are occluded or move independently of the plane.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `positionsNs` | array | **yes** | 2–24 strictly increasing non-negative integer nanosecond positions. The first position is the seed frame. |
| `corners` | array | **yes** | Four objects with non-negative integer `x` and `y` pixel indices inside the full canvas. Order is top left, top right, bottom right, bottom left, clockwise. |
| `patchRadius` | integer | no | 2–10 canvas pixels. Defaults to 6. |
| `searchRadius` | integer | no | 1–48 canvas pixels on each axis from each anchor's last projected position. Defaults to 24. |

Choose a surface with distinctive texture distributed across the quad and sample frequently
enough that features stay in the search window. Each tracked frame needs at least four usable
matches and a majority of the original anchors. The tool returns an error when the seed lacks
usable texture or a frame fails to render. Large changes in scale, rotation or appearance can
cause loss because the matches use luminance patches from the seed frame.

| Field | Type | Notes |
|---|---|---|
| `revision` | integer | Project revision rendered for the track |
| `width` | integer | Full canvas width in pixels |
| `height` | integer | Full canvas height in pixels |
| `trackedThroughNs` | integer | Last successful timestamp, including the seed |
| `samples` | array | One entry per requested timestamp, in request order |

Each sample contains `positionNs`, `corners`, `confidence`, and `lost`. A successful sample's
four `{x, y}` corners follow the seed order and can be fractional or outside the canvas. The seed
has confidence 1. Subsequent confidence scores reflect match strength and the fraction of
anchors supporting the transform. An unusable fit sets `lost` to `true`, `corners` to null, and
`confidence` to 0 for that sample and all following samples. The tool leaves the project revision
and undo history intact.

## `timeline.export`

Render the timeline to an output file at a selected container, codec, resolution, frame rate and bit
rate. Hook-backed: requires a configured export engine.

| Argument | Type | Required | Accepted values |
|---|---|---|---|
| `outputPath` | string | **yes** | at least 1 character |
| `format` | string | **yes** | published as a free string; the coordinator accepts `mp4`, `mov`, `mkv`, `webm` |
| `width` | integer | no | 128–3840; defaults to the project canvas width |
| `height` | integer | no | 128–2160; defaults to the project canvas height |
| `codec` | string | no | `h264`, `hevc`, `vp9`; defaults to `vp9` for a `webm` container and `h264` otherwise |
| `fps` | number | no | 1–120; defaults to the project timeline frame rate |
| `bitrateKbps` | integer | no | 100–200000; defaults to 8000 |
| `includeAudio` | boolean | no | defaults to `true` |
| `preferHardware` | boolean | no | defaults to `true` |
| `overwrite` | boolean | no | defaults to `false`, which preserves an existing destination |

Replacing an existing file is never implied: without `overwrite: true` an existing destination is
preserved and the request refused. The container vocabulary, the parent directory's existence and
writability, and whether the destination already exists are all checked by the coordinator, which
owns the message naming the parameter.

Any `TrackKind::Caption` cue in the project is burned into the exported video unconditionally (no
argument gates this) and is also written out as a sidecar SubRip (`.srt`) file next to `outputPath`
(same base name, `.srt` extension); the two derive their timing from the identical clip fields, so
they cannot disagree about when a cue is on screen. A project with no caption cues writes no
sidecar file and reports no `captionsSidecarPath`.

Result:

| Field | Type | Notes |
|---|---|---|
| `outputPath` | string | |
| `framesEncoded` | integer | |
| `plannedFrames` | integer | |
| `encoderName` | string | the one selected encoder, e.g. `h264_nvenc` or `libx264` |
| `usedHardwareEncode` | boolean | |
| `usedSoftwareFallback` | boolean | never `true` together with `usedHardwareEncode` |
| `fallbackReason` | string | present only when a fallback reason was recorded |
| `containsAudio` | boolean | |
| `audioFrames` | integer | present only when `containsAudio` is `true` |
| `durationNs` | integer | |
| `projectModified` | boolean | always `false` — the worker runs on a value-copy snapshot |
| `captionsSidecarPath` | string | present only when the exported project had at least one non-muted caption cue and the sidecar `.srt` file was written successfully alongside `outputPath` |

`preferHardware: true` is a request, not a guarantee. Which encoder actually runs, and what a
`fallbackReason` can say, is [`HARDWARE_ENCODE.md`](HARDWARE_ENCODE.md).

## Next

- Reach the endpoint: [`MCP_CLIENTS.md`](MCP_CLIENTS.md)
- Drive the tools end to end: [`QUICKSTART.md`](QUICKSTART.md)
