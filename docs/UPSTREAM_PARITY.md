<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

# Upstream parity report

This is the Parity_Report of Requirement 13. It is a **checked** document: the parity checker in
`tests/support/ReportParser` parses it and fails the Verification_Suite on any defect
(Requirement 13.8). Every field below is written to be found by that parser, so a field it cannot
find is a defect in this document, not in the parser.

## Provenance (Requirement 13.4)

- upstream-repository: https://github.com/palmier-io/palmier-pro
- upstream-ref: 8805801 (tag `last-gpl-source`), the last commit whose source is published
    under GPLv3.
    Releases after `last-gpl-source` are proprietary, so this tag is the newest upstream
    source that can be read and compared against.

  An earlier revision of this document recorded the upstream repository as unreachable and
  took the upstream side of every row from the upstream description in
  `.kiro/specs/end-to-end-editor-integration/requirements.md` instead. That was wrong:
  palmier-io/palmier-pro is public, and the comparison has since been made against its
  actual source. The authoritative upstream tool surface is the `ToolName` enum in
  `Sources/PalmierPro/Agent/Tools/ToolDefinitions.swift`, which declares **52 tools**
  against this port's 44. The 22 tool-category and 12 capability-area names below still
  come from the requirements document, because those are the categories Requirements 13.1
  and 13.2 name rather than an upstream artefact.
- linux-ref: 07d3222c941f2b857fb65cb0ac6750d21c907a9a (branch `main`)
- comparison-date: 2026-09-14

## Status definitions (Requirement 13.7)

Status is decided by **reachability at the product surface** — that is, whether an operation can
actually be performed by a user of the Editor_Shell or by a caller of the Tool_Surface. Whether a
class exists, compiles or is unit-tested does not enter into it.

- **present** — every upstream operation in the entry is reachable in the Linux port, either
  through the Tool_Surface (`services::ToolRegistry`, as served by `tools/call`) or through the
  Editor_Shell (`ui::MainWindow` and its panels).
- **partial** — at least one, but not every, such operation is reachable.
- **absent** — no such operation is reachable. A component may exist and still score `absent`: if
  nothing registers it with the Tool_Surface and no panel exposes it, no operation of that entry
  can be performed, which is what this report measures.

## Field rules

Stated explicitly because the checker of task 12.3 is written against this document.

| Field | Values | Rule |
|---|---|---|
| `category` / `area` | the names in Requirements 13.1 and 13.2 | exactly once per table |
| `status` | `present` \| `partial` \| `absent` | exactly one |
| `linux-components` | comma-separated component names, or `none` | `none` only where no Linux component exists, which implies `status: absent` |
| `priority` | `must` \| `should` \| `later` | present if and only if `status` is `absent` or `partial`; `-` otherwise |
| `rationale` | 1–200 characters | present if and only if `priority` is present; `-` otherwise |
| `macos-framework` | framework name, or `-` | when set, `linux-replacement` must be set |
| `linux-replacement` | technology name \| `out-of-scope: <1–200 char reason>` \| `-` | as above |

Two conventions the checker must know:

- **An entry is identified by the pair (table, name).** `multicam` is both a tool category and a
  capability area; the two rows are different entries and both are required. Nothing else collides
  across the two tables.
- **`must` / `should` / `later`** mean what Requirement 13.3 says: `must` = needed for the Linux
  port to complete the import → edit → playback → save → open → export workflow; `should` = needed
  for upstream parity but not for that workflow; `later` = deferred beyond parity.

The only **ordered** list in this document is the build-order projection, so a checker may treat
every `N. ` line as a build-order item.

## Table 1 — upstream agent tool categories (22 entries, Requirement 13.1)

