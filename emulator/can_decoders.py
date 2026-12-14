"""can_decoders.py: example --decoder for emulator/can_sim.py (docs/41 §2, docs/39 §2).

decode(can_id, data) -> str | None. 0x114 is decoded here (its layout is fully known from shipped
source, docs/41 §2). The cluster / gateway / clock ids of docs/49 (0x5D7 trip computer, 0x56E speed,
0x531 outside temperature, 0x1DF drive mode, 0x11F / 0x12F clock) are decoded by
tools/cluster/clu_frames.py. The nav ids get a name only (docs/43 owns their layouts).
"""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools", "cluster"))
import clu_frames  # noqa: E402

NAMES = {
    0x114: "HU media state",
    0x115: "HU_CLU_PE_02 (nav)",
    0x123: "HU_CLU_PE_07 (nav)",
    0x1E3: "HU_CLU_PE_09 (iBox DLNA)",
    0x1E5: "HU_CLU_PE_11 (nav)",
    0x506: "HU_CLU_P_00 (nav)",
}

# HU_OpState per source (docs/41 §2, clusterStates[][])
OPSTATE = {0x07: "JUKEBOX", 0x65: "USB", 0x52: "CD", 0x51: "CD-DA", 0x53: "DVD-A",
           0x61: "IPOD", 0x6B: "AUX", 0x08: "BLUETOOTH"}

# 0x114: one 64-bit big-endian bitfield, fields MSB -> LSB (docs/41 §2)
F114 = [("navi", 1), ("op", 7), ("area", 3), ("preset", 5), ("track", 16),
        ("sec", 6), ("min", 7), ("hour", 6), ("freq", 9), ("disc", 4)]


def decode_114(data):
    if len(data) != 8:
        return None
    v = int.from_bytes(data, "big")
    pos, f = 64, {}
    for name, bits in F114:
        pos -= bits
        f[name] = (v >> pos) & ((1 << bits) - 1)
    op = OPSTATE.get(f["op"], f"0x{f['op']:02X}")
    return (f"op={op} track={f['track']} {f['hour']}:{f['min']:02d}:{f['sec']:02d} "
            f"navi={f['navi']} area={f['area']} preset={f['preset']} freq={f['freq']} disc={f['disc']}")


def decode(can_id, data):
    clu = clu_frames.describe(can_id, data)
    if clu is not None:
        return clu
    name = NAMES.get(can_id)
    if can_id == 0x114:
        d = decode_114(data)
        return f"{name}: {d}" if d else name
    return name
