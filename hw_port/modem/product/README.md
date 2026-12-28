# Modem and mobile data: the permanent setup

The modem bring-up (`../stage_b`, `../ccci`, `../tfa`) reached working mobile data in run 19
(2026-12-12): registration, PDN, ccmni0 with traffic both ways. This directory turns it into a
permanent setup.

| File | What |
|---|---|
| `build_boot.sh` | builds `out/boot-hw-perm-modem.img` from the boot image in use plus the modem device tree, with checks (`out/boot.log`) |
| `package.sh` | builds `out/pkg` (+ `out/modem-pkg.tar`) from `../stage_b/out/deploy` and `overlay/` |
| `install.sh` | installs the package on the phone or into an image tree; enables nothing |
| `overlay/` | units, `/etc/default` files, `modem-up`, `modem-down`, `mobile-data-up`, `modem-status` |
| `tests/product_test.sh` | offline test in a trixie container (install, `systemd-analyze verify`, `modem-up` against a fake `stageb.sh`, `modem-status`) |

## The boot image

`boot-hw-perm-modem.img` = the kernel, ramdisk, cmdline and header of `boot-hw-perm.img` (md5
ef5aeafe…, the image in `boot` now) with the tree
`…-hw-perm-modem.dtb` (bd75eb2e…). That tree is byte-identical to the one RAM-booted in modem runs
1 to 19. It only adds lines to the boot tree (sorted-source diff: 105 added, 0 removed):

- two no-map reservations, `modem@ae000000` (128 MiB) and `modem-shared@76000000` (64 MiB), which
  take **192 MiB** of RAM away from Linux whether the modem runs or not;
- the CCCI nodes (`mddriver`, `ccifdriver`, `cldmadriver`, `md-auxadc`, SIM hot-plug EINT nodes,
  `gpio-usage-mapping`, …). No in-tree driver matches any of their compatibles. Only our modules
  in `/usr/local/lib/modem` bind them, and only `stageb.sh start` loads those.

The reservations overlap neither the fixed reservations of the tree (secmon) nor any non-RAM range
of the phone's live memory map. `bootimg_build.sh srv hw-modem` makes the same image (same md5
13f75e34…).

## Services

Nothing is enabled by default. `systemctl enable modem.timer mobile-data.service` turns it on.

- **`modem.timer`** starts **`modem.service`** 150 s after boot. That is after `boot-confirm`
  (40 s), the cameras (75 s) and `hw-up` (95 s), so a modem start that hangs the phone cannot keep
  the boot from being confirmed.
- **`modem.service`** runs `modem-up` (`stageb.sh start` with `/etc/default/modem`; the defaults
  are the run-18/19 settings: RAILS=all PCCIF=arm FSD_MODE=serve).
  - **Guard flag.** `/var/lib/modem/starting` is written before the start and removed after it.
    If a start ever hangs the phone, the next boots skip the modem until the flag is removed by
    hand.
  - **Consent.** It creates the consent files `/run/modem-consent` and `/run/modem-rf-consent`.
    Enabling the timer is the user's standing consent to start the modem and transmit. `ExecStopPost`
    removes them.
  - **READY required.** It succeeds only when the modem reached READY. Otherwise it stops the modem.
  - **One start per boot.** The CCCI modules cannot be unloaded, so there is no `Restart=`, and a
    second start in the same boot is refused.
  - **Stop.** `ExecStop` (`stageb.sh stop`) powers the modem off at shutdown.
- **`mobile-data.service`** (`WantedBy`/`BindsTo`/`After` `modem.service`) runs `mobile_mux.py up`
  with `/etc/default/mobile-data`:
  - APN, SIM slot, route metric 700 (WiFi has 100 and stays preferred), DNS via resolved on the
    ccmni.
  - It restarts on failure, 60 s apart, at most 6 times an hour. It also leaves on purpose (rc 4)
    when the network drops the PDN.
  - Stopping it deactivates the PDN first. It is stopped before the modem at shutdown.
  - **`DNS_ROUTE`** (default 1) lets resolved send any lookup to the operator's DNS. With the
    current SIM, which is a walled garden, set it to 0 to keep lookups on the WiFi DNS while WiFi
    is up.
- **`/run/mobile-data.status`** (JSON) is rewritten every 30 s while data is up. It holds the
  state, operator, access technology, CSQ signal and registration state. It holds no identifiers
  and no cell or area ids.
  - `modem-status` prints it in three forms: plain, `--line` (also a line in `hwstat`), and
    `--waybar` (JSON for a waybar `custom` module).
- **Logs.** `/usr/local/lib/modem/<release>/runs` is a link to `/var/log/modem`. tmpfiles keeps
  14 days.
- **networkd.** `05-ccmni.network` keeps systemd-networkd away from `ccmni*`.