| category | status | linux-components | priority | rationale | macos-framework | linux-replacement |
|---|---|---|---|---|---|---|
| clips | present | core::EditCommands, services::ToolRegistry timeline.add_clip/delete_clip/move_clip/trim_clip/split_clip/reorder_clips/ripple_delete/ripple_trim/close_gap | - | - | - | - |
| timeline | present | core::TimelineEngine, core::Marker, core::MarkerEditCommands, services::ToolRegistry timeline.read/add_track/remove_track/set_track_muted/add_marker/remove_marker, edit.undo, edit.redo, ui::TimelinePanel, ui::TimelineGraphView | - | - | - | - |
| texts | present | core::TextStyle, core::Clip::textStyle, services::ToolRegistry timeline.add_text_clip/set_text_content/set_text_style, gpu::Compositor, ui::QtTextRasterizer | - | - | - | - |
| captions | partial | core::TrackKind::Caption, core::Clip::captionText, services::ToolRegistry timeline.add_caption_cue/set_caption_text/retime_caption_cue/remove_caption_cue/transcribe_to_captions, gpu::Compositor, services::CaptionExport | should | core::TrackKind::Caption, Clip::captionText and four cue tools plus burn-in and sidecar SRT export all work; transcribe_to_captions always reports Unsupported, since no recognizer is bundled. | - | - |
| transcription | partial | services::TranscriptionService, services::ToolRegistry timeline.transcribe_to_captions | should | services::TranscriptionService is now constructed and reachable through timeline.transcribe_to_captions, but no recognizer backend is bundled or pluggable, so it always reports Unsupported by name. | - | - |
| color | present | core::EffectType::ColorGrade/ToneCurve/Lut/SecondaryGrade, core::ToneCurve, core::colorWheelOffsets, core::qualifierMask, gpu::CubeLut, gpu::VideoScopes, services::ToolRegistry timeline.edit_curve_point/set_effect_parameter/set_effect_resource, ui::InspectorPanel | - | - | - | - |
| effects | present | core::EffectType, gpu::EffectKernels, gpu::Compositor, services::ToolRegistry timeline.add_effect/remove_effect/reorder_effects/set_effect_parameter, ui::InspectorPanel | - | - | - | - |
| denoise | present | core::EffectType::Denoise, core::denoiseValues, gpu::EffectKernel::Denoise, gpu::applyDenoise, gpu::Compositor, services::ToolRegistry timeline.add_effect/set_effect_parameter, ui::InspectorPanel | - | - | - | - |
| multicam | partial | core::ClipGroup, core::EditCommands::RippleTrimCommand, services::ToolRegistry timeline.ripple_trim | should | A ripple-trim on a grouped clip propagates the same source-time delta to every clipGroups member (PR 397); no angle-switching tool exists, so angles trim in sync but cannot be cut between. | - | - |
| organize | partial | core::MediaAssetRef::tags, services::ToolRegistry media.set_tags, ui::MediaBrowserViewModel | later | MediaAssetRef::tags lets an asset carry free-form labels, round-tripping through save/open, and media.set_tags publishes this; no bin, folder, rating or colour-label structure exists. | - | - |
| layout | present | core::Transform, core::layoutTransforms, core::EditCommands::SetClipTransformsCommand, gpu::LayerPlacement, core::EffectType::CropTransform, services::ToolRegistry timeline.apply_layout/timeline.set_clip_properties | - | - | - | - |
| media | partial | services::MediaImportService, core::MediaManager, services::ToolRegistry media.import/media.list/media.relink, ui::MediaBrowserPanel | should | Import, list and undoable relinking are available through MCP. The media browser shows the library and a selected clip's retained versions and key moments. Asset removal and standalone re-probing remain open. | - | - |
| import | present | services::MediaImportService, media::MediaProbe, media::ImportValidation, services::ToolRegistry media.import | - | - | - | - |
| export | present | services::ExportCoordinator, media::ExportEngine, media::MediaEncoder, media::EncoderSelector, services::ToolRegistry timeline.export | - | - | - | - |
| generate | present | services::GenerativeBackendRegistry, services::HostedGenerativeBackend, services::ByokGenerativeBackend, services::OpenSslGenerativeHttpTransport, services::GenerativeClient, services::GenerativeMediaCoordinator, services::ToolRegistry generation.generate | - | - | - | - |
| projects | present | services::ProjectSession, services::ProjectStore, services::ProjectSaveService, services::ToolRegistry project.create/project.open/project.save/project.info | - | - | - | - |
| project settings | present | core::Project, core::EditCommands::SetProjectSettingsCommand, services::ToolRegistry project.create/project.info/project.set_settings, ui::ProjectSettingsDialog | - | - | - | - |
| search | absent | none | later | No search index, search tool or search field exists; assets and clips can only be listed in full, so a project cannot be searched. | - | - |
| sync | absent | none | later | No synchronisation operation exists on any surface, neither audio-based angle alignment nor project or account sync; this category's upstream meaning is unconfirmed. | - | - |
| beats | absent | services::KeyMomentDetector, services::KeyMomentMarkers | later | The key-moment components have no bundled analysis backend and no tool or panel reaches them, so no beat or key-moment marker can be produced. | - | - |
| capture frame | present | services::StillFrameCapture, services::ToolRegistry timeline.capture_frame, ui::QtImageEncoder, ui::MainWindow | - | - | - | - |
| words | absent | none | later | Word-level transcript editing has no component: no transcript is reachable at the product surface and no word-addressed trim operation exists. | - | - |

