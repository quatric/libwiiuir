#!/usr/bin/env python3
"""irdb.dat (version 3) from the Logitech Harmony IR archive
(https://github.com/pickysysadmin/logitech-harmony-ir-archive, CC0):

    python3 tools/irdb_harmony.py path/to/logitech-harmony-ir-archive irdb.dat

Every device with infrared codes, filed under a plain category made from
Harmony's device type. Devices that share a code set (most of them) share one
copy of it, and every distinct code is stored once, in a code table that the
code sets point into. Both are packed in blocks, each zlib-compressed on its
own, so reading one remote inflates its set's block and the code blocks it uses.

Layout, big-endian:
  "IRDB", u32 version (3), u32 meta packed size, u32 meta size,
  u32 set blocks, u32 code blocks
  per block (the set blocks, then the code blocks): u32 offset (from the file
  start), u32 packed size, u32 size
  the meta (zlib):
    u32 categories, u32 makers, u32 button names, u32 devices, u32 code sets,
    the category, maker and button names (NUL-terminated, in that order),
    per device: u16 category, u16 maker, u32 code set, u16 buttons, then its
                model (NUL-terminated)
    per code set: u32 set block, u32 offset in the unpacked block
  the blocks (zlib)
Varints (LEB128) from here on. A code set: buttons, then per button: name
index, and its code's number as the difference from the button before's
(zigzag: 2d for d >= 0, -2d - 1 below; the first one from 0). Code n is the
(n % 256)th code of code block n / 256; a code: Pronto frequency word,
timings count, then each timing in carrier periods (the Pronto burst pairs:
the first sequence and the repeat one twice).

Copyright 2026-2027 quatric
SPDX-License-Identifier: Apache-2.0
"""

import json
import os
import re
import struct
import sys
import zlib

# Harmony's device types as categories (several types become one category)
TYPES = {
    1: "TV",
    2: "VCR",
    3: "CD player",
    4: "DVD player",
    5: "Amplifier",
    6: "Cassette deck",
    7: "Projector",
    8: "Computer",
    9: "Game console",
    10: "Computer",
    11: "CD changer",
    12: "Satellite / TV box",
    13: "Monitor",
    14: "Cable box",
    15: "TV / VCR combo",
    16: "Satellite / TV box",
    18: "Recorder (PVR / DVR)",
    19: "Audio",
    20: "DAT deck",
    21: "Mini hi-fi",
    22: "Home theater",
    23: "Game console",
    24: "Lighting and home",
    25: "DVD / VCR combo",
    28: "Laserdisc",
    29: "MiniDisc",
    30: "HDMI switch",
    32: "Home theater",
    33: "Media player",
    34: "DVD recorder",
    35: "Media player",
    36: "Tuner",
    37: "TV / DVD combo",
    38: "TV / VCR combo",
    44: "Other",
    45: "Fan and climate",
    47: "DVD recorder",
    48: "TV",
    52: "Media player",
    53: "Lighting and home",
    59: "Fan and climate",
}
BLOCK = 32 * 1024
CODES_PER_BLOCK = 256


def varint(out, v):
    while v >= 0x80:
        out.append((v & 0x7F) | 0x80)
        v >>= 7
    out.append(v)


def pronto_words(s, frames=1):
    """(frequency word, bursts): the first sequence, then the repeat one twice (a press is three frames, as
    Harmony's minimum, so a Sony set sees its code three times; an NEC one just gets two more repeat codes)."""
    try:
        w = [int(x, 16) for x in s.split()]
    except (AttributeError, ValueError):
        return None
    if len(w) < 4 or w[0] != 0 or not w[1]:
        return None
    once, rep = w[2] * 2, w[3] * 2
    if 4 + once + rep > len(w):
        return None
    first, again = w[4 : 4 + once], w[4 + once : 4 + once + rep]
    seq = first * frames + again * 2 if first else again * 3
    return (w[1], seq[:4096]) if seq else None


def clean(s):
    return re.sub(r"\s+", " ", s or "").strip()


