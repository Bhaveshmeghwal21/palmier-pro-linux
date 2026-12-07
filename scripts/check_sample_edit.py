# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify the README's sample edit against the installed editor in package CI."""

import base64
import json
import random
import subprocess
import sys
from pathlib import Path
from urllib.request import Request, urlopen

TRACK_WIDTH = 320
TRACK_HEIGHT = 240
TRACK_CORNERS = [(60, 50), (260, 50), (260, 190), (60, 190)]


def make_tracking_frames(output: Path) -> None:
    """Create a short test plate with textured features that move by a known amount."""
    output.mkdir(parents=True, exist_ok=True)
    rng = random.Random(73)
    patches = [
        (x, y, [rng.randint(48, 224) for _ in range(81)])
        for y in (68, 120, 173)
        for x in (85, 160, 235)
    ]
    header = f"P5\n{TRACK_WIDTH} {TRACK_HEIGHT}\n255\n".encode()
    for frame in range(3):
        pixels = bytearray([32]) * (TRACK_WIDTH * TRACK_HEIGHT)
        for x, y, patch in patches:
            for row in range(9):
                start = (y - 4 + 2 * frame + row) * TRACK_WIDTH + x - 4 + 4 * frame
                pixels[start : start + 9] = bytes(patch[row * 9 : row * 9 + 9])
        (output / f"frame-{frame}.pgm").write_bytes(header + pixels)


def post(method, params=None, session=None):
    headers = {"Content-Type": "application/json"}
    if session is not None:
        headers["Mcp-Session-Id"] = session
        headers["MCP-Protocol-Version"] = "2025-06-18"
    message = {"jsonrpc": "2.0", "method": method}
    if method != "notifications/initialized":
        message["id"] = method
    if params is not None:
        message["params"] = params
    request = Request(
        "http://127.0.0.1:19899/mcp",
        data=json.dumps(message).encode(),
        headers=headers,
    )
    with urlopen(request, timeout=15) as response:
        body = response.read()
        payload = json.loads(body) if body else {}
        if "error" in payload:
            raise RuntimeError(f"{method} failed: {payload['error']}")
        return payload.get("result"), response.headers.get("Mcp-Session-Id")