## Table 2 — upstream user-facing capability areas (12 entries, Requirement 13.2)

| area | status | linux-components | priority | rationale | macos-framework | linux-replacement |
|---|---|---|---|---|---|---|
| timeline editing | present | core::TimelineEngine, core::EditCommands, services::ToolRegistry, ui::TimelineViewModel, ui::TimelineModel, ui::TimelinePanel, ui::TimelineGraphView, ui::MainWindow, ui::InspectorViewModel, ui::MediaBrowserViewModel | - | - | - | - |
| multicam | partial | core::ClipGroup, core::EditCommands::RippleTrimCommand, services::ToolRegistry timeline.ripple_trim | should | A ripple-trim on a grouped clip propagates in sync to every clipGroups member (PR 397); angle switching is still deferred, so multi-angle footage trims together but cannot be cut between angles. | - | - |
| transcription and captions | partial | core::TrackKind::Caption, services::TranscriptionService, services::ToolRegistry, services::CaptionExport, gpu::Compositor | should | Caption cues can be authored, edited, retimed, burned in and written as an SRT sidecar; the audio-to-cues bridge always reports Unsupported, since no recognizer backend is bundled or pluggable. | - | - |
| text and graphics | partial | core::TextStyle, core::Clip::textStyle, services::ToolRegistry timeline.add_text_clip/set_text_content/set_text_style, gpu::Compositor, ui::QtTextRasterizer, ui::InspectorPanel | should | A title/lower-third text clip type, three creation/edit/style tools and a QPainter-backed renderer shared by preview and export now exist; no shape layer does. | - | - |
| color and effects | present | gpu::EffectKernels, gpu::Compositor, core::ToneCurve, core::colorWheelOffsets, core::qualifierMask, gpu::CubeLut, gpu::LutCache, gpu::VideoScopes, ui::CurveEditorWidget, ui::ScopesPanel, ui::InspectorPanel | - | - | - | - |
| audio scrub and metering | present | media::measureLevels, ui::AudioMeterWidget, media::PeakEnvelopeService, ui::TimelineGraphView waveforms, ui::ScrubAudioController, ui::AudioPlaybackDriver | - | - | SwiftUI | Qt 6 Widgets |
| generation and upscaling | present | services::GenerationModelCatalog, services::GenerativeBackendRegistry, services::HostedGenerativeBackend, services::ByokGenerativeBackend, services::OpenSslGenerativeHttpTransport, services::GenerativeClient, services::GenerativeMediaCoordinator, services::ToolRegistry generation.list_models/generation.generate | - | - | - | - |
| project browser and search | partial | ui::MediaBrowserViewModel, ui::MediaBrowserPanel, core::MediaAssetRef::tags | later | The media browser panel lists the library with per-asset tags and a name/path/tag filter field now; no bin, folder structure or indexed search exists, so assets cannot be organised hierarchically. | SwiftUI | Qt 6 Widgets |
| MCP and agent chat | partial | services::McpServer, services::McpProtocolHandler, services::McpSessionRegistry, services::RemoteAccessGate, services::AgentOrchestrator, services::OfflineIntentInterpreter, ui::AgentChatPanel | must | initialize, tools/list and tools/call work over JSON-RPC 2.0, the offline interpreter maps utterances, and the agent chat panel is mounted; no SSE stream or tools/list_changed. | SwiftUI | Qt 6 Widgets |
| settings | partial | app::AppSettings, app::AppConfig | should | Defaults, config file, environment and flags are honoured at startup only; nothing changes a setting at runtime and there is no preferences surface. | SwiftUI | Qt 6 Widgets |
| telemetry | absent | none | later | No telemetry, metrics or crash-reporting component exists in the tree, and Requirements 1 to 16 do not ask for one, so nothing is collected or reported. | - | - |
| auto-update | absent | none | later | No in-app update check exists; Linux delivery is by distribution packaging (deb, flatpak and AppImage under packaging/), so updates arrive through the package manager. | - | - |

