# SPDX-License-Identifier: GPL-2.0-or-later
"""GPS-core firmware image: where it is in a known libmnl.so, its header, and how the stock
loader cuts it into FE0C messages. (Added for the merlin port; hw_port/gps_fm/NOTES.md
section 12 gives the instruction address in libmnl.so behind every rule and number here.)

An image inside libmnl.so is an 8-byte header of four little-endian u16 followed by the code:
    code size in 16-bit words | start address | exec address | cipher key
The loader copies these four into the FE08 configuration (u16[7..10]) and adds the number of
FE0C messages (u16[11]); the code goes out unchanged, 1400 bytes per message, except that a
1400-byte piece holding 14 or more bytes that need escaping (0xAA, 0xDE) is sent as two
messages of 700 bytes.

opengps-mtk's MT6755 file is the code without the header (61440 bytes); for such a file the
header values of that image are used, so that path behaves exactly as upstream.
"""
import hashlib, struct

FRAG = 1400            # libmnl.so 0xa9c2, 0xaa32, 0xb4e2
HALF = 700             # 0xb4d8
STUFF_SPLIT = 14       # 0xa9f0
LAST_MAX = 1413        # 0xaa46: last piece is split only if its bytes + escapes exceed this
MAX_MSGS = 254         # 0xa9b8: "smart bootup fail,code_frag_num >= 256"

# libmnl.so sha256 -> the image its own selection code takes for the chip of this phone
KNOWN_LIBS = {
    "770905431c7865c9db69c9eb595296137b95e08ba23c105ec18b797c5b849d70": {
        "desc": "MT6768_E1 DSP (vendor V12.5.4.0.RJOMIXM, vendor/lib/libmnl.so)",
        "profile": "mt6768",
        "offset": 0x1e74c6,        # vaddr 0x1e94c6 (.rodata, file offset = vaddr - 0x2000)
        "length": 63890,           # 8-byte header + 63882 bytes of code
        "sha256": "8e2eb1c2e65c3321ffc133bf7ef619a8c2c82926b1e183dc432a573dd6758165",
    },
}
# code sha256 -> profile name for gpscfg (which board values go into FE08)
PROFILES = {
    "065aca38ea66c88b179525844a5ff121e36234284caaa50f62dcb1ce81ff3523": "mt6768",
    "ac35cea91bfa03bd8158411576d01d51644c699603855a8cc1db0bf2e4b2a332": "mt6755",
}
HEADERLESS = {"words": 0x7800, "start": 0x8000, "exec": 0x8004, "key": 123}   # the MT6755 image


class Image:
    def __init__(self, blob):
        words, start, exe, key = struct.unpack_from("<4H", blob) if len(blob) >= 8 else (0, 0, 0, 0)
        if len(blob) >= 8 and words * 2 == len(blob) - 8 and start < exe <= start + 0x100:
            self.has_header, self.code = True, blob[8:]
            self.words, self.start, self.exec, self.key = words, start, exe, key
        else:
            self.has_header, self.code = False, blob
            self.words, self.start, self.exec, self.key = (len(blob) // 2, HEADERLESS["start"],
                                                           HEADERLESS["exec"], HEADERLESS["key"])
        self.sha256 = hashlib.sha256(self.code).hexdigest()
        self.profile = PROFILES.get(self.sha256)
        self.pieces = pieces(self.code)

    def header_fields(self):
        """FE08 u16 index -> value, as the stock loader fills them from the image."""
        return {7: self.words, 8: self.start, 9: self.exec, 10: self.key, 11: len(self.pieces)}

    def describe(self):
        return "%d bytes of code%s, %d words, start 0x%04x, exec 0x%04x, key %d, %d FE0C messages%s, sha256 %s" % (
            len(self.code), " after an 8-byte header" if self.has_header else " (no header: MT6755 values)",
            self.words, self.start, self.exec, self.key, len(self.pieces),
            " (%d of 700 bytes)" % sum(1 for p in self.pieces if len(p) == HALF and len(self.code) > HALF)
            if any(len(p) == HALF for p in self.pieces) else "", self.sha256)


def stuff(b):
    return sum(1 for x in b if x in (0xAA, 0xDE))


def pieces(code):
    """The byte strings of the FE0C messages, in order (message k carries index k, from 1)."""
    out = []
    n = (len(code) + FRAG - 1) // FRAG
    for i in range(n):
        p = code[i * FRAG:(i + 1) * FRAG]
        last = i == n - 1
        s = stuff(p)
        if s >= STUFF_SPLIT and (not last or s + len(p) > LAST_MAX):
            out += [p[:HALF], p[HALF:]]
        else:
            out.append(p)
    if len(out) > MAX_MSGS:
        raise ValueError("image needs %d FE0C messages; the stock loader refuses more than %d" % (len(out), MAX_MSGS))
    return out


def cut(lib):
    """(info, blob) of the image a known libmnl.so loads on this phone, or None."""
    info = KNOWN_LIBS.get(hashlib.sha256(lib).hexdigest())
    if not info:
        return None
    blob = lib[info["offset"]:info["offset"] + info["length"]]
    if hashlib.sha256(blob).hexdigest() != info["sha256"]:
        raise ValueError("image bytes do not match the recorded sha256")
    return info, blob
