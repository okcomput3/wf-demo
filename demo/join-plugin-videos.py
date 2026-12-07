#!/usr/bin/env python3
"""Join Demo recordings in the current directory, one MP4 per plugin."""
import argparse
import datetime
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


def probe(path):
    result = subprocess.run(
        ["ffprobe", "-v", "error", "-show_streams", "-show_format", "-of", "json", str(path)],
        check=True, capture_output=True, text=True,
    )
    info = json.loads(result.stdout)
    video = next(s for s in info["streams"] if s["codec_type"] == "video")
    if float(info["format"].get("duration", 0)) <= 0:
        raise ValueError(f"Empty recording: {path.name}")
    return info, video


def run(command):
    subprocess.run(command, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("plugins", nargs="*", default=["pixdecor", "pixpanel"],
                        help="Plugin names (default: pixdecor pixpanel)")
    parser.add_argument("--folder", type=Path, default=Path.cwd(),
                        help="Recordings folder (default: current folder)")
    args = parser.parse_args()
    for tool in ("ffmpeg", "ffprobe"):
        if not shutil.which(tool):
            parser.error(f"{tool} is required.")
    folder = args.folder.resolve()
    if not folder.is_dir():
        parser.error(f"Folder does not exist: {folder}")
    for plugin in args.plugins:
        if not re.fullmatch(r"[A-Za-z0-9_-]+", plugin):
            parser.error(f"Invalid plugin name: {plugin}")

    groups = {plugin: [] for plugin in args.plugins}
    for path in folder.iterdir():
        match = re.fullmatch(r"(\d+)-(.+)\.(mkv|mp4|webm)", path.name, re.I)
        if not path.is_file() or not match:
            continue
        metadata_path = path.with_suffix(".json")
        metadata = json.loads(metadata_path.read_text()) if metadata_path.exists() else {}
        plugin = metadata.get("plugin")
        if not plugin:
            plugin = next((p for p in groups if match[2].startswith(p + "-")), None)
        if plugin not in groups:
            continue
        status_file = path.with_suffix(".status")
        status = status_file.read_text().strip() if status_file.exists() else metadata.get("status")
        if status and status != "complete":
            raise ValueError(f"{path.name} has status '{status}'. Finish recording before joining.")
        # Demo records an explicit start time. The numeric prefix breaks ties.
        # Older recordings without metadata retain their Demo sequence order.
        started = metadata.get("started")
        timestamp = datetime.datetime.fromisoformat(started).timestamp() if started else None
        groups[plugin].append((path, int(match[1]), timestamp))

    if not any(groups.values()):
        parser.error("No matching Demo recordings found in this folder.")
    for plugin, recordings in groups.items():
        if not recordings:
            print(f"{plugin}: no recordings found.")
            continue
        if all(item[2] is not None for item in recordings):
            recordings.sort(key=lambda item: (item[2], item[1], item[0].name))
        else:
            recordings.sort(key=lambda item: (item[1], item[0].name))
        destination = folder / f"{plugin}-combined.mp4"
        suffix = 2
        while destination.exists():
            destination = folder / f"{plugin}-combined-{suffix}.mp4"
            suffix += 1
        print(f"Joining {len(recordings)} {plugin} segments into {destination.name}", flush=True)
        for path, _, _ in recordings:
            print(f"  {path.name}", flush=True)
        details = [probe(item[0]) for item in recordings]
        fields = ("codec_name", "width", "height", "pix_fmt", "time_base", "r_frame_rate", "profile")
        signatures = [tuple(v.get(key) for key in fields) for _, v in details]
        has_audio = any(any(s["codec_type"] == "audio" for s in info["streams"]) for info, _ in details)
        copy_video = len(set(signatures)) == 1 and details[0][1]["codec_name"] == "h264" and not has_audio
        with tempfile.TemporaryDirectory(prefix=".join-plugin-", dir=folder) as temp:
            temp = Path(temp)
            inputs = []
            width = max(v["width"] for _, v in details)
            height = max(v["height"] for _, v in details)
            width += width % 2
            height += height % 2
            for index, ((path, _, _), (info, _)) in enumerate(zip(recordings, details)):
                target = temp / f"segment-{index:06d}.mkv"
                if copy_video:
                    target.symlink_to(path)
                else:
                    command = ["ffmpeg", "-hide_banner", "-loglevel", "error", "-nostdin", "-i", str(path)]
                    audio = any(s["codec_type"] == "audio" for s in info["streams"])
                    if has_audio and not audio:
                        command += ["-f", "lavfi", "-i", "anullsrc=r=48000:cl=stereo"]
                    command += ["-map", "0:v:0", "-vf",
                                f"scale={width}:{height}:force_original_aspect_ratio=decrease,"
                                f"pad={width}:{height}:(ow-iw)/2:(oh-ih)/2,setsar=1,fps=30",
                                "-c:v", "libx264", "-preset", "fast", "-crf", "18", "-pix_fmt", "yuv420p"]
                    if has_audio:
                        command += ["-map", "0:a:0" if audio else "1:a:0",
                                    "-c:a", "aac", "-ar", "48000", "-ac", "2", "-shortest"]
                    command += [str(target)]
                    run(command)
                inputs.append(target.name)
            manifest = temp / "segments.txt"
            manifest.write_text("".join(f"file '{name}'\n" for name in inputs))
            result = temp / "combined.mp4"
            run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-nostdin",
                 "-f", "concat", "-safe", "0", "-i", str(manifest),
                 "-map", "0:v:0", "-map", "0:a?", "-c", "copy",
                 "-movflags", "+faststart", str(result)])
            probe(result)
            # Exclusive creation prevents another invocation overwriting a finished video.
            os.link(result, destination)
        print(f"Saved {destination}", flush=True)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, subprocess.CalledProcessError, StopIteration) as error:
        raise SystemExit(f"Could not join videos: {error}")