## Build order (Requirement 13.9)

Exactly the `absent` and `partial` entries of both tables — 17 of the 34 — sorted `must` before
`should` before `later`. This list is a **projection** of the two tables and carries no
independent facts: an entry appears here if and only if its status above is `absent` or `partial`,
with the priority recorded above. The seventeen omitted entries are the seventeen `present` ones —
`import`, `export`, `projects`, `generate`, `clips`, `effects`, `project settings`, `texts`,
`capture frame`, `layout`, `color`, `denoise` and `timeline` (all table 1; the last three as of
the colour-wheel/secondary-grade, denoise and marker work respectively), plus
`generation and upscaling`, `timeline editing`, `audio scrub and metering` and
`color and effects` (all capability
areas; the second as of usable-editor task 11, the third as of monitoring-and-grading tasks 1
to 3, and the fourth as of the same denoise and colour-wheel work).

Each item is written `<name> (<table>) — <priority>` because `multicam` appears in both tables.

1. MCP and agent chat (capability area) — must
2. captions (tool category) — should
3. transcription (tool category) — should
4. multicam (tool category) — should
5. media (tool category) — should
6. multicam (capability area) — should
7. transcription and captions (capability area) — should
8. text and graphics (capability area) — should
9. settings (capability area) — should
10. organize (tool category) — later
11. search (tool category) — later
12. sync (tool category) — later
13. beats (tool category) — later
14. words (tool category) — later
15. project browser and search (capability area) — later
16. telemetry (capability area) — later
17. auto-update (capability area) — later

Counts, so a reader can check the projection without re-deriving it: 34 entries total — 17 `present`, 11 `partial`, 6 `absent`; 17 in this list, of which 1 `must`, 8 `should` and 8 `later`. Per table:
table 1 holds 22 entries (13 `present`, 5 `partial`, 4 `absent`, so 9 appear below) and table 2
holds 12 (4 `present`, 6 `partial`, 2 `absent`, so 8 appear below).

## Known limits of this comparison

Recorded because Requirement 13.7 makes every status a factual claim about upstream, and three of
those claims rest on weaker evidence than the rest.

- **No upstream tree was observed.** `upstream-ref` is `unknown` for the reason given in the
   provenance block. The upstream side of this report is the description in
   `requirements.md` ("Upstream reference"), which enumerates the 22 tool categories, the module
   layout and the MCP surface, but not the individual operations inside each category. Every
   Linux-side claim, by contrast, was read from this tree at `linux-ref`.
- **The three `present` rows are the weakest.** `import`, `export` and `projects` are scored
   `present` because every operation this repository's own requirements define for them
   (Requirements 2, 7 and 3 respectively) is reachable through the Tool_Surface, and no missing
   operation is known. Because upstream's per-category operation list could not be enumerated, an
   upstream operation outside those requirements would make the row `partial`. Every other row
   cites a specific missing Linux-side operation, so it does not depend on that assumption.
- **Three category names are ambiguous without the upstream tree**: `sync` (audio-based angle
   alignment, or project/account sync), `layout` (clip layout and picture-in-picture, or editor
   panel layout) and `organize` (bins and folders, or tagging). Each is scored the same under
   either reading — nothing of the kind is reachable, and for `layout` only `crop_transform` is —
   so the ambiguity does not change the status, but it does mean the rationale names the Linux gap
   rather than the upstream feature.
- **macOS framework attribution is deliberately shallow.** The only macOS-only framework this
   tree evidences is **SwiftUI**, recorded in `requirements.md` as the upstream UI technology; its
   Linux replacement is Qt 6 Widgets, as the shell design and the PR 404 and PR 408 entries in
   `docs/PORT_BACKLOG.md` describe. No evidence was found for any other upstream framework
   dependency, so no other row names one rather than guessing at Metal, AVFoundation, Speech or an
   updater framework. Those rows carry `-`, which asserts nothing.
- **`present` is about reachability, not about verification.** `export` is `present` because the
   full export path is reachable through `timeline.export`; hardware encode on it remains
   unverified, because no host in this environment has a hardware or software H.264 encoder — see
   the task 9.8 note in `tasks.md`. Reachability and verification are tracked separately by design.
