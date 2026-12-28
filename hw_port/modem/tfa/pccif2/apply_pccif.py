#!/usr/bin/env python3
"""Add the secure PCCIF responder and the 0x505 handler to a TF-A tree that
already has apply_patch.py (EMI MPU) and the AES_TOP_0 row (build_mdaes.sh).

usage: apply_pccif.py <tree> <dir with mt_pccif.c mt_pccif.h amms_proto.h>

Every anchor must match exactly once, otherwise nothing is written.
"""
import os
import shutil
import sys

tree, src = sys.argv[1], sys.argv[2]
soc = os.path.join(tree, "plat/mediatek/mt6768")

edits = [
    # 1. build: new driver directory
    ("platform.mk",
     "                 -I${MTK_PLAT_SOC}/drivers/emi_mpu/               \\\n",
     "                 -I${MTK_PLAT_SOC}/drivers/emi_mpu/               \\\n"
     "                 -I${MTK_PLAT_SOC}/drivers/pccif/                 \\\n"),
    ("platform.mk",
     "                ${MTK_PLAT_SOC}/drivers/emi_mpu/emi_mpu.c             \\\n",
     "                ${MTK_PLAT_SOC}/drivers/emi_mpu/emi_mpu.c             \\\n"
     "                ${MTK_PLAT_SOC}/drivers/pccif/mt_pccif.c              \\\n"),
    # 2. setup: runtime console off (UART spin), PCCIF set up (disarmed)
    ("bl31_plat_setup.c",
     "#include <mt_timer.h>\n",
     "#include <mt_timer.h>\n#include <mt_pccif.h>\n"),
    ("bl31_plat_setup.c",
     "\tconsole_set_scope(&console, CONSOLE_FLAG_BOOT | CONSOLE_FLAG_RUNTIME |\n"
     "\t\t\t\t    CONSOLE_FLAG_CRASH);\n",
     "\t/*\n"
     "\t * No CONSOLE_FLAG_RUNTIME: Linux runtime-suspends UART0 and gates its\n"
     "\t * clock, and the 16550 putc polls LSR without a timeout, so any print\n"
     "\t * after the handoff to BL33 hung that CPU in EL3 (run 2, 2026-12-12).\n"
     "\t */\n"
     "\tconsole_set_scope(&console, CONSOLE_FLAG_BOOT | CONSOLE_FLAG_CRASH);\n"),
    ("bl31_plat_setup.c",
     "\tmt6768_emi_mpu_init();\n}\n",
     "\tmt6768_emi_mpu_init();\n\tmt6768_pccif_init();\n}\n"),
    # 3. SiP: 0x505 handler, silent default
    ("plat_sip_calls.c",
     "#include \"plat_sip_calls.h\"\n",
     "#include \"plat_sip_calls.h\"\n#include <mt_pccif.h>\n"),
    ("plat_sip_calls.c",
     "\tdefault:\n\t\tERROR(\"%s: unhandled SMC (0x%x)\\n\", __func__, smc_fid);\n\t\tbreak;\n",
     "\tcase MTK_SIP_KERNEL_CCCI_CONTROL_AARCH32:\n"
     "\tcase MTK_SIP_KERNEL_CCCI_CONTROL_AARCH64:\n"
     "\t\tif (!is_caller_non_secure(flags)) {\n"
     "\t\t\tSMC_RET1(handle, SMC_UNK);\n"
     "\t\t}\n"
     "\t\treturn mt6768_ccci_sip_handler(x1, x2, x3, x4, handle);\n"
     "\tdefault:\n"
     "\t\t/* no print: the runtime console would spin on a gated UART */\n"
     "\t\tmt6768_sip_unknown(smc_fid);\n"
     "\t\tbreak;\n"),
    # 4. marker the CCCI compat module probes before it issues any 0x505
    ("include/plat_sip_calls.h",
     "#define MTK_PLAT_SIP_NUM_CALLS\t\t(5)\n",
     "/*\n"
     " * 7 calls; + 0x5000 marks the build that handles 0x505 (CCCI) and has the\n"
     " * PCCIF responder: SIP_SVC_CALL_COUNT (0x8200ff00) then answers 0x500b (v2: poll; v1 was 0x500a)\n"
     " * instead of 9, and ccci_compat_stubs only issues real 0x505 SMCs then.\n"
     " */\n"
     "#define MTK_PLAT_SIP_NUM_CALLS\t\t(0x5000 + 7)\n"),
]

texts = {}
for rel, old, new in edits:
    p = os.path.join(soc, rel)
    if p not in texts:
        texts[p] = open(p).read()
    n = texts[p].count(old)
    if n != 1:
        sys.exit("anchor in %s found %d times: %r" % (rel, n, old[:60]))
    texts[p] = texts[p].replace(old, new, 1)

d = os.path.join(soc, "drivers/pccif")
os.makedirs(d, exist_ok=True)
for f in ("mt_pccif.c", "mt_pccif.h", "amms_proto.h"):
    shutil.copy(os.path.join(src, f), os.path.join(d, f))
for p, t in texts.items():
    open(p, "w").write(t)
print("apply_pccif: %d edits in %d files, 3 files added" % (len(edits), len(texts)))