def main(root, out_path):
    makers_idx = json.load(open(os.path.join(root, "index.json")))
    devices = []  # (category, maker, model, codeset path)
    for m in makers_idx:
        d = os.path.join(root, "devices", m["s"])
        try:
            models = json.load(open(os.path.join(d, "index.json")))
        except OSError:
            continue
        for e in models:
            try:
                j = json.load(open(os.path.join(d, e["f"])))
            except (OSError, ValueError):
                continue
            cs, t = j.get("codeset"), j.get("deviceType")
            model = clean(j.get("model") or e.get("m"))
            if not cs or not model:
                continue
            devices.append((TYPES.get(t, "Other"), clean(m["n"]), model, cs))

    sets, set_ids, names, name_ids = [], {}, [], {}
    for cat, maker, model, cs in devices:
        if cs in set_ids:
            continue
        try:
            cmds = json.load(open(os.path.join(root, cs)))["commands"]
        except (OSError, ValueError, KeyError):
            set_ids[cs] = None
            continue
        btns, seen = [], set()
        for c in cmds:
            name = clean(c.get("name"))[:31]
            # Sony sets want each code three times over
            p = pronto_words(
                c.get("pronto"), 3 if "sony" in str(c.get("protocol", "")).lower() and not c.get("prontoRepeat") else 1
            )
            if not name or not p or name.lower() in seen:
                continue
            seen.add(name.lower())
            if name not in name_ids:
                name_ids[name] = len(names)
                names.append(name)
            btns.append((name_ids[name], p[0], tuple(p[1])))
        set_ids[cs] = len(sets) if btns else None
        if btns:
            sets.append(btns)
    write_dat(out_path, devices, set_ids, sets, names)


def write_dat(out_path, devices, set_ids, sets, names):
    """devices: (category, maker, model, code set key); set_ids: key -> index in sets (None: no codes);
    sets: per set, its buttons as (name index, Pronto frequency word, timings)."""
    devices = [d for d in devices if set_ids.get(d[3]) is not None]
    devices.sort(key=lambda d: (d[0].lower(), d[1].lower(), d[2].lower()))
    cats = sorted({d[0] for d in devices}, key=str.lower)
    makers = sorted({d[1] for d in devices}, key=str.lower)
    cat_i = {c: i for i, c in enumerate(cats)}
    maker_i = {m: i for i, m in enumerate(makers)}

    # code sets in the order their first device comes: one maker's sets end up in the same blocks
    order, placed = [], set()
    for d in devices:
        s = set_ids[d[3]]
        if s not in placed:
            placed.add(s)
            order.append(s)
    codes, code_ids, set_blobs = [], {}, {}
    for s in order:  # number the codes as their sets come, so a set's codes sit together
        blob, prev = bytearray(), 0
        varint(blob, len(sets[s]))
        for name, freq, t in sets[s]:
            c = code_ids.setdefault((freq, t), len(codes))
            if c == len(codes):
                codes.append((freq, t))
            d = c - prev
            prev = c
            varint(blob, name)
            varint(blob, 2 * d if d >= 0 else -2 * d - 1)
        set_blobs[s] = bytes(blob)
    blocks, where, cur = [], {}, bytearray()
    for s in order:
        if cur and len(cur) + len(set_blobs[s]) > BLOCK:
            blocks.append(bytes(cur))
            cur = bytearray()
        where[s] = (len(blocks), len(cur))
        cur += set_blobs[s]
    if cur:
        blocks.append(bytes(cur))
    code_blocks = []
    for i in range(0, len(codes), CODES_PER_BLOCK):
        cur = bytearray()
        for freq, t in codes[i : i + CODES_PER_BLOCK]:
            varint(cur, freq)
            varint(cur, len(t))
            for v in t:
                varint(cur, v)
        code_blocks.append(bytes(cur))

    meta = bytearray(struct.pack(">5I", len(cats), len(makers), len(names), len(devices), len(sets)))
    for s in cats + makers + names:
        meta += s.encode("utf-8", "replace") + b"\0"
    for cat, maker, model, cs in devices:
        meta += struct.pack(">HHIH", cat_i[cat], maker_i[maker], set_ids[cs], len(sets[set_ids[cs]]))
        meta += model.encode("utf-8", "replace") + b"\0"
    for s in range(len(sets)):
        meta += struct.pack(">II", *where[s])

    zmeta = zlib.compress(bytes(meta), 9)
    every = blocks + code_blocks
    zblocks = [zlib.compress(b, 9) for b in every]
    head = struct.pack(">4s5I", b"IRDB", 3, len(zmeta), len(meta), len(blocks), len(code_blocks))
    at = len(head) + 12 * len(every) + len(zmeta)
    table = bytearray()
    for b, z in zip(every, zblocks):
        table += struct.pack(">3I", at, len(z), len(b))
        at += len(z)
    with open(out_path, "wb") as f:
        f.write(head + table + zmeta + b"".join(zblocks))
    print(
        f"{len(devices)} devices, {len(makers)} makers, {len(cats)} categories, {len(sets)} code sets, "
        f"{len(codes)} codes, {len(names)} button names; {at} bytes"
    )


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit("usage: irdb_harmony.py <logitech-harmony-ir-archive folder> <irdb.dat>")
    main(sys.argv[1], sys.argv[2])