- **2026-08-20 re-check (`.kiro/specs/usable-editor` Phase 2, tasks 6–7).** The generation rows now reflect
  the complete reachable generative surface. `services::OpenSslGenerativeHttpTransport` provides the
  real HTTPS path verified against a local TLS server, while `GenerationModelCatalog` supplies
  provider-grouped models and capability flags to `generation.list_models` and `generation.generate`.
  The same generation tool accepts catalog-validated upscale requests and source-or-prompt audio
  requests with model-specific duration bounds. `generate` remains `present`, and `generation and
  upscaling` moves from `partial` to `present`: prompt video/image, catalog model selection, upscale
  and audio generation all complete through `GenerativeMediaCoordinator`, with generated assets
  registered and placed as one undoable edit. The acceptance checks for PRs 406, 396 and 395 are
  recorded `complete` in `docs/PORT_BACKLOG.md` and passed in CI run `32404256042`, whose explicit
  CTest result was 1275/1275 tests passed. No other parity row changed in this re-check.
- **`linux-ref` is a moving target.** It records the commit this comparison was read from. Work on
   this feature is ongoing, so a later revision of this report should update `linux-ref` and
   re-check every row whose components have changed. At the current `linux-ref` that re-check was
   done by diffing `src/` against the previous ref: the only product changes are task 10.5's
   generative backends (both generation rows re-read above), `main.cpp` and `AppSettings` finally
   wiring the configuration surface into the shipped binary (which makes the `settings` row's
   "honoured at startup only" claim more literally true, not less), and `core::AddClipCommand` now
   registering a clip's asset in `Project.assets` (a document-integrity fix that adds no operation).
   **`src/ui/` is byte-identical to the previous ref**, so every row that cites task 11.2 or 11.3 —
   the unmounted panels and the placeholder `MainWindow` — stands unchanged, and stage 11 remains
   unbuilt.
- **2026-08-20 re-check (`.kiro/specs/usable-editor` Phase 1).** `src/ui/` is no longer
  byte-identical to the previous ref: the shell was mounted (task 11.2/11.3, already reflected in
  the `end-to-end-editor-integration` spec) and this pass closed the gap that discovery surfaced —
  the mounted shell had no clip selection, no track-creation affordance, no clip-placement
  affordance and no playhead-positioning control, so `InspectorViewModel::selectClip()`,
  `GuiToolGateway::addTrack()` and `GuiToolGateway::addClip()` were reachable in code but had no
  caller anywhere in `src/`. Four changes closed it: `TimelinePanel` now reports its tree
  selection (clip and track) to `MainWindow`, which drives the Inspector and the two
  selection-gated Edit actions; `TimelineViewModel::addTrack()` plus two menu actions call the
  existing `GuiToolGateway::addTrack()`; a new "Place at Playhead" gesture plus a new
  library-asset-selection concept on `MediaBrowserViewModel` call the existing
  `GuiToolGateway::addClip()`; and `TimelinePanel` gained a scrub slider, frame-step buttons and an
  editable timecode field, all snapping to the project's edit frame rate. This re-scored the
  `timeline`, `timeline editing`, `effects`, `layout`, `media`, `project browser and search` and
  `MCP and agent chat` rows above, each citing exactly what changed. It did **not** touch the
  `generate` row (`services::GenerativeHttpTransport` still had no real implementation at that
  ref) or add a graphical (non-tree) timeline view, ripple editing, effect removal/reorder, or any
  of the `absent` rows below `timeline editing` in the build order; those remained open exactly as
  scored, at that ref.
- **2026-08-20 re-check (`.kiro/specs/usable-editor` Phase 2, task 6).** The premise the prior
  entry's `generate`/`generation and upscaling` rows rested on — no transport is implemented, so
  every backend fails at `submit` — is now false. `services::OpenSslGenerativeHttpTransport` is a
  real client-side TLS 1.2+ HTTPS implementation over OpenSSL: it verifies the server certificate
  by default (including hostname, via `SSL_set1_host`), applies a connect timeout and a separate
  I/O timeout, maps connection failure/timeout/certificate failure onto distinct `ErrorCode`s
  (`Io`/`Timeout`/`PermissionDenied`), and refuses a plaintext `http://` endpoint before sending a
  byte. `ApplicationComposition` installs it by default whenever OpenSSL is linked, falling back to
  the pre-existing unavailable transport only when it is not. It is verified against a real local
  HTTPS server (not the closed hosted service, per Requirement 11.6): `submit`, two non-terminal
  polls, a terminal poll and `fetchResult` all round-trip correctly over it in
  `tests/services/openssl_generative_transport_test.cpp`, including the credential arriving intact
  on every one of five separate TLS connections. `generate` (tool category) moves from `absent` to
  `present`: `generation.generate` is now reachable and completes. `generation and upscaling`
  (capability area) moves from `absent` to `partial`, not `present`, because that row names three
  further upstream operations task 6 does not touch — catalog-driven model choice (PR 406), upscale
  (PR 396) and audio generation (PR 395) — all still deferred to task 7. Nothing else changed: no
  other row's Linux-side facts moved at this ref.
