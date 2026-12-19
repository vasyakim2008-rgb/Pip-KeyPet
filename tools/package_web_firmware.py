#!/usr/bin/env python3
"""Package the exact ESP-IDF flash parts for Pip Flash; never package NVS."""
import hashlib
import json
import os
from pathlib import Path
import sys
from datetime import datetime, timezone

# Board layout from firmware/sdkconfig.defaults and firmware/partitions.csv.
# Maximum sizes stop even sector-rounded writes before the next partition.
LAYOUT = {
    0x0000: ("bootloader", 0x8000),
    0x8000: ("partition-table", 0x1000),
    0xF000: ("ota-data", 0x2000),
    0x20000: ("application", 0x400000),
}

def package(build, out):
    build = build.resolve()
    config = json.loads((build / "flasher_args.json").read_text())
    if config["extra_esptool_args"]["chip"] != "esp32s3":
        raise ValueError("Wrong chip in ESP-IDF flash arguments")
    if config["flash_settings"]["flash_size"].upper() != "32MB":
        raise ValueError("Expected 32 MB flash configuration")
    files = {int(k, 0): v for k, v in config["flash_files"].items()}
    if set(files) != set(LAYOUT):
        raise ValueError(f"Unexpected flash layout: {list(map(hex, files))}")
    parts = []
    payloads = []
    for address, (name, limit) in sorted(LAYOUT.items()):
        src = (build / files[address]).resolve()
        if not src.is_relative_to(build) or not src.is_file():
            raise ValueError(f"Invalid binary: {src}")
        data = src.read_bytes()
        if not 0 < len(data) <= limit:
            raise ValueError(f"Invalid size: {name}")
        if address in (0, 0x20000) and data[0] != 0xE9:
            raise ValueError(f"Invalid ESP image: {name}")
        filename = name + ".bin"
        payloads.append((filename, data))
        parts.append({"address": address, "path": filename, "size": len(data),
                      "sha256": hashlib.sha256(data).hexdigest()})
    out.mkdir(parents=True, exist_ok=True)
    for filename, data in payloads:
        (out / filename).write_bytes(data)
    manifest = {
        "name": "Pip AI", "version": "0.4.2", "chip": "ESP32-S3",
        "board": "Waveshare ESP32-S3-Touch-AMOLED-1.75C",
        "commit": os.environ.get("GITHUB_SHA", "local"),
        "built": datetime.now(timezone.utc).isoformat(timespec="seconds"),
        "parts": parts,
    }
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"Packaged {len(parts)} parts, {sum(p['size'] for p in parts)} bytes")

if __name__ == "__main__":
    package(Path(sys.argv[1]), Path(sys.argv[2]))
