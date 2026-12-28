#!/usr/bin/env python3
"""Writes result-file fixtures for precheck.sh --parse into the directory
given as argv[2], using the stock LK log given as argv[1] as the oracle.

The fixtures imitate the lines mdprecheck.ko prints. The decode fields
(start, end, lock, dom) are produced here by an independent implementation;
for the stock regions 13-24 and 30 the dom string is not computed at all but
copied from LK's own line in the log ("A:<13>[0~15]4-4-5-..."), so the
script's decode of the raw apc words is checked against what LK printed.
"""
import re
import sys

LOG, OUT = sys.argv[1], sys.argv[2]
BASE = 0x40000000


def lk_regions():
    """region -> (start, end, apc0, apc1, lk_dom_string) from the stock log"""
    txt = open(LOG, errors="replace").read()
    reg = {}
    for m in re.finditer(
        r"LK emi_mpu_set_protection start:([0-9a-f]+) end=([0-9a-f]+) region=(\d+)"
        r".*?apc1=([0-9a-f]+).*?apc0=([0-9a-f]+)", txt):
        s, e, r, a1, a0 = m.groups()
        reg[int(r)] = [int(s, 16), int(e, 16), int(a0, 16), int(a1, 16), None]
    for m in re.finditer(r"A:<(\d+)>\[0~15\]([0-9-]+)\(", txt):
        reg[int(m.group(1))][4] = m.group(2)
    assert sorted(reg) == [13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 30], sorted(reg)
    assert all(v[4] for v in reg.values())
    return reg


def dom(a0, a1):
    return "-".join(str(((a0 if d < 8 else a1) >> (3 * (d % 8))) & 7) for d in range(16))


def apc_from(perms, lock=0):
    a0 = a1 = 0
    for d, p in enumerate(perms):
        if d < 8:
            a0 |= p << (3 * d)
        else:
            a1 |= p << (3 * (d - 8))
    return a0 | (lock << 31), a1


def mpu_line(r, start, end, a0, a1, domstr=None):
    sa = (start - BASE) >> 16
    ea = ((end + 1 - BASE) >> 16) - 1
    return ("mdprecheck: MPU r=%d st=ok sa=0x%08x ea=0x%08x apc0=0x%08x apc1=0x%08x "
            "start=0x%09x end=0x%09x lock=%d dom=%s" %
            (r, sa, ea, a0, a1, start, end, (a0 >> 31) & 1, domstr or dom(a0, a1)))


def unused(r):
    return mpu_line(r, BASE, BASE + 0xffff, 0, 0)


INFRA = [("TOPAXI_PROTECTEN", 0x220), ("TOPAXI_PROTECTSTA1", 0x228),
         ("TOPAXI_PROTECTEN_1", 0x250), ("TOPAXI_PROTECTSTA1_1", 0x258)] + \
        [("MD1_BANK%d_MAP%d" % (b, i), 0x300 + o + 4 * i)
         for b, o in ((0, 0), (1, 0x10), (4, 0x20)) for i in range(4)] + \
        [("MD_SRCCLKENA", 0xf0c), ("MD_HW_REMAP_LOCK", 0xf80)]
SPM = [("PWR_STATUS", 0x180), ("PWR_STATUS_2ND", 0x184), ("MD1_PWR_CON", 0x320), ("EXT_BUCK_ISO", 0x398)]

REGS_OFF = {  # what a mainline boot with the modem off should look like
    "TOPAXI_PROTECTEN": 0x98, "TOPAXI_PROTECTSTA1": 0x98,
    "TOPAXI_PROTECTEN_1": 0x40, "TOPAXI_PROTECTSTA1_1": 0x40,
    "MD_SRCCLKENA": 0, "MD_HW_REMAP_LOCK": 0,
    "PWR_STATUS": 0x0c0c0, "PWR_STATUS_2ND": 0x0c0c0, "MD1_PWR_CON": 0x12, "EXT_BUCK_ISO": 1,
}
REGS_STOCK = dict(REGS_OFF)
REGS_STOCK.update({
    "TOPAXI_PROTECTEN": 0, "TOPAXI_PROTECTSTA1": 0, "TOPAXI_PROTECTEN_1": 0, "TOPAXI_PROTECTSTA1_1": 0,
    "MD1_BANK0_MAP0": 0x00b100af, "MD1_BANK0_MAP1": 0x00b500b3,
    "MD1_BANK0_MAP2": 0x00b900b7, "MD1_BANK0_MAP3": 0x00bd00bb,
    "MD1_BANK4_MAP0": 0x007b0079, "MD1_BANK4_MAP1": 0x007f007d,
    "MD1_BANK4_MAP2": 0x00830081, "MD1_BANK4_MAP3": 0x00770085,
    "MD_SRCCLKENA": 0x21, "MD_HW_REMAP_LOCK": 0x10000,
    "PWR_STATUS": 0x0c0c1, "PWR_STATUS_2ND": 0x0c0c1, "MD1_PWR_CON": 0x0d, "EXT_BUCK_ISO": 0,
})