- **2026-08-21 re-check (`.kiro/specs/usable-editor` Phase 3, tasks 8–11).** `timeline editing`
  moves from `partial` to `present`: every operation this row's own linux-components list could
  not previously reach is now reachable. Task 8 added ripple-delete, ripple-trim and close-gap as
  selection-gated Edit actions; task 9 made effects addable, removable, reorderable and
  re-parameterisable from the Inspector; task 10 added a Project Settings surface; task 11 replaced
  `TimelinePanel`'s `QTreeView` with `ui::TimelineGraphView`, a graphical view rendering tracks as
  lanes and clips as rectangles against a time ruler, supporting click-to-seek, zoom-keeping-the-
  playhead-visible, drag-move and drag-edge-trim (both through the Tool_Surface, both refusing and
  visually reverting an invalid destination), and clip-selection indication — closing every
  criterion of Requirement 8. The row's own rationale ("No graphical timeline/effects yet") is now
  false in both halves, so the row carries no remaining gap and its priority, rationale,
  macos-framework and linux-replacement fields are all `-`, matching every other `present` row.
  `clips`, `effects` and `project settings` (tool categories) and `multicam` (both tables) already
  moved to `present`/were re-scored in tasks 8–10, each recorded separately when it happened; this
  entry covers only the one row task 11 closed. No other row's Linux-side facts moved at this ref.
- **2026-08-23 re-check (`.kiro/specs/usable-editor` Phase 4, task 12).** `texts` (tool category)
  moves from `absent` to `present`: `core::TextStyle` and `Clip::textStyle` are the text clip type
  Requirement 9.1 names; `timeline.add_text_clip`, `timeline.set_text_content` and
  `timeline.set_text_style` are the create/edit/style operations Requirement 9.2 names; and
  `gpu::Compositor`'s new `TextRasterizer` seam, installed with the Qt-based `ui::QtTextRasterizer`
  from the one Composition_Root shared by preview and export, is the renderer the row's own
  rationale said did not exist. `text and graphics` (capability area) moves from `absent` to
  `partial`, not `present`, because that row's own stated gap named a **shape layer** alongside
  text/titles, and Requirement 9 is text-only — no rectangle, line or other generic on-screen
  graphic exists on either render path — so the row's rationale is rewritten to name exactly that
  one remaining gap rather than the now-closed text half. No other row's Linux-side facts moved at
  this ref.
- **2026-08-24 re-check (`.kiro/specs/usable-editor` Phase 4, task 13).** `captions` (tool
  category) and `transcription` (tool category) both move from `absent` to `partial`, and
  `transcription and captions` (capability area) moves from `absent` to `partial`, not `present`,
  for the identical shape of reason task 12's `text and graphics` row stopped short of `present`:
  a whole half of the row's own scope works and the other half is structurally blocked by a
  dependency this tree deliberately does not bundle. `core::TrackKind::Caption` and
  `Clip::captionText` are the caption cue type Requirement 10.1 names, round-tripping through
  schema 1.3; `timeline.add_caption_cue`, `timeline.set_caption_text`,
  `timeline.retime_caption_cue` and `timeline.remove_caption_cue` are the create/edit/retime/remove
  operations Requirement 10.2 names, each one undoable edit; `gpu::Compositor`'s existing
  `TextRasterizer` seam (from task 12) now also composites caption cues, burning them into every
  export, and the new `services::CaptionExport` writes the identical cues as an SRT sidecar file
  next to the video — together the two halves of Requirement 10.3. `services::TranscriptionService`
  is now genuinely constructed by the Composition_Root (Requirement 10.4) and reachable through the
  new `timeline.transcribe_to_captions` tool, but the service is bound to
  `UnavailableTranscriptionBackend`, the only backend this tree bundles, which always reports
  `Unsupported` by name (Requirement 10.5) — hand-authored caption editing through the other four
  tools is unaffected either way, which is exactly what keeps this at `partial` rather than
  `absent`: the mechanism is real and wired, not merely declared, but no recognizer can be
  configured to make it produce a cue yet. No other row's Linux-side facts moved at this ref.
