# SPDX-License-Identifier: GPL-2.0-or-later
"""FE08 sub-command 0x1a: GPS-core configuration (106 bytes = id u16 + 52 x u16).

Built from named fields instead of a copied blob. Values are what stock mnld sends on the
MT6750 tablet (NVRAM: co-clock, 26 MHz). Measured on the device (tools/gps/opengps/README.md):
  * the core does not start (no FE42) if any of u16[8..11] or u16[30] is zero
  * with only those five, it starts but tracks nothing; u16[29] is also needed for tracking
  * everything else is tuning (zeroed: still starts, tracks and gets fixes)
"""
import struct

REQUIRED = {
    8: 0x8000,     # mode flags (needed to start)
    9: 0x8004,     # mode flags (needed to start)
    10: 123,       # needed to start; meaning unknown
    11: 44,        # needed to start; meaning unknown
    29: 3,         # needed for tracking; next to the clock frequency -> clock type (3 = co-clock DCXO?)
    30: 1,         # needed to start; co-clock flag (COMBO_IOC_CO_CLOCK_FLAG returns 1 on this board)
}

TUNING = {          # stock mnld defaults; optional
    3: 451, 4: 677, 7: 0x7800, 14: 5, 15: 200, 16: 0x3C6F, 17: 0x8349, 18: 1511,
    20: 210, 21: 183, 22: 40, 23: 19032, 24: 30, 25: 14274, 26: 40, 27: 19032,
    28: 25999,     # 26 MHz reference clock in kHz (-1)? (NVRAM: 26000000 Hz)
    31: 40, 32: 255, 33: 128, 34: 71, 35: 100, 36: 80, 37: 216, 38: 80, 39: 187, 40: 3,
    41: 60, 42: 111, 43: 137, 44: 136, 45: 2, 46: 251, 47: 1,
    49: 0x4948, 50: 0x4B4A, 51: 0x4D4C, 52: 0x4F4E,   # "HIJKLMNO" (test pattern / padding)
}


# merlin port (hw_port/gps_fm, NOTES.md section 12): what this phone's own libmnl.so
# (sha256 770905431c78...9d70) puts into the same 53 words for the MT6768 + MT6631, read from
# its _BootDSP_UART_V2 (0x97b4-0xb720). u16[7..11] are not "mode flags": they are the header of
# the firmware image and the number of FE0C messages, so they come from the image file.
MT6768_HEADER = {7: 0x7CC5, 8: 0x8000, 9: 0x8004, 10: 123, 11: 49}   # the MT6768_E1 image (fwimage.py)
MT6768_REQUIRED = {
    29: 3,         # constellation code: 3 = GPS + GLONASS, the table's default entry (0x32b66);
                   # 5 = mode 3 (0x32b76), 7 = mode 6 (0x32b8e, 23 & 15). The constellation
                   # names are inferred from the masks stored next to the codes, and "mode =
                   # GnssMode setting of MNL_Config.xml" was not traced (NOTES 12.4).
    30: 1,         # 1 = co-clock (config byte 23 == 0xFE, 0xa560-0xa586); WMT_SOC.cfg co_clock_flag=1
}
MT6768_TUNING = {
    3: 451, 4: 677,                          # from the 26 MHz clock (0x93e2-0x93fe)
    14: 5,                                   # constant (0xab88, 0xac68)
    # 15..28: function 0x9240 for 26000000 Hz, co-clock, no stored crystal calibration.
    # 19 is a flag word: bit 1 = Galileo in the constellation mask, bit 2 from a config byte of
    # mnld that was not traced (0xa5a6-0xa5cc); 0 here.
    15: 157, 16: 15471, 17: 35208, 18: 1186, 19: 0, 20: 220, 21: 193, 22: 40, 23: 19036,
    24: 30, 25: 14277, 26: 40, 27: 19036, 28: 25999,
    # 31..48: RF table row for 26 MHz (function 0x9170, table at 0x1564b0); same as the tablet
    31: 40, 32: 255, 33: 128, 34: 71, 35: 100, 36: 80, 37: 216, 38: 80, 39: 187, 40: 3,
    41: 60, 42: 111, 43: 137, 44: 136, 45: 2, 46: 251, 47: 1,
    49: 0x0A00,    # | GPS LNA pin in the low byte (0xaf38-0xaf48; mnld takes it from ioctl 16)
    50: 0,         # (0xaf4c-0xaf64: 1 only for the MT6761)
    51: 1,         # 3 when deep-stop mode is in use (0x2a2cc), 1 otherwise (0xaf68-0xaf7c)
    52: 0x4F4E,    # constant "NO" (0xaf80-0xaf90)
}
LNA_PIN_MERLIN = 94    # stock device tree: gps_lna_state_* pinmux <0x5e00> = GPIO94 (NOTES 2.2)


def build(minimal=False, image=None, profile=None, lna_pin=None):
    """image: fwimage.Image (its header replaces u16[7..11]); profile: None/"mt6755" = the
    tablet's values as upstream, "mt6768" = this phone's; lna_pin: for u16[49] of "mt6768"."""
    f = [0] * 53
    f[0] = 0x001A                   # sub-command id
    if profile == "mt6768":
        f_upd = dict(MT6768_HEADER)
        f_upd.update(MT6768_REQUIRED)
        if not minimal:
            f_upd.update(MT6768_TUNING)
            f_upd[49] |= (LNA_PIN_MERLIN if lna_pin is None else lna_pin) & 0xFF
    else:
        f_upd = dict(REQUIRED)
        if not minimal:
            f_upd.update(TUNING)
    if image is not None:
        hdr = image.header_fields()
        if minimal and profile != "mt6768":
            hdr.pop(7)              # upstream's minimal set leaves the code size out
        f_upd.update(hdr)
    for k, v in f_upd.items():
        f[k] = v
    return struct.pack("<53H", *f)


def show(cfg):
    w = struct.unpack("<53H", cfg)
    return ("code %d words, start 0x%04x, exec 0x%04x, key %d, %d FE0C messages; constellation code %d, "
            "co-clock %d, u16[49] 0x%04x" % (w[7], w[8], w[9], w[10], w[11], w[29], w[30], w[49]))


if __name__ == "__main__":
    import sys
    print(build(profile=sys.argv[1] if len(sys.argv) > 1 else None).hex(" "))
