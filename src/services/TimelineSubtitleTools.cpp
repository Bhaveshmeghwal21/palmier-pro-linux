// SPDX-License-Identifier: GPL-3.0-or-later

#include "services/ToolRegistryInternal.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <string_view>

namespace palmier::services::detail {
namespace {

constexpr std::int64_t kNsPerMs = 1'000'000;
constexpr std::int64_t kMaximumMs = std::numeric_limits<std::int64_t>::max() / kNsPerMs;
constexpr std::size_t kMaximumCues = 512;

struct SubtitleCue {
    std::int64_t startMs;
    std::int64_t endMs;
    std::string text;
};

std::string_view trim(std::string_view value) {
    const auto start = value.find_first_not_of(" \t");
    if (start == std::string_view::npos) return {};
    return value.substr(start, value.find_last_not_of(" \t") - start + 1);
}

std::string_view firstWord(std::string_view value) {
    return value.substr(0, value.find_first_of(" \t"));
}

std::optional<std::int64_t> digits(std::string_view token) {
    if (token.empty() || token.find_first_not_of("0123456789") != std::string_view::npos) {
        return std::nullopt;
    }
    std::int64_t value = 0;
    const auto result = std::from_chars(token.data(), token.data() + token.size(), value);
    if (result.ec != std::errc{}) return std::nullopt;
    return value;
}

std::optional<std::int64_t> timestamp(std::string_view token, bool webvtt) {
    const auto decimal = token.find(webvtt ? '.' : ',');
    if (decimal == std::string_view::npos || token.size() - decimal != 4) return std::nullopt;
    const auto millis = digits(token.substr(decimal + 1));
    const auto clock = token.substr(0, decimal);
    const auto secondsColon = clock.rfind(':');
    if (secondsColon == std::string_view::npos || clock.size() - secondsColon != 3) {
        return std::nullopt;
    }
    const auto seconds = digits(clock.substr(secondsColon + 1));
    const auto prefix = clock.substr(0, secondsColon);
    const auto minutesColon = prefix.find(':');
    const auto minuteToken =
        minutesColon == std::string_view::npos ? prefix : prefix.substr(minutesColon + 1);
    const auto minutes = digits(minuteToken);
    if (!millis || !seconds || *seconds >= 60 || !minutes || *minutes >= 60 ||
        minuteToken.size() != 2) {
        return std::nullopt;
    }

    std::int64_t hours = 0;
    if (minutesColon != std::string_view::npos) {
        const auto parsedHours = digits(prefix.substr(0, minutesColon));
        if (!parsedHours || minutesColon < 2 || *parsedHours > kMaximumMs / 3'600'000) {
            return std::nullopt;
        }
        hours = *parsedHours;
    } else if (!webvtt) {
        return std::nullopt;
    }
    const std::int64_t result = ((hours * 60 + *minutes) * 60 + *seconds) * 1000 + *millis;
    return result <= kMaximumMs ? std::optional{result} : std::nullopt;
}

std::vector<std::string_view> splitLines(std::string_view content) {
    if (content.starts_with("\xEF\xBB\xBF")) content.remove_prefix(3);
    std::vector<std::string_view> lines;
    while (!content.empty()) {
        const auto end = content.find_first_of("\r\n");
        lines.push_back(content.substr(0, end));
        if (end == std::string_view::npos) break;
        const bool crlf = content.substr(end).starts_with("\r\n");
        content.remove_prefix(end + (crlf ? 2 : 1));
    }
    return lines;
}

Result<std::vector<SubtitleCue>> parseSubtitles(std::string_view content, bool webvtt) {
    const auto lines = splitLines(content);
    std::size_t cursor = 0;
    if (webvtt) {
        if (lines.empty() || firstWord(lines.front()) != "WEBVTT") {
            return invalidArgument("subtitle document: expected a WEBVTT header");
        }
        while (cursor < lines.size() && !trim(lines[cursor]).empty()) ++cursor;
    }

    std::vector<SubtitleCue> cues;
    while (cursor < lines.size()) {
        if (trim(lines[cursor]).empty()) {
            ++cursor;
            continue;
        }
        const std::size_t first = cursor;
        while (cursor < lines.size() && !trim(lines[cursor]).empty()) ++cursor;
        const auto blockType = firstWord(trim(lines[first]));
        std::size_t timingLine = first;
        if (lines[timingLine].find("-->") == std::string_view::npos) ++timingLine;
        const bool timedCue =
            timingLine < cursor && lines[timingLine].find("-->") != std::string_view::npos;
        if (webvtt && (blockType == "NOTE" ||
                       (!timedCue && (blockType == "STYLE" || blockType == "REGION")))) {
            continue;
        }
        const auto cueError = [first](std::string detail) {
            return invalidArgument("subtitle document at line " + std::to_string(first + 1) + ": " +
                                   detail);
        };
        if (timingLine + 1 >= cursor) return cueError("expected cue timing and text");

        const auto timing = lines[timingLine];
        const auto arrow = timing.find("-->");
        if (arrow == std::string_view::npos) return cueError("missing --> between timestamps");
        const auto start = timestamp(trim(timing.substr(0, arrow)), webvtt);
        const auto end = timestamp(firstWord(trim(timing.substr(arrow + 3))), webvtt);
        if (!start || !end || *end <= *start) return cueError("invalid cue timestamps");
        if (cues.size() == kMaximumCues) {
            return outOfRange("import at most 512 subtitle cues per call");
        }

        std::string text{lines[timingLine + 1]};
        for (std::size_t line = timingLine + 2; line < cursor; ++line) {
            text.push_back('\n');
            text.append(lines[line]);
        }
        cues.push_back({*start, *end, std::move(text)});
    }
    if (cues.empty()) return invalidArgument("subtitle document: no cues found");
    return cues;
}

}  // namespace

Tool makeImportCaptionsTool(ProjectSession* session) {
    Tool tool;
    tool.name = kImportCaptions;
    tool.description = "Import SRT or WebVTT cue text onto a caption track as one undoable edit.";
    tool.schema.arg(uuidArg("trackId", true, "UUID of the destination caption track."))
        .arg(ArgSpec{.name = "format",
                     .kind = JsonKind::String,
                     .required = true,
                     .description = "The subtitle document format.",
                     .enumValues = {"srt", "webvtt"}})
        .arg(ArgSpec{.name = "content",
                     .kind = JsonKind::String,
                     .required = true,
                     .description = "UTF-8 text of the subtitle document (up to 512 cues).",
                     .minLength = 1,
                     .maxLength = 128 * 1024})
        .arg(intArg("offsetNs", false, "Amount to shift imported cues on the timeline.", 0));

    tool.handler = [session, schema = tool.schema](const Json& input) -> Result<Json> {
        if (!session) return noProjectOpen(kImportCaptions);
        if (auto valid = schema.validate(input); valid.isError()) return std::move(valid).error();
        const Uuid track = *Uuid::parse(input.stringOr("trackId"));
        const auto& content = input.find("content")->asString();
        auto cues = parseSubtitles(content, input.stringOr("format") == "webvtt");
        if (cues.isError()) return std::move(cues).error();
        const auto count = static_cast<std::int64_t>(cues.value().size());
        const auto offset = input.intOr("offsetNs");
        TimelineEngine& engine = session->engine();
        const Project project = engine.snapshot();
        const auto destination = std::ranges::find(project.tracks, track, &Track::id);
        if (destination == project.tracks.end()) return notFound("caption track not found");
        if (destination->kind != TrackKind::Caption || destination->locked) {
            return failedPrecondition("the destination must be an unlocked caption track");
        }

        Json clipIds = Json::array();
        const auto inserted = engine.applyBatch([&]() -> Result<void> {
            for (SubtitleCue& cue : cues.value()) {
                if (cue.endMs * kNsPerMs > std::numeric_limits<std::int64_t>::max() - offset) {
                    return outOfRange("imported caption ends beyond the timeline time limit");
                }
                Clip clip;
                clip.id = Uuid::generateV4();
                clip.timelineStart = Duration::fromNanoseconds(cue.startMs * kNsPerMs + offset);
                clip.sourceOut = Duration::fromMilliseconds(cue.endMs - cue.startMs);
                clip.captionText = std::move(cue.text);
                clipIds.push_back(clip.id.toString());
                const auto applied =
                    engine.apply(std::make_unique<AddClipCommand>(track, std::move(clip)));
                if (applied.isError()) return applied.error();
            }
            return ok();
        });
        if (inserted.isError()) return inserted.error();
        Json result = Json::object();
        result.set("count", count);
        result.set("clipIds", std::move(clipIds));
        return result;
    };
    return tool;
}

}  // namespace palmier::services::detail