- **2026-08-24 re-check (`.kiro/specs/usable-editor` Phase 4, task 14).** `capture frame` (tool
  category) moves from `absent` to `present`, the first row this document moves all the way to
  `present` since `texts` in task 12: `services::captureFrame()` renders any given timeline
  position through the SAME live `gpu::Compositor` instance the preview surface renders through
  (not a second, separately-behaving path), hands the pixels to `ui::QtImageEncoder`, and
  `timeline.capture_frame` publishes this on the Tool_Surface; the Export menu's new "Capture
  Frame…" action drives it from the current playhead. Because task 14 (unlike tasks 8-13) carries
  no numbered Requirement of its own, this row's own two tasks.md subtasks — the operation and its
  test, both delivered in full — are what "present" is scored against here. No other row's
  Linux-side facts moved at this ref.
- **2026-08-31 re-check (`.kiro/specs/usable-editor` Phase 4 task 15, Phase 5 task 16).** A full
  re-read of this document against the current tree (Requirement 14.1-14.3): no row currently
  states the shell is a placeholder or that any panel is unmounted — the one surviving mention of
  either phrase is the 2026-08-20 Phase-1 entry above, itself a historical record of a PAST state
  the very next entry describes closing, not a claim about the present tree. `organize` (tool
  category) moved from `absent` to `partial` and `project browser and search` (capability area)
  had its rationale rewritten to name what is now present, both already recorded when task 15
  landed: `core::MediaAssetRef::tags` and `media.set_tags` let an asset carry free-form labels
  round-tripping through save/open, and a name/path/tag filter narrows the Media_Browser's library
  list. Re-reading every other row against the current tree surfaced one further stale rationale
  this pass corrects: `timeline` (tool category) said "no marker or zoom tool exists yet", but
  task 11's `ui::TimelineGraphView` (Phase 3) already added Ctrl+wheel zoom that keeps the playhead
  visible — the row stays `partial` (no marker tool exists regardless) with its rationale rewritten
  to name only the gap that is actually still open. Task 16 (installable distribution, Requirement
  13) added no product capability any of the 34 entries measures — it packages the existing
  binary, so no row's status or rationale needed a change for it. No other row's Linux-side facts
  moved at this ref.

- **2026-09-02 re-check (`.kiro/specs/monitoring-and-grading`, tasks 1-7).** Three rows changed.
  `audio scrub and metering` (capability area) moves `absent` to `present`: the three components
  its rationale said did not exist all do now and are wired into the shell - `media::measureLevels`
  behind `ui::AudioMeterWidget` in the transport bar, `media::PeakEnvelopeService` drawing clip
  waveforms in `ui::TimelineGraphView`, and `ui::ScrubAudioController` driving the audio engine
  from a ruler drag. `color` (tool category) and `color and effects` (capability area) both stay
  `partial` but drop from `should` to `later`, because the specific gaps each rationale named are
  now mostly closed: per-channel lift/gamma/gain, tone curves via `core::ToneCurve` and 3D LUTs via
  `gpu::CubeLut` all render on both the GPU and software paths, `timeline.edit_curve_point` and
  `timeline.set_effect_resource` make both reachable from the Tool_Surface, and a histogram,
  waveform monitor and vectorscope sit beside the Preview computed from the same
  `gpu::Compositor` output it displays. What remains in both rows is a colour-wheel control,
  secondary/qualifier grading and denoise - real gaps, but no longer ones that stop a grade being
  shaped or judged, which is what `should` was recording.

  Nothing else was re-read, so no other row's status or rationale changed. The build-order
  projection and its counts were recomputed from the tables rather than edited: 34 entries, now
  12 `present`, 15 `partial`, 7 `absent`, with 22 in the list (1 `must`, 9 `should`, 12 `later`).
  Three mutation anchors in `tests/docs/report_parser_test.cpp` embedded build-order item
  *numbers*, which this re-score renumbered; they are now computed from the document by name, so
  the next re-score does not break them.