Files live in `/usr/local/lib/modem/<kernel release>/`, not in `/lib/modules`. The device tree has
nodes these modules match, so depmod'ed copies would autoload at boot. A new kernel needs the
modules rebuilt (`../ccci`, `../stage_b/build.sh`). `stageb.sh` checks vermagic before every
start.

The NV copy stays at `/var/lib/modem/nv-copy` (made once by `nvcopy.sh`). The installer checks
that it exists and touches nothing in it. The real NV partitions are set read-only before every
start.

## ModemManager and Phosh

Phosh shows signal and operator only through ModemManager, or oFono. Making ModemManager use our
modem hits three blockers:

1. **ModemManager only adopts ports it finds through udev.** A pty (`/run/mdmux-at`) has no sysfs
   device, so it is never probed.
   - The kernel way to get real per-DLCI ttys is the n_gsm line discipline (`/dev/gsmtty*`), but
     `CONFIG_N_GSM` is off in the running kernel. n_gsm could be built as an out-of-tree module
     from the kernel's own `drivers/tty/n_gsm.c`.
   - Then `mobile_mux.py` would move from its own user-space 27.010 code to n_gsm. That needs a
     new test run.
   - The alternative, `at_tty=1` with ttyC0 given to ModemManager, takes the port that the mux
     needs.
2. **ModemManager always reads identifiers.** Its init sends `AT+CGSN`, `AT+CIMI`, `AT+CCID` and
   `AT+CRSM`, which our hard rule forbids. A proxy would have to refuse them (the pty bridge does).
   How ModemManager behaves without them is untested.
   - The bridge also masks digit runs of 9 or more. That would corrupt SMS PDUs and phone numbers,
     so SMS and calls would need an exception that this rule does not allow.
3. **ModemManager acts on the modem.** It sends enable/disable (`CFUN`), attach and connect
   commands on the same SIM, and these would fight our data session. Data has to stay with
   `mobile-data.service`, so ModemManager would have to be kept passive, which it has no setting
   for.

### The Phosh indicator: `mm-status-shim` (built, not enabled)

`/usr/local/lib/modem-shim/mm-status-shim.py` (`mm-status-shim.service`, policy
`/etc/dbus-1/system.d/mm-status-shim.conf`) is a read-only stand-in for the ModemManager D-Bus API,
fed from `/run/mobile-data.status`. It needs `python3-gi`.

- **What Phosh reads.** Phosh 0.46 (`src/wwan/phosh-wwan-mm.c`, Debian source 0.46.0-3+deb13u1)
  goes through libmm-glib's `MMManager`, an ObjectManager client of `org.freedesktop.ModemManager1`
  at `/org/freedesktop/ModemManager1`. From the first modem object it reads:
  - Modem: `SignalQuality`, `AccessTechnologies`, `UnlockRequired`, `State` and `Sim` (only
    whether the path is `/`);
  - Modem3gpp: `OperatorName`.
  It follows them through PropertiesChanged.
- **What the shim exports.**
  - The manager object, and while the status is fresh (registered or connected, at most 120 s old)
    `Modem/0` (Modem + Modem3gpp) and `SIM/0`.
  - Every property of these interfaces, with the types of ModemManager 1.24's introspection files.
  - `EquipmentIdentifier`, `Imei`, `Imsi`, `SimIdentifier` and `Eid` are empty strings.
  - `OperatorCode` is empty, because the status has no numeric operator.
- **Methods.** `Modem.Enable` and `SetPowerState` answer success and do nothing (modem.service
  runs the modem). The voice methods are below. Every other method (Connect, Command, …) gets an
  error. A stale status removes the modem, except while a call exists.
- **Refusal.** It refuses to start when the `modemmanager` package is installed and
  `ModemManager.service` is not masked (GNOME Calls depends on the package), or when the bus name
  is taken. It conflicts with `ModemManager.service`.

### Calls: GNOME Calls through the shim (run 20, offline tested)

- **What GNOME Calls 48 uses** (`plugins/provider/mm/`): an origin per object with
  `Modem.Voice`; `CreateCall({"number"})`, then `Call.Start` itself for an UNKNOWN outgoing call;
  `Accept`, `Hangup`, `SendDtmf`; `DeleteCall` for every TERMINATED call; `ListCalls` (libmm reads
  the cached `Calls` property) after `CallAdded`; `CallDeleted`; Call `State`, `StateReason`,
  `Direction`, `Number` and `StateChanged`; `CallWaitingQuery` (we answer false). USSD: `Modem3gpp.Ussd` (below). Location,
  SIM IMSI and emergency-number lists are optional and not served.
- **Backend.** `mobile_mux.py` (mobile-data.service) owns SIM2 DLCI 9 for calls (the DLCI of the
  manual `ATD…;` in milestone 1) and serves `/run/mdmux-voice.sock` (root, 0600). The manual AT
  pty `/run/mdmux-at` moved to DLCI 6. Settings: `VOICE_DLCI`, `PTY_DLCI`, `VOICE_IDLE_S` in
  `/etc/default/mobile-data`. Call state comes from `AT+CLCC`, read on every call URC
  (RING, +CRING, +CLIP, +ECPI, NO CARRIER, BUSY, …, from every SIM2 DLCI) and every second during a
  call. Commands: `ATD<num>;`, `ATA`, `ATH` (`AT+CHLD=1x` with two calls), `AT+VTS=`.