def reg_lines(vals):
    out = []
    for blk, base, lst in (("infracfg_ao", 0x10001000, INFRA), ("spm", 0x10006000, SPM)):
        for name, offs in lst:
            out.append("mdprecheck: REG blk=%s name=%s addr=0x%08x val=0x%08x" %
                       (blk, name, base + offs, vals.get(name, 0)))
    return out


SMC_OK = "mdprecheck: SMC fid=0xc200050b op=2 what=0 region=0 group=0 a0=0x0000000000000000 st=ok"
IOMEM = ["IOMEM|40000000-4cdfffff : System RAM", "IOMEM|  40210000-41d6ffff : Kernel code",
         "IOMEM|  42000000-423fffff : reserved", "IOMEM|4ce00000-4ce5ffff : reserved",
         "IOMEM|4ce60000-bdffffff : System RAM", "IOMEM|  bdc00000-bdffffff : reserved",
         "IOMEM|c0000000-13fffefff : System RAM"]
GENPD = ["GENPD|md1                             off-0           0"]


def write(name, body, tag="fx", extra=None, end=True, pass_="main", dmesg_prefix=True):
    lines = ["# mdprecheck result file", "INFO tag=%s" % tag,
             "INFO kernel=7.4.0-rc5-next-20261203mt6768-srv1+",
             "INFO time=2026-12-12_01:00:00_EET",
             "INFO cmdline_flags=clk_ignore_unused,pd_ignore_unused,",
             "INSMOD pass=main rc=1 msg=insmod: ERROR: could not insert module mdprecheck.ko: No such device "]
    lines.append("mdprecheck: BEGIN tag=%s ver=1 pass=%s" % (tag, pass_))
    lines += body
    if end:
        lines.append("mdprecheck: END tag=%s pass=%s lines=%d (init now fails with ENODEV on purpose)" %
                     (tag, pass_, len(body)))
    lines += IOMEM + GENPD
    if extra:
        lines += extra
    open("%s/%s" % (OUT, name), "w").write("\n".join(lines) + "\n")


LK = lk_regions()

# WiFi regions as the port sets them (mainline_boot/logs/05, lines 7579, 7615)
WIFI = {26: (0xbe000000, 0xbe3fffff, 0x00b6da28, 0x00b6db6d),
        29: (0xbf000000, 0xbf40ffff, 0x80b6da28, 0x00b6db6d)}
SSPM = {8: (0x7ff00000, 0x7ffbffff) + apc_from([5] * 16)}


def mainline_regions(more=None):
    regs = dict(WIFI)
    regs.update(SSPM)
    if more:
        regs.update(more)
    return [mpu_line(r, *regs[r]) if r in regs else unused(r) for r in range(32)]


# 1. what we expect on the phone: nothing but SSPM and the two WiFi regions
write("fx_mainline_expected.txt", [SMC_OK] + mainline_regions() + reg_lines(REGS_OFF))

# 2. as stock Android would look: LK regions, kernel region 31, remap locked, modem on
stock = {0: (0x70000000, 0x74ffffff) + apc_from([1] + [5] * 15),
         1: (0x4ce00000, 0x4ce5ffff) + apc_from([1] + [5] * 15),
         31: (0x40000000, 0x13fffffff) + apc_from([0, 5, 5, 5, 0, 5, 6, 5, 0, 0, 5, 4, 5, 5, 5, 5], 1)}
body = [SMC_OK]
for r in range(32):
    if r in LK:
        s, e, a0, a1, lkdom = LK[r]
        body.append(mpu_line(r, s, e, a0, a1, lkdom))
    elif r in stock:
        body.append(mpu_line(r, *stock[r]))
    else:
        body.append(unused(r))
write("fx_stock_like.txt", body + reg_lines(REGS_STOCK))

# 3. TF-A refuses the read (unknown SMC)
write("fx_refused.txt",
      ["mdprecheck: SMC fid=0xc200050b op=2 what=0 region=0 group=0 a0=0xffffffffffffffff st=refused"] +
      reg_lines(REGS_OFF))

