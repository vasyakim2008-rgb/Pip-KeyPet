#!/usr/bin/env python3
"""Publish the exact ESP-IDF flash segments, never a stale or merged image."""
import hashlib
import json
import os
import re
import shutil
import sys
import struct
from pathlib import Path

BOARD = "Waveshare ESP32-S3-Touch-AMOLED-1.75C"
# The limits are the start of the next reserved region in firmware/partitions.csv.
LIMITS = {0x0: 0x8000, 0x8000: 0x9000, 0xF000: 0x11000,
          0x11000: 0x12000, 0x20000: 0x420000}
REQUIRED = {0x0, 0x8000, 0xF000, 0x20000}
PROVISION = {"address": 0x12000, "size": 0x1000, "type": 1,
             "subtype": 0x40, "label": "pipcfg", "format": "pipkey-v1"}


AI_PROVISION = {**PROVISION, "address": 0x13000, "label": "pipllm"}

def verify_provision_partition(data, slot=PROVISION):
    """Check the compiled binary table, rather than trusting the CSV."""
    found = False
    address, sector = slot["address"], slot["size"]
    for i in range(0, len(data) - 31, 32):
        magic, kind, subtype, offset, size, label, flags = struct.unpack_from("<HBBII16sI", data, i)
        if magic in (0xFFFF, 0xEBEB):
            break
        if magic != 0x50AA:
            raise ValueError("Invalid partition table")
        name = label.split(b"\0", 1)[0]
        if name == slot["label"].encode():
            if found or (kind, subtype, offset, size, flags) != (slot["type"], slot["subtype"], address, sector, 0):
                raise ValueError("Unexpected provisioning partition")
            found = True
        elif offset < address + sector and offset + size > address:
            raise ValueError("Provision sector overlaps an existing partition")
    if not found:
        raise ValueError("Provisioning partition missing")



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
        if offset == 0x8000:
            verify_provision_partition(data)
            verify_provision_partition(data, AI_PROVISION)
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
                "parts": parts, "provision": PROVISION, "ai_provision": AI_PROVISION}
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"Packaged {len(parts)} flash segments, {sum(p['size'] for p in parts)} bytes")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: package_web_firmware.py BUILD_DIR OUTPUT_DIR")
    package(Path(sys.argv[1]), Path(sys.argv[2]))