- **Safety.** Only `+` and digits, 7 to 15 digits, are dialled; emergency and short numbers (112,
  911, 101 to 104, …), MMI codes and ATDE/ATDER are refused in the shim, in the voice socket and on
  the manual pty. Numbers never appear in full in a log (last two digits only).
- **Incoming calls (run 21).** The voice DLCI gets the stock RIL's call setup (`VOICE_INIT`:
  `AT+CMOD=0`, `ATS0=0`, `AT+CCWA=1`, `AT+CMUT=0`, `AT+CLIP=1`, `AT+CRC=1`, `AT+ECPI=4294967295`,
  `AT+EAIC=2`). With `AT+EAIC=2` the modem announces an incoming call as `+EAIC: <id>,<number>,
  <type>,<mode>,<seq>` and waits for `AT+EAIC=0,<id>,<seq>`; mobile_mux approves at once, then
  RING/+CLIP/+CLCC follow. `VOICE_EAIC=0` in `/etc/default/mobile-data` turns both off.
- **USSD (run 21).** GNOME Calls sends a code that starts with `*` or `#` and ends with `#` through
  `Modem3gpp.Ussd` (`Initiate`, `Respond`, `Cancel`; properties `State`, `NetworkNotification`,
  `NetworkRequest`), never as a call. The shim passes it to the voice socket; mobile_mux sends
  `AT+CUSD=1,"<code>",15` (`AT+CSCS="GSM"`) and falls back to the stock RIL's
  `AT+ECUSD=2,1,"<UCS2 hex>",72,""` (`AT+CSCS="UCS2"`, back to GSM afterwards) when the modem
  answers ERROR or `+CUSD: 4`; `USSD_MODE=ecusd` uses the stock way only. The `+CUSD` text is
  decoded by its data coding scheme (GSM 7-bit as text, UCS2 and 8-bit hex). Network-initiated
  USSD becomes `NetworkNotification` / `NetworkRequest`. Refused: `*#06#` (IMEI), PIN/PUK changes
  (`**04*` …) and call barring codes (passwords). Reply texts are not logged by the shim or on
  mobile_mux's stdout; the AT log masks digit runs of 9 or more. The D-Bus policy allows USSD to
  root and the group `dialout`. Console test: `modem-call ussd '*100#'`.
- **Hang up.** An `OK` is not trusted: `AT+CLCC` must stop listing the call. Order: `AT+CHLD=1x`
  (two calls), `ATH`, `AT+CHLD=0` (ringing or waiting), `AT+CHLD=1x`. When mobile-data stops with a
  call up, the call is hung up first. While an `ATD` is pending nothing else is sent on DLCI 9.
- **Test tool.** `modem-call list|dial|answer|hangup [idx]|hangup-all|dtmf <t>|watch [s]|ussd <code>|
  ussd-reply <text>|ussd-cancel` (root)
  talks to the socket directly; `dial` reads the number from stdin; output masks numbers.
- **Who may call.** The D-Bus policy allows the voice methods to root and the group `dialout`.
  The phone user must be in it.
- **Lifecycle.** A PDN loss during a call is acted on (restart, rc 4) only after the call. If
  mobile-data stops, the shim marks open calls terminated.
- **Audio** (run 21): `mdspeech.service` (`/etc/default/mdspeech`: MODE listen|serve|on,
  OUT auto|speaker|earpiece, RATE 48) answers `/dev/ccci_aud` as the stock HAL does and, during a call,
  sets the PCM 2 <-> codec route, holds the `Hostless_Speech` PCM (hw:<card>,7) running
  (`mdsphpcm`) and sends SPH_ON; at the end SPH_OFF and the old mixer values back. Needs the
  kernel with `../ccci/patches/0001-0003` (`build_kernel_sph.sh`, `build_boot_sph.sh` ->
  `out/boot-hw-perm-modem-sph.img`). See `../ccci/NOTES.md`, "Call audio".
- **Data icon.** Phosh takes "data enabled" from NetworkManager, not from ModemManager. Without
  NetworkManager the icon is the "no data" variant of the signal bars.

`tests/mm_shim_test.sh` reads the shim through libmm-glib (gir1.2-modemmanager-1.0), the way Phosh
does, on a private session bus. It also checks the policy file on a system bus, read by a non-root
user. Its voice part runs `tests/mm_voice_client.py` (the GNOME Calls call sequence through
libmm-glib) against `tests/fake_voice.py` (the socket protocol), and checks that the voice methods
need the group `dialout`.

The udev rule draft `../stage_b/mm/77-mm-mtk-ccci-merlin.rules` is **not** installed.
