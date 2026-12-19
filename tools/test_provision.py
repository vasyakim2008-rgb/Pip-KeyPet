#!/usr/bin/env python3
"""Exercise the exact build-manifest partition checks."""
import struct
from package_web_firmware import verify_provision_partition, AI_PROVISION

def entry(kind, subtype, offset, size, label, flags=0):
    return struct.pack("<HBBII16sI", 0x50AA, kind, subtype, offset, size, label, flags)

phy = entry(1, 1, 0x11000, 0x1000, b"phy_init")
cfg = entry(1, 0x40, 0x12000, 0x1000, b"pipcfg")
app = entry(0, 0x10, 0x20000, 0x400000, b"ota_0")
end = b"\xff" * 32
verify_provision_partition(phy + cfg + app + end)
for broken in (phy + app + end,
               phy + entry(1, 0x40, 0x12000, 0x2000, b"pipcfg") + app + end,
               phy + entry(1, 0x40, 0x12000, 0x1000, b"pipcfg", 1) + app + end,
               phy + cfg + entry(1, 0x41, 0x12800, 0x1000, b"overlap") + app + end):
    try:
        verify_provision_partition(broken)
    except ValueError:
        pass
    else:
        raise AssertionError("Invalid table accepted")
llm = entry(1, 0x40, 0x13000, 0x1000, b"pipllm")
verify_provision_partition(phy + cfg + llm + app + end)
verify_provision_partition(phy + cfg + llm + app + end, AI_PROVISION)
for broken in (phy + cfg + app + end,
               phy + cfg + entry(1, 0x40, 0x13000, 0x2000, b"pipllm") + app + end,
               phy + cfg + entry(1, 0x40, 0x12000, 0x1000, b"pipllm") + app + end):
    try:
        verify_provision_partition(broken, AI_PROVISION)
    except ValueError:
        pass
    else:
        raise AssertionError("Invalid DeepSeek slot accepted")
print("Provisioning partition packaging checks passed")
