#!/usr/bin/python3
"""Copies the modem user space of the previous Android (vendor partition inside `super`) for
study: stage C step C2 (disassemble the vendor ccci_fsd to confirm the reply layout and the drive
map of mdfsd), and the fallback of running the vendor daemons in a container.
For the phone (Debian, root). Read-only towards `super`, mounts nothing: all of that is
../../gps_fm/scripts/vendor_extract.py, which this wrapper runs with a different file selection.

  ccci_extract.py --list     the dynamic-partition table only
  ccci_extract.py            copy to /root/modem/vendor_files (work dir /root/modem/work)
  ccci_extract.py --ril      only libmtk-ril.so / libmtk-rilop.so / librilfusion.so (+ DT_NEEDED)
                             to /root/modem/ril_files, for `strings` (run 16)
  ccci_extract.py --audio    the audio HAL and speech libraries (audio.primary.mt6768.so,
                             libspeech*, libMtkSpeechEnh, libaudiocomponentengine*, libmtk_drvb,
                             parsers, + DT_NEEDED), etc/audio_device.xml, aurisys_config.xml,
                             audio_em.xml and etc/audio_param/ to /root/modem/audio_files (run 21:
                             the SPH_ON/OFF message format; holds no identity data)
  same options as vendor_extract.py (--super, --image, --partition, --out, --work, --keep-work)

Selected (names from hw_port/gps_fm/vendor_files/vendor_filelist.txt, captured on this phone):
  bin/ccci_fsd, bin/ccci_mdinit, bin/ccci_rpcd       the three CCCI daemons
  bin/gsm0710muxd, bin/hw/mtkfusionrild              AT mux and RIL (later stages)
  bin/nvram_daemon                                   who prepares NV on Android (study only)
  lib*/libccci_util.so, lib*/libnvram*.so,
  lib*/libcustom_nvram.so                            their libraries
  etc/init/*.rc that start any of them               how Android runs them (user, args, order)
  build.prop                                         ROM identification
plus every library those programs name in DT_NEEDED that vendor has (vendor_extract.py does that).
Not selected: anything holding NV data; the copy of NV is nvcopy.sh's job.
"""
import os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
for cand in (os.path.join(HERE, "vendor_extract.py"),
             os.path.join(HERE, "../../gps_fm/scripts/vendor_extract.py")):
    if os.path.isfile(cand):
        sys.path.insert(0, os.path.dirname(os.path.abspath(cand)))
        break
else:
    print("vendor_extract.py not found next to this script or in ../../gps_fm/scripts", file=sys.stderr)
    sys.exit(1)

import vendor_extract as ve  # noqa: E402

ve.NAME_RE = re.compile(
    r"^ccci_(fsd|mdinit|rpcd)$|^gsm0710muxd$|^mtkfusionrild$|^nvram_daemon$|"
    r"^libccci_util\.so$|^libnvram(_platform|_sec|_daemon_callback)?\.so$|^libcustom_nvram\.so$")
ve.RC_RE = re.compile(rb"ccci_fsd|ccci_mdinit|ccci_rpcd|gsm0710muxd|mtkfusionrild|nvram_daemon")

if __name__ == "__main__":
    if "--ril" in sys.argv:
        # run 16: only the MTK RIL libraries, to read their AT strings (EAPNACT/EPDN/ESUO...)
        sys.argv.remove("--ril")
        ve.NAME_RE = re.compile(r"^libmtk-ril(op)?\.so$|^librilfusion\.so$")
        ve.RC_RE = re.compile(rb"mtkfusionrild")
        if not any(a.startswith("--out") for a in sys.argv[1:]):
            sys.argv += ["--out", "/root/modem/ril_files"]
        if not any(a.startswith("--work") for a in sys.argv[1:]):
            sys.argv += ["--work", "/root/modem/work"]
        rc = ve.main()
        out = sys.argv[sys.argv.index("--out") + 1]
        have = [w for w in ("lib64/libmtk-ril.so", "lib/libmtk-ril.so")
                if os.path.isfile(os.path.join(out, "vendor", w))]
        print("RESULT ccci_extract --ril: %s" % (", ".join(have) or "libmtk-ril.so NOT found"))
        sys.exit(0 if have else 1)
    if "--audio" in sys.argv:
        sys.argv.remove("--audio")
        ve.NAME_RE = re.compile(
            r"^audio\.primary\.mt6768\.so$|^libspeech|^lib_speech_enh\.so$|^libMtkSpeechEnh\.so$|"
            r"^libaudiocomponentengine|^libmtk_drvb\.so$|^libaudio_param_parser|^libaudiocustparam|"
            r"^audio_device\.xml$|^aurisys_config\.xml$|^audio_em\.xml$|^audio_param$")
        ve.RC_RE = re.compile(rb"android\.hardware\.audio\.service")
        if not any(a.startswith("--out") for a in sys.argv[1:]):
            sys.argv += ["--out", "/root/modem/audio_files"]
        if not any(a.startswith("--work") for a in sys.argv[1:]):
            sys.argv += ["--work", "/root/modem/work"]
        rc = ve.main()
        out = sys.argv[sys.argv.index("--out") + 1]
        have = [w for w in ("lib/hw/audio.primary.mt6768.so", "etc/audio_device.xml")
                if os.path.isfile(os.path.join(out, "vendor", w))]
        print("RESULT ccci_extract --audio: %s (ignore the GPS RESULT line above)" % (", ".join(have) or "audio HAL NOT found"))
        sys.exit(0 if len(have) == 2 else 1)
    if not any(a.startswith("--out") for a in sys.argv[1:]):
        sys.argv += ["--out", "/root/modem/vendor_files"]
    if not any(a.startswith("--work") for a in sys.argv[1:]):
        sys.argv += ["--work", "/root/modem/work"]
    rc = ve.main()
    if "--list" in sys.argv:
        sys.exit(rc)
    # vendor_extract.py ends with a GPS verdict ("mnld NOT FOUND", rc 1); ours is about ccci_fsd
    out = sys.argv[sys.argv.index("--out") + 1] if "--out" in sys.argv else "/root/modem/vendor_files"
    want = ["bin/ccci_fsd", "bin/ccci_mdinit", "lib/libccci_util.so"]
    have = [w for w in want if os.path.isfile(os.path.join(out, "vendor", w))]
    print("RESULT ccci_extract: %s of %s found (%s); ignore the GPS RESULT line above"
          % (len(have), len(want), ", ".join(have) or "none"))
    sys.exit(0 if len(have) == len(want) else 1)