# 4. truncated: 20 regions, no END, no registers
write("fx_truncated.txt", [SMC_OK] + mainline_regions()[:20], end=False)

# 5. a locked catch-all region that forbids the modem (like stock region 31)
write("fx_catchall.txt",
      [SMC_OK] + mainline_regions({31: stock[31]}) + reg_lines(REGS_OFF))

# 6. remap locked at values that are not the stock mapping
v = dict(REGS_OFF)
v["MD_HW_REMAP_LOCK"] = 0x10000
write("fx_locked_wrong.txt", [SMC_OK] + mainline_regions() + reg_lines(v))

# 7. the module's own decode disagrees with the raw words
b = mainline_regions()
b[8] = b[8].replace("dom=5-5-5", "dom=0-5-5")
write("fx_decode_mismatch.txt", [SMC_OK] + b + reg_lines(REGS_OFF))

# 8. a small leftover region inside the modem block that denies the modem
write("fx_small_blocker.txt",
      [SMC_OK] + mainline_regions({10: (0xb0000000, 0xb00fffff) + apc_from([0, 5] + [5] * 14)}) +
      reg_lines(REGS_OFF))

# 9. one region refused in the middle
b = mainline_regions()
b[17] = "mdprecheck: MPU r=17 st=refused what=2 group=1 a0=0xfffffffffffffffd"
write("fx_one_refused.txt", [SMC_OK] + b + reg_lines(REGS_OFF))

# 10. modem domain already powered, remap unlocked
v = dict(REGS_OFF)
v.update({"PWR_STATUS": 0x0c0c1, "PWR_STATUS_2ND": 0x0c0c1, "MD1_PWR_CON": 0x0d, "EXT_BUCK_ISO": 0})
write("fx_md_on.txt", [SMC_OK] + mainline_regions() + reg_lines(v))
# on, but not the boot baseline (clock gated): must stay BLOCKED
v2 = dict(v); v2["MD1_PWR_CON"] = 0x1d
write("fx_md_on_odd.txt", [SMC_OK] + mainline_regions() + reg_lines(v2))

# 11. expected state plus the opt-in EMI violation pass with a latched violation
emi = ["mdprecheck: BEGIN tag=fx ver=1 pass=emi_vio",
       "mdprecheck: REG blk=cen_emi name=EMI_MPUS addr=0x102191f0 val=0x603d0016",
       "mdprecheck: REG blk=cen_emi name=EMI_MPUT addr=0x102191f8 val=0x7e001000",
       "mdprecheck: REG blk=cen_emi name=EMI_MPUT_2ND addr=0x102191fc val=0x00000000",
       "mdprecheck: REG blk=cen_emi name=EMI_MPUD1_ST addr=0x10219164 val=0x00000000",
       "mdprecheck: REG blk=cen_emi name=EMI_MPUD2_ST addr=0x10219168 val=0x20000000",
       "mdprecheck: REG blk=cen_emi name=EMI_MPUD7_ST addr=0x1021917c val=0x00000000",
       "mdprecheck: END tag=fx pass=emi_vio lines=6 (init now fails with ENODEV on purpose)"]
write("fx_with_emi_vio.txt", [SMC_OK] + mainline_regions() + reg_lines(REGS_OFF), extra=emi)

# 12. dmesg lost lines: END says more lines than were collected
b = [SMC_OK] + mainline_regions() + reg_lines(REGS_OFF)
write("fx_lost_lines.txt", b[:-3] + [b[-1]])
# (END is generated from the shortened body, so patch the count by hand)
p = "%s/fx_lost_lines.txt" % OUT
t = open(p).read().replace("lines=%d " % (len(b) - 2), "lines=%d " % len(b))
open(p, "w").write(t)

# 13. an open region covers both blocks and a higher-numbered catch-all restricts:
#     must not be GO (it rests on the unproven priority rule), must not be BLOCKED
write("fx_open_then_catchall.txt",
      [SMC_OK] + mainline_regions({
          2: (0xae000000, 0xb5ffffff) + apc_from([0, 0, 5, 5, 5, 5, 5, 0] + [5] * 8),
          3: (0x76000000, 0x79ffffff) + apc_from([0, 0, 5, 5, 5, 5, 5, 0] + [5] * 8),
          31: stock[31]}) + reg_lines(REGS_OFF))

print("fixtures written to", OUT)