- **2026-09-14 re-check (denoise, colour wheels and secondary grading).** Three rows changed, and
  all three are the rows the README named as the largest remaining gaps.

  `denoise` (tool category) moves from `absent` to `present`, the first row to move all the way
  from `absent` since `capture frame`. It is a real effect rather than a renamed blur:
  `core::EffectType::Denoise` renders through `gpu::applyDenoise` on the software path and
  `gpu::EffectKernel::Denoise` on the GPU path as a BILATERAL average, weighting each neighbour by
  a Gaussian of its Rec.601 luma distance from the centre pixel, so flat noise averages away while
  edges keep their contrast. It is reachable through `timeline.add_effect` with `type: "denoise"`
  and tuned through `timeline.set_effect_parameter` (`strength`, `radius`), and the Inspector names
  it. The distinction from blur is asserted, not asserted-to: `DenoisePreservesAHardEdgeThatBlur
  Destroys` filters the same step edge both ways and requires denoise to retain more of it.

  `color` (tool category) moves from `partial` to `present`: the two gaps its own rationale named
  are both closed. Secondary grading is `core::EffectType::SecondaryGrade` — the identical
  gain/lift/gamma/saturation correction ColorGrade applies, multiplied by an HSL qualifier
  (`core::qualifierMask`: a hue arc, a saturation band, a luma band and a `softness` that feathers
  all three), evaluated on the UNGRADED pixel so a correction cannot widen its own selection. The
  colour wheels are `core::colorWheelOffsets`, three polar controls whose per-channel offsets sum
  to zero — a colour balance rather than a second brightness — folded into the nine lift/gamma/gain
  values by `core::colorGradeValues`, which is why no shader changed to add them and why the two
  render paths cannot disagree about them. Both are reachable through the existing effect tools and
  both appear in the Inspector; there is no draggable wheel *widget*, so the wheel is exposed as
  its two coordinates rather than as a disc, which `docs/TOOLS.md` states plainly.

  `color and effects` (capability area) moves from `partial` to `present` for the same two reasons,
  its rationale having named exactly `denoise` and a colour wheel.

  Two properties hold the new code to the old: a secondary grade whose qualifier selects everything
  must produce BYTE-IDENTICAL pixels to the primary grade with the same correction, and a wheel at
  amount 0 must resolve bit-for-bit to what the project resolved to before wheels existed — so no
  saved project's appearance moved. The suite went from 1852 to 1887 cases, all passing.

  Nothing else was re-read, so no other row's status or rationale changed. The build-order
  projection and its counts were recomputed from the tables rather than edited: 34 entries, now
  16 `present`, 12 `partial`, 6 `absent`, with 18 in the list (1 `must`, 9 `should`, 8 `later`).

- **2026-09-14 re-check (timeline markers).** `timeline` (tool category) moves from `partial` to
  `present`: the row's own rationale named a single remaining gap, "no marker tool exists", and
  that gap is closed. `core::Marker` is a stable id, an absolute timeline position and a label —
  deliberately NOT a track or clip property, so a marker survives clips being moved, trimmed or
  deleted around it, the same way a marker in every other NLE does. `core::AddMarkerCommand` and
  `core::RemoveMarkerCommand` follow `AddTrackCommand`/`RemoveTrackCommand`'s own apply/revert
  contract exactly, so a marker edit is atomic and undoable through the identical path every other
  edit uses. `timeline.add_marker` and `timeline.remove_marker` publish this on the Tool_Surface;
  a marker is not a third tool but a field: `timeline.read`'s existing result now reports
  `markers`, the same way it already reports `tracks` and `assets`.

  Persisted at schema 1.9, following the additive-and-ignorable pattern `MediaAssetRef::tags`
  established at 1.4 rather than the reject-on-unknown-kind pattern a new track or effect kind
  follows: a project carrying no `"markers"` key at all (every 1.0-1.8 document) reads with an
  empty list, and an older reader that does not recognise the key simply ignores it, because
  dropping a marker loses an annotation rather than changing how anything renders or plays.

  Nothing else was re-read, so no other row's status or rationale changed. The build-order
  projection and its counts were recomputed from the tables rather than edited: 34 entries, now
  17 `present`, 11 `partial`, 6 `absent`, with 17 in the list (1 `must`, 8 `should`, 8 `later`).