def check_sample_edit(path: Path) -> None:
    _, session = post(
        "initialize",
        {
            "protocolVersion": "2025-06-18",
            "capabilities": {},
            "clientInfo": {"name": "sample-check", "version": "1"},
        },
    )
    if session is None:
        raise RuntimeError("MCP initialize returned no session ID")
    post("notifications/initialized", session=session)

    def tool(tool_name, **arguments):
        result, _ = post("tools/call", {"name": tool_name, "arguments": arguments}, session)
        if result["isError"]:
            raise RuntimeError(f"{tool_name} failed: {result['content']}")
        return result["structuredContent"]

    second = 1_000_000_000
    sample_path = path.resolve(strict=True)
    tool("project.create", name="First Cut", width=960, height=540, fps=30)
    asset = tool("media.import", path=str(sample_path))
    if not asset["hasVideo"] or asset["durationMs"] != 8000:
        raise RuntimeError(f"Expected an eight-second video: {asset}")
    track = tool("timeline.add_track", kind="video")
    clip = tool(
        "timeline.add_clip",
        trackId=track["trackId"],
        assetId=asset["assetId"],
        sourcePath=asset["sourcePath"],
        timelineStartNs=0,
        sourceInNs=2 * second,
        sourceOutNs=6 * second,
    )
    revision = tool("timeline.read")["revision"]
    batch = tool(
        "edit.apply_batch",
        expectedRevision=revision,
        edits=[
            {
                "name": "timeline.set_clip_properties",
                "arguments": {"clipId": clip["clipId"], fade: second // 2},
            }
            for fade in ("fadeInNs", "fadeOutNs")
        ],
    )
    if batch["revision"] != revision + 1:
        raise RuntimeError("Both fades must commit together at one new project revision")
    timeline = tool("timeline.read")
    clips = [item for track in timeline["tracks"] for item in track["clips"]]
    if (
        len(clips) != 1
        or clips[0]["id"] != clip["clipId"]
        or clips[0]["timelineStartNs"] != 0
        or clips[0]["sourceInNs"] != 2 * second
        or clips[0]["sourceOutNs"] != 6 * second
        or clips[0]["fadeInNs"] != second // 2
        or clips[0]["fadeOutNs"] != second // 2
        or timeline["durationNs"] != 4 * second
    ):
        raise RuntimeError(f"Expected one four-second clip at timeline zero: {timeline}")
    tool(
        "timeline.capture_frame",
        outputPath=str(sample_path.with_name("palmier-sample-frame.png")),
        positionNs=second,
    )
    positions = [second, 2 * second]
    sheet, _ = post(
        "tools/call",
        {"name": "timeline.capture_contact_sheet", "arguments": {"positionsNs": positions}},
        session,
    )
    if sheet["isError"]:
        raise RuntimeError(f"Contact sheet failed: {sheet['content']}")
    images = [entry for entry in sheet["content"] if entry["type"] == "image"]
    tiles = sheet["structuredContent"]["tiles"]
    if len(images) != 1 or [tile["positionNs"] for tile in tiles] != positions:
        raise RuntimeError("Expected one contact-sheet image with both requested timestamps")
    png = base64.b64decode(images[0]["data"], validate=True)
    if images[0]["mimeType"] != "image/png" or not png.startswith(b"\x89PNG\r\n\x1a\n"):
        raise RuntimeError("MCP contact sheet did not contain a PNG")
    sample_path.with_name("palmier-sample-contact-sheet.png").write_bytes(png)
    print("Sample edit passed: trimmed, batched both fades, and captured two previews.")

    mask = tool(
        "timeline.add_effect",
        clipId=clip["clipId"],
        type="shape_mask",
        parameters={"width": 0.5, "height": 0.5, "feather": 0.04},
    )
    points = [
        {"timeNs": 3 * second, "value": 0.0, "interpolation": "hold"},
        {"timeNs": 4 * second, "value": 1.0, "interpolation": "linear"},
    ]
    tool(
        "timeline.set_effect_parameter_keyframes",
        clipId=clip["clipId"],
        effectId=mask["effectId"],
        parameter="mix",
        timeDomain="source",
        keyframes=points,
    )
    effects = tool("timeline.read")["tracks"][0]["clips"][0]["effects"]
    if (
        not effects
        or effects[0]["parameterKeyframes"]["mix"] != points
        or effects[0]["parameterKeyframeDomains"]["mix"] != "source"
    ):
        raise RuntimeError("MCP did not return the editable mask animation")

    def corner_intensity(position_ns):
        output_path = sample_path.with_name("palmier-mask-frame.png")
        tool("timeline.capture_frame", outputPath=str(output_path), positionNs=position_ns)
        return float(
            subprocess.check_output(
                [
                    "convert",
                    str(output_path),
                    "-crop",
                    "100x100+0+0",
                    "+repage",
                    "-format",
                    "%[fx:mean]",
                    "info:",
                ],
                text=True,
            )
        )

    if corner_intensity(second) < 0.04 or corner_intensity(2 * second) > 0.01:
        raise RuntimeError("Animated shape mask should hide the frame corner at the second point")
    print("Effect edit passed: created, read back, and rendered the source-timed mask.")
    check_planar_edit(tool, sample_path.with_name("palmier-tracking-fixture.mp4"))


def check_planar_edit(tool, path: Path) -> None:
    tool("project.create", name="Track and Pin", width=TRACK_WIDTH, height=TRACK_HEIGHT, fps=2)
    asset = tool("media.import", path=str(path.resolve(strict=True)))
    clip_args = {
        "assetId": asset["assetId"],
        "sourcePath": asset["sourcePath"],
        "timelineStartNs": 0,
        "sourceInNs": 0,
        "sourceOutNs": 1_500_000_000,
    }
    plate = tool("timeline.add_track", kind="video")["trackId"]
    tool("timeline.add_clip", trackId=plate, **clip_args)
    overlay = tool("timeline.add_track", kind="video")["trackId"]
    tool("timeline.set_track_muted", trackId=overlay, muted=True)
    clip = tool("timeline.add_clip", trackId=overlay, **clip_args)["clipId"]
    pin = tool("timeline.add_effect", clipId=clip, type="corner_pin")["effectId"]
    positions = [0, 500_000_000, 1_000_000_000]
    tracked = tool(
        "timeline.track_planar",
        positionsNs=positions,
        corners=[{"x": x, "y": y} for x, y in TRACK_CORNERS],
        patchRadius=4,
        searchRadius=8,
    )
    samples = tracked["samples"]
    if [sample["positionNs"] for sample in samples] != positions:
        raise RuntimeError(f"Expected the three requested planar samples: {tracked}")
    for frame, sample in enumerate(samples):
        if sample["lost"] or len(sample["corners"]) != 4:
            raise RuntimeError(f"Planar fixture was lost: {tracked}")
        for actual, (x, y) in zip(sample["corners"], TRACK_CORNERS, strict=True):
            if abs(actual["x"] - x - 4 * frame) > 1.5 or abs(actual["y"] - y - 2 * frame) > 1.5:
                raise RuntimeError(f"Incorrect planar motion at frame {frame}: {actual}")

    edits = []
    for index, corner in enumerate(("topLeft", "topRight", "bottomRight", "bottomLeft")):
        for axis, extent in (("x", tracked["width"]), ("y", tracked["height"])):
            points = [
                {
                    "timeNs": sample["positionNs"],
                    "value": (sample["corners"][index][axis] + 0.5) / extent,
                }
                for sample in samples
            ]
            edits.append(
                {
                    "name": "timeline.set_effect_parameter_keyframes",
                    "arguments": {
                        "clipId": clip,
                        "effectId": pin,
                        "timeDomain": "clip",
                        "parameter": corner + axis.upper(),
                        "keyframes": points,
                    },
                }
            )
    edits.append(
        {"name": "timeline.set_track_muted", "arguments": {"trackId": overlay, "muted": False}}
    )
    applied = tool("edit.apply_batch", expectedRevision=tracked["revision"], edits=edits)
    if applied["revision"] != tracked["revision"] + 1:
        raise RuntimeError("Expected a single new revision for all eight corner coordinates")
    overlay_state = next(
        track for track in tool("timeline.read")["tracks"] if track["id"] == overlay
    )
    pin_state = next(
        effect for effect in overlay_state["clips"][0]["effects"] if effect["id"] == pin
    )
    for edit in edits[:-1]:
        parameter = edit["arguments"]["parameter"]
        points = pin_state["parameterKeyframes"][parameter]
        if pin_state["parameterKeyframeDomains"][parameter] != "clip" or len(points) != len(
            samples
        ):
            raise RuntimeError(f"Expected an editable clip-time track for {parameter}")
    tool(
        "timeline.capture_frame",
        positionNs=positions[-1],
        outputPath=str(path.with_name("palmier-planar-frame.png")),
    )
    print("Planar edit passed: tracked the moving surface and applied eight editable pin tracks.")


if __name__ == "__main__":
    if sys.argv[1] == "--make-tracking-frames":
        make_tracking_frames(Path(sys.argv[2]))
    else:
        check_sample_edit(Path(sys.argv[1]))
