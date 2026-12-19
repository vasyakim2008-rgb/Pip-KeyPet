#!/usr/bin/env python3
"""Publish the exact ESP-IDF flash segments, never a stale or merged image."""
import hashlib
import json
import os
import re
import shutil
import sys
from pathlib import Path

BOARD = "Waveshare ESP32-S3-Touch-AMOLED-1.75C"
# The limits are the start of the next reserved region in firmware/partitions.csv.
LIMITS = {0x0: 0x8000, 0x8000: 0x9000, 0xF000: 0x11000,
          0x11000: 0x12000, 0x20000: 0x420000}
REQUIRED = {0x0, 0x8000, 0xF000, 0x20000}


def package(build, out):
    build = build.resolve()
    out = out.resolve()
    args = json.loads((build / "flasher_args.json").read_text())
    if args.get("extra_esptool_args", {}).get("chip") != "esp32s3":
        raise ValueError("Expected ESP32-S3 build")
    parts = []
    offsets = set()
    for raw, name in sorted(args["flash_files"].items(), key=lambda item: int(item[0], 0)):
        offset = int(raw, 0)
        if offset not in LIMITS or offset in offsets:
            raise ValueError(f"Unexpected or duplicate flash offset {raw}")
        source = (build / name).resolve()
        if not source.is_relative_to(build):
            raise ValueError("Flash file outside build directory")
        data = source.read_bytes()
        if not data or offset + len(data) > LIMITS[offset]:
            raise ValueError(f"Invalid segment length at {raw}")
        if offset in (0, 0x20000) and data[0] != 0xE9:
            raise ValueError(f"Invalid ESP image at {raw}")
        filename = f"pip-{offset:06x}.bin"
        parts.append({"address": offset, "file": filename, "size": len(data),
                      "sha256": hashlib.sha256(data).hexdigest(), "_source": source})
        offsets.add(offset)
    if not REQUIRED.issubset(offsets):
        raise ValueError("Missing bootloader, partition table, OTA data or application")
    version = re.search(r'PROJECT_VER\s+"([^"]+)"',
                        Path("firmware/CMakeLists.txt").read_text()).group(1)
    out.mkdir(parents=True, exist_ok=True)
    for part in parts:
        shutil.copyfile(part.pop("_source"), out / part["file"])
    manifest = {"schema": 1, "board": BOARD, "chip": "ESP32-S3",
                "version": version, "channel": "experimental",
                "commit": os.environ.get("GITHUB_SHA", "local"),
                "parts": parts}
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"Packaged {len(parts)} flash segments, {sum(p['size'] for p in parts)} bytes")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: package_web_firmware.py BUILD_DIR OUTPUT_DIR")
    package(Path(sys.argv[1]), Path(sys.argv[2]))
