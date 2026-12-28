#!/usr/bin/env python3
"""
Redmi Note 9 (merlin, MT6768) — Native Framebuffer Touch Server Console UI
- Direct /dev/fb0 (1080x2340, 32-bit BGRX) rendering via Pillow (zero X11/Wayland)
- Native kernel evdev multitouch (/dev/input/event4 spi0.0) + hardware KEY_POWER (/dev/input/event1)
- Backlight-only sleep via ktd3137-backlight (never blanks fb0 so in-cell touch stays ready)
- 0% CPU when screen is OFF (pure select() wakeup on KEY_POWER), auto-sleep after 90s idle
- Tab 1: Live Dashboard (8 CPU cores + MHz + temp, RAM/Swap, eMMC, GPU Mali-G52 MC2,
         Battery/SMB1351 charger, WiFi/IP, services docker/sshd/modem/wifi,
         Touch buttons: Terminal, Reconnect WiFi, Screen Off, Reboot, Power Off)
- Tab 2: Interactive bash PTY terminal (pyte VT100/ANSI) + full 1080p touch QWERTY/Symbols keyboard
"""

import fcntl
import glob
import mmap
import os
import pty
import pwd
import select
import signal
import struct
import subprocess
import sys
import termios
import threading
import time

import pyte
from PIL import Image, ImageDraw, ImageFont

# ---------------------------------------------------------------------------
# Hardware constants (Redmi Note 9: 1080x2340 FullHD+)
# ---------------------------------------------------------------------------
W, H = 1080, 2340
FB_PATH = "/dev/fb0"
TTY_PATH = "/dev/tty1"
BL_PATH = "/sys/class/backlight/ktd3137-backlight/brightness"
WAKE_BRIGHTNESS = 400
AUTO_SLEEP_SECS = 90
LONG_PRESS_SECS = 3.5

# Linux ioctl & evdev constants
KDSETMODE = 0x4B3A
KD_TEXT = 0x00
KD_GRAPHICS = 0x01

EV_SYN = 0x00
EV_KEY = 0x01
EV_ABS = 0x03
KEY_POWER = 116
BTN_TOUCH = 0x14A
ABS_X = 0x00
ABS_Y = 0x01
ABS_MT_SLOT = 0x2F
ABS_MT_POSITION_X = 0x35
ABS_MT_POSITION_Y = 0x36
ABS_MT_TRACKING_ID = 0x39

INPUT_EVENT_FMT = "llHHi"
INPUT_EVENT_SIZE = struct.calcsize(INPUT_EVENT_FMT)

# ---------------------------------------------------------------------------
# Color palette (Dark NOC Industrial — identical to HOTWAV UI)
# ---------------------------------------------------------------------------
C_BG = (11, 15, 23)
C_CARD = (19, 26, 38)
C_CARD_ALT = (24, 33, 49)
C_BORDER = (36, 49, 71)
C_TEXT = (232, 239, 249)
C_MUTED = (128, 146, 174)
C_DIM = (84, 99, 124)
C_BLUE = (56, 189, 248)
C_BLUE_DK = (20, 56, 84)
C_GREEN = (34, 197, 94)
C_GREEN_DK = (18, 61, 38)
C_AMBER = (245, 158, 11)
C_AMBER_DK = (74, 48, 14)
C_RED = (239, 68, 68)
C_RED_DK = (76, 22, 28)
C_PURPLE = (168, 85, 247)
C_TRACK = (30, 41, 59)
C_KEY = (30, 40, 56)
C_KEY_SPEC = (41, 55, 77)
C_TERM_BG = (8, 12, 18)

ANSI_COLORS = {
    "default": (226, 234, 245),
    "black": (30, 41, 59),
    "red": (248, 113, 113),
    "green": (74, 222, 128),
    "brown": (251, 191, 36),
    "yellow": (253, 224, 71),
    "blue": (96, 165, 250),
    "magenta": (192, 132, 252),
    "cyan": (34, 211, 238),
    "white": (241, 245, 249),
    "brightblack": (100, 116, 139),
    "brightred": (252, 165, 165),
    "brightgreen": (134, 239, 172),
    "brightyellow": (254, 240, 138),
    "brightblue": (147, 197, 253),
    "brightmagenta": (216, 180, 254),
    "brightcyan": (103, 232, 249),
    "brightwhite": (255, 255, 255),
}


def load_fonts():
    sans = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"
    sans_b = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
    mono = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"
    mono_b = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf"
    return {
        "title": ImageFont.truetype(sans_b, 38),
        "h2": ImageFont.truetype(sans_b, 29),
        "body": ImageFont.truetype(sans, 28),
        "body_b": ImageFont.truetype(sans_b, 28),
        "small": ImageFont.truetype(sans, 24),
        "small_b": ImageFont.truetype(sans_b, 24),
        "tiny": ImageFont.truetype(sans, 21),
        "big": ImageFont.truetype(sans_b, 54),
        "btn": ImageFont.truetype(sans_b, 31),
        "key": ImageFont.truetype(sans_b, 35),
        "key_sm": ImageFont.truetype(sans_b, 25),
        "mono": ImageFont.truetype(mono, 26),
        "mono_sm": ImageFont.truetype(mono, 23),
        "mono_b": ImageFont.truetype(mono_b, 26),
    }


# ---------------------------------------------------------------------------
# Hardware input / display helpers
# ---------------------------------------------------------------------------
def find_input_dev(name_substr, fallback):
    for p in sorted(glob.glob("/sys/class/input/event*/device/name")):
        try:
            if name_substr in open(p).read().strip():
                ev = os.path.basename(os.path.dirname(os.path.dirname(p)))
                return f"/dev/input/{ev}"
        except OSError:
            pass
    return fallback


class EvdevTouch:
    """Reads native Linux evdev multitouch events from /dev/input/event4."""

    def __init__(self, dev_path):
        self.dev_path = dev_path
        self.fd = os.open(dev_path, os.O_RDONLY | os.O_NONBLOCK)
        self.x = 0
        self.y = 0
        self.down = False
        self._pending_down = False
        self._pending_up = False
        self._slot = 0

    def drain(self):
        """Consume queued evdev packets and return list of ('down'|'up', x, y)."""
        events = []
        while True:
            try:
                raw = os.read(self.fd, INPUT_EVENT_SIZE * 32)
                if not raw:
                    break
                for off in range(0, len(raw) - INPUT_EVENT_SIZE + 1, INPUT_EVENT_SIZE):
                    _, _, et, code, val = struct.unpack_from(INPUT_EVENT_FMT, raw, off)
                    if et == EV_ABS:
                        if code == ABS_MT_SLOT:
                            self._slot = val
                        elif self._slot == 0:
                            if code in (ABS_MT_POSITION_X, ABS_X):
                                self.x = max(0, min(W - 1, val))
                            elif code in (ABS_MT_POSITION_Y, ABS_Y):
                                self.y = max(0, min(H - 1, val))
                            elif code == ABS_MT_TRACKING_ID:
                                if val >= 0 and not self.down:
                                    self._pending_down = True
                                elif val < 0 and self.down:
                                    self._pending_up = True
                    elif et == EV_KEY and code == BTN_TOUCH:
                        if val == 1 and not self.down:
                            self._pending_down = True
                        elif val == 0 and self.down:
                            self._pending_up = True
                    elif et == EV_SYN and code == 0:
                        if self._pending_down:
                            self.down = True
                            self._pending_down = False
                            events.append(("down", self.x, self.y))
                        elif self._pending_up:
                            self.down = False
                            self._pending_up = False
                            events.append(("up", self.x, self.y))
            except BlockingIOError:
                break
        return events

    def flush(self):
        self.drain()
        self.down = False
        self._pending_down = False
        self._pending_up = False

    def close(self):
        os.close(self.fd)


def screen_is_on():
    try:
        return int(open(BL_PATH).read().strip()) > 0
    except OSError:
        return False


def screen_set(on: bool, level: int = WAKE_BRIGHTNESS):
    try:
        # Backlight only (do NOT blank fb0 so in-cell touch stays ready on Redmi)
        open(BL_PATH, "w").write(str(level if on else 0))
    except OSError:
        pass


def set_tty_graphics(enable: bool):
    try:
        fd = os.open(TTY_PATH, os.O_RDWR)
        fcntl.ioctl(fd, KDSETMODE, KD_GRAPHICS if enable else KD_TEXT)
        os.close(fd)
    except OSError:
        pass


class Framebuffer:
    def __init__(self, path=FB_PATH):
        self.fd = os.open(path, os.O_RDWR)
        self.size = W * H * 4
        self.mm = mmap.mmap(self.fd, self.size, mmap.MAP_SHARED, mmap.PROT_WRITE | mmap.PROT_READ)

    def blit(self, img: Image.Image):
        raw = img.convert("RGB").tobytes("raw", "BGRX")
        self.mm.seek(0)
        self.mm.write(raw)

    def close(self):
        self.mm.close()
        os.close(self.fd)


# ---------------------------------------------------------------------------
# Telemetry Collector (MT6768 / Redmi Note 9)
# ---------------------------------------------------------------------------
class Telemetry:
    def __init__(self):
        self.prev_cpu = {}
        self.prev_gpu = None
        self.last_slow = 0.0
        self.slow_cache = {
            "docker_up": 0,
            "docker_tot": 0,
            "wifi_ssid": "",
            "wifi_ip": "",
            "wifi_sig": "",
            "lte_state": "standby",
            "procs": {},
        }
        self.data = {}
        self.refresh(force_slow=True)

    def _read(self, path, default=""):
        try:
            return open(path).read().strip()
        except OSError:
            return default

    def _cpu_usage(self):
        cur = {}
        usages = {}
        for line in self._read("/proc/stat").splitlines():
            if not line.startswith("cpu"):
                continue
            parts = line.split()
            name = parts[0]
            if name == "cpu" or name[3:].isdigit():
                vals = [int(x) for x in parts[1:8]]
                idle = vals[3] + vals[4]
                total = sum(vals)
                cur[name] = (idle, total)
                if name in self.prev_cpu:
                    pi, pt = self.prev_cpu[name]
                    dt = total - pt
                    di = idle - pi
                    usages[name] = max(0.0, min(100.0, 100.0 * (dt - di) / dt)) if dt > 0 else 0.0
                else:
                    usages[name] = 0.0
        self.prev_cpu = cur
        return usages

    def _slow_refresh(self):
        c = dict(self.slow_cache)
        # WiFi SSID + signal via nmcli
        try:
            out = subprocess.check_output(
                ["nmcli", "-t", "-f", "ACTIVE,SSID,FREQ,SIGNAL", "dev", "wifi"],
                text=True, timeout=2.0, stderr=subprocess.DEVNULL,
            )
            ssid, sig = "", ""
            for l in out.splitlines():
                if l.startswith("yes:"):
                    parts = l.split(":")
                    if len(parts) >= 4:
                        ssid = parts[1]
                        sig = f"({parts[2]}, {parts[3]}%)"
                    break
            c["wifi_ssid"] = ssid
            c["wifi_sig"] = sig
        except Exception:
            pass
        if not c["wifi_ssid"]:
            try:
                out = subprocess.check_output(["nmcli", "-t", "-f", "GENERAL.CONNECTION", "dev", "show", "wlan0"], text=True, timeout=1.5)
                for l in out.splitlines():
                    if ":" in l:
                        val = l.split(":", 1)[1].strip()
                        if val and val != "--":
                            c["wifi_ssid"] = val
            except Exception:
                pass

        try:
            out = subprocess.check_output(["ip", "-4", "-br", "addr", "show", "wlan0"], text=True, timeout=1.5)
            parts = out.split()
            c["wifi_ip"] = parts[2].split("/")[0] if len(parts) >= 3 else ""
        except Exception:
            c["wifi_ip"] = ""

        # Modem status
        try:
            st = subprocess.run(["systemctl", "is-active", "modem.service"], text=True, capture_output=True, timeout=1.5).stdout.strip()
            c["lte_state"] = "active" if st == "active" else "standby"
        except Exception:
            c["lte_state"] = "standby"

        # Docker count
        try:
            out = subprocess.check_output(["docker", "ps", "-a", "--format", "{{.Status}}"], text=True, timeout=2.0, stderr=subprocess.DEVNULL)
            lines = [l for l in out.splitlines() if l.strip()]
            c["docker_tot"] = len(lines)
            c["docker_up"] = sum(1 for l in lines if l.startswith("Up"))
        except Exception:
            pass

        # Key native services on Redmi
        procs = {}
        try:
            out = subprocess.check_output(["ps", "-eo", "args"], text=True, timeout=1.5)
            procs["docker"] = "dockerd" in out
            procs["sshd"] = "sshd" in out
            procs["modem"] = (c["lte_state"] == "active")
            procs["nm"] = "NetworkManager" in out
        except Exception:
            pass
        c["procs"] = procs
        self.slow_cache = c

    def refresh(self, force_slow=False):
        now = time.monotonic()
        if force_slow or now - self.last_slow > 4.0:
            self.last_slow = now
            self._slow_refresh()

        usages = self._cpu_usage()
        freqs = []
        for i in range(8):
            f = self._read(f"/sys/devices/system/cpu/cpu{i}/cpufreq/scaling_cur_freq", "0")
            freqs.append(int(f) // 1000 if f.isdigit() else 0)

        # Thermal
        temps = {}
        for z in sorted(glob.glob("/sys/class/thermal/thermal_zone*")):
            t = self._read(f"{z}/type")
            v = self._read(f"{z}/temp", "0")
            if t and v.lstrip("-").isdigit():
                temps[t] = int(v) / 1000.0
        cpu_temp = max(
            temps.get("a75-cluster-thermal", 0.0),
            temps.get("a55-cluster-thermal", 0.0),
            temps.get("soc-thermal", 0.0),
        )
        gpu_temp = temps.get("gpu-thermal", cpu_temp)
        bat_temp = temps.get("battery-thermal", 0.0)

        # Memory
        mem = {}
        for l in self._read("/proc/meminfo").splitlines():
            k, rest = l.split(":", 1)
            mem[k] = int(rest.strip().split()[0])
        mem_tot = mem.get("MemTotal", 1) / 1048576.0
        mem_avail = mem.get("MemAvailable", 0) / 1048576.0
        mem_used = max(0.0, mem_tot - mem_avail)
        swp_tot = mem.get("SwapTotal", 0) / 1048576.0
        swp_used = max(0.0, swp_tot - mem.get("SwapFree", 0) / 1048576.0)

        # Disk
        st = os.statvfs("/")
        d_tot = (st.f_blocks * st.f_frsize) / (1024 ** 3)
        d_free = (st.f_bavail * st.f_frsize) / (1024 ** 3)
        d_used = d_tot - (st.f_bfree * st.f_frsize) / (1024 ** 3)

        # GPU (13040000.gpu, panfrost on card0)
        g_cur = int(self._read("/sys/class/devfreq/13040000.gpu/cur_freq", "299000000")) // 1_000_000
        g_max = int(self._read("/sys/class/devfreq/13040000.gpu/max_freq", "1000000000")) // 1_000_000
        g_state = self._read("/sys/class/drm/card0/device/power/runtime_status", "idle")
        g_act = int(self._read("/sys/class/drm/card0/device/power/runtime_active_time", "0") or "0")
        g_sus = int(self._read("/sys/class/drm/card0/device/power/runtime_suspended_time", "0") or "0")
        g_util = 0.0
        if self.prev_gpu is not None:
            pa, ps = self.prev_gpu
            da = g_act - pa
            dt = da + (g_sus - ps)
            if dt > 0:
                g_util = max(0.0, min(100.0, 100.0 * da / dt))
        self.prev_gpu = (g_act, g_sus)

        # Battery (mt6358-battery + smb1351-usb)
        bat_dir = "/sys/class/power_supply/mt6358-battery"
        usb_dir = "/sys/class/power_supply/smb1351-usb"
        bat_pct = int(self._read(f"{bat_dir}/capacity", "0") or "0")
        bat_uv = int(self._read(f"{bat_dir}/voltage_now", "0") or "0")
        bat_ua = int(self._read(f"{bat_dir}/current_now", "0") or "0")
        bat_st = self._read(f"{bat_dir}/status", "Unknown")
        usb_on = self._read(f"{usb_dir}/online", "0") == "1"
        icl_ua = int(self._read(f"{usb_dir}/input_current_limit", "0") or "0")
        flt_uv = int(self._read(f"{usb_dir}/constant_charge_voltage", "0") or "0")
        bat_v = bat_uv / 1_000_000.0
        bat_ma = bat_ua / 1000.0
        flt_v = flt_uv / 1_000_000.0
        if usb_on and flt_uv <= 4150000 and abs(bat_ma) < 80:
            chg_state = f"{flt_v:.2f}V CARE HOLD"
        else:
            chg_state = bat_st.upper() if bat_st else ("CHARGING" if usb_on else "DISCHARGING")
        chg_sub = f"SMB1351 {flt_v:.2f}V · {icl_ua // 1000}mA · {bat_temp:.0f}°C" if (usb_on and flt_uv) else f"SMB1351 {flt_v:.2f}V · bat {bat_temp:.0f}°C"

        # Uptime & Load
        up_s = int(float(self._read("/proc/uptime", "0").split()[0]))
        up_d, rem = divmod(up_s, 86400)
        up_h, rem = divmod(rem, 3600)
        up_m = rem // 60
        up_str = f"{up_d}d {up_h}h {up_m}m" if up_d else f"{up_h}h {up_m:02d}m"
        load = " ".join(self._read("/proc/loadavg", "0 0 0").split()[:3])

        self.data = {
            "time": time.strftime("%H:%M:%S"),
            "uptime": up_str,
            "load": load,
            "cpu_total": usages.get("cpu", 0.0),
            "cores": [usages.get(f"cpu{i}", 0.0) for i in range(8)],
            "freqs": freqs,
            "cpu_temp": cpu_temp,
            "gpu_temp": gpu_temp,
            "gpu_cur": g_cur,
            "gpu_max": g_max,
            "gpu_util": g_util,
            "gpu_state": g_state,
            "mem_used": mem_used,
            "mem_tot": mem_tot,
            "mem_avail": mem_avail,
            "swp_used": swp_used,
            "swp_tot": swp_tot,
            "disk_used": d_used,
            "disk_tot": d_tot,
            "disk_free": d_free,
            "bat_pct": bat_pct,
            "bat_v": bat_v,
            "bat_ma": bat_ma,
            "chg_state": chg_state,
            "chg_sub": chg_sub,
            **self.slow_cache,
        }
        return self.data


# ---------------------------------------------------------------------------
# Embedded PTY Terminal (pyte + real bash)
# ---------------------------------------------------------------------------
class EmbeddedTerminal:
    COLS = 64
    ROWS = 34

    def __init__(self, username=None):
        self.username = username or os.environ.get("UI_USER", "root")
        self.screen = pyte.Screen(self.COLS, self.ROWS)
        self.stream = pyte.ByteStream(self.screen)
        self.master_fd = None
        self.child_pid = None
        self.dirty = True

    def ensure_started(self):
        if self.master_fd is not None:
            try:
                pid, _ = os.waitpid(self.child_pid, os.WNOHANG)
                if pid == 0:
                    return
            except ChildProcessError:
                pass
            self.close()

        pid, fd = pty.fork()
        if pid == 0:
            try:
                pw = pwd.getpwnam(self.username)
                os.initgroups(pw.pw_name, pw.pw_gid)
                os.setgid(pw.pw_gid)
                os.setuid(pw.pw_uid)
                os.chdir(pw.pw_dir)
                env = {
                    "HOME": pw.pw_dir,
                    "USER": pw.pw_name,
                    "LOGNAME": pw.pw_name,
                    "SHELL": "/bin/bash",
                    "TERM": "xterm-256color",
                    "PATH": "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin",
                    "LANG": "C.UTF-8",
                }
            except KeyError:
                env = dict(os.environ, TERM="xterm-256color")
            os.execvpe("/bin/bash", ["-bash"], env)
        else:
            self.child_pid = pid
            self.master_fd = fd
            winsize = struct.pack("HHHH", self.ROWS, self.COLS, 0, 0)
            fcntl.ioctl(fd, termios.TIOCSWINSZ, winsize)
            fl = fcntl.fcntl(fd, fcntl.F_GETFL)
            fcntl.fcntl(fd, fcntl.F_SETFL, fl | os.O_NONBLOCK)
            self.dirty = True

    def pump(self):
        if self.master_fd is None:
            return False
        got = False
        for _ in range(16):
            r, _, _ = select.select([self.master_fd], [], [], 0)
            if not r:
                break
            try:
                data = os.read(self.master_fd, 4096)
                if not data:
                    self.close()
                    self.ensure_started()
                    break
                self.stream.feed(data)
                got = True
                self.dirty = True
            except OSError:
                break
        return got

    def write(self, data: bytes):
        self.ensure_started()
        try:
            os.write(self.master_fd, data)
            self.dirty = True
        except OSError:
            pass

    def close(self):
        if self.master_fd is not None:
            try:
                os.close(self.master_fd)
            except OSError:
                pass
            self.master_fd = None
        if self.child_pid is not None:
            try:
                os.kill(self.child_pid, signal.SIGHUP)
            except OSError:
                pass
            self.child_pid = None


# ---------------------------------------------------------------------------
# UI Renderer & Touch Router (1080x2340 FullHD+)
# ---------------------------------------------------------------------------
class MerlinUI:
    def __init__(self):
        self.fonts = load_fonts()
        self.fb = Framebuffer()
        self.touch_dev = find_input_dev("spi0.0", "/dev/input/event4")
        self.key_dev = find_input_dev("mtk-pmic-keys", "/dev/input/event1")
        self.touch = EvdevTouch(self.touch_dev)
        self.tel = Telemetry()
        self.term = EmbeddedTerminal()
        self.tab = "dash"
        self.confirm = None
        self.toast = ""
        self.toast_until = 0.0
        self.shift = False
        self.ctrl = False
        self.sym = False
        self.pressed_id = None
        self.buttons = []
        self.wifi_busy = False

    def set_toast(self, msg, secs=3.0):
        self.toast = msg
        self.toast_until = time.monotonic() + secs

    def _bar(self, d, x, y, w, h, pct, fg, bg=C_TRACK):
        r = h // 2
        d.rounded_rectangle([x, y, x + w, y + h], radius=r, fill=bg)
        fw = int(w * max(0.0, min(100.0, pct)) / 100.0)
        if fw > 3:
            d.rounded_rectangle([x, y, x + max(fw, h), y + h], radius=r, fill=fg)

    def _pct_color(self, pct):
        if pct >= 85:
            return C_RED
        if pct >= 60:
            return C_AMBER
        return C_BLUE

    def _btn(self, d, x1, y1, x2, y2, label, bid, cb, fill=C_CARD_ALT, border=C_BORDER, text_c=C_TEXT, font_k="btn", radius=20):
        is_p = (self.pressed_id == bid)
        f_col = C_BLUE if is_p else fill
        t_col = C_BG if is_p else text_c
        d.rounded_rectangle([x1, y1, x2, y2], radius=radius, fill=f_col, outline=border, width=3)
        f = self.fonts[font_k]
        bb = d.textbbox((0, 0), label, font=f)
        tw, th = bb[2] - bb[0], bb[3] - bb[1]
        d.text(((x1 + x2 - tw) // 2, (y1 + y2 - th) // 2 - bb[1]), label, font=f, fill=t_col)
        self.buttons.append((x1, y1, x2, y2, bid, cb))

    def _draw_header(self, d, t):
        # Top safe area y=0..72 for punch-hole camera & rounded corners
        y = 74
        d.text((32, y), "REDMI NOTE 9", font=self.fonts["title"], fill=C_TEXT)
        d.text((32, y + 48), f"up {t['uptime']}  ·  load {t['load']}", font=self.fonts["tiny"], fill=C_MUTED)

        clk = t["time"]
        bb = d.textbbox((0, 0), clk, font=self.fonts["title"])
        d.text((W - 32 - (bb[2] - bb[0]), y), clk, font=self.fonts["title"], fill=C_BLUE)

        wtxt = t["wifi_ip"] if t["wifi_ip"] else "NO WIFI"
        wcol = C_GREEN if t["wifi_ip"] else C_RED
        bb2 = d.textbbox((0, 0), wtxt, font=self.fonts["small_b"])
        d.text((W - 32 - (bb2[2] - bb2[0]), y + 46), wtxt, font=self.fonts["small_b"], fill=wcol)

        # Tab bar y=162..234
        ty1, ty2 = 162, 234
        self._btn(
            d, 30, ty1, 528, ty2, "DASHBOARD", "tab_dash",
            lambda: self._switch_tab("dash"),
            fill=C_BLUE_DK if self.tab == "dash" else C_CARD,
            border=C_BLUE if self.tab == "dash" else C_BORDER,
            text_c=C_BLUE if self.tab == "dash" else C_MUTED,
            font_k="h2", radius=18,
        )
        self._btn(
            d, 552, ty1, 1050, ty2, ">_ TERMINAL", "tab_term",
            lambda: self._switch_tab("term"),
            fill=C_BLUE_DK if self.tab == "term" else C_CARD,
            border=C_BLUE if self.tab == "term" else C_BORDER,
            text_c=C_BLUE if self.tab == "term" else C_MUTED,
            font_k="h2", radius=18,
        )

    def _switch_tab(self, tab):
        self.tab = tab
        if tab == "term":
            self.term.ensure_started()

    def _reconnect_wifi(self):
        if self.wifi_busy:
            return
        self.wifi_busy = True
        self.set_toast("Scanning & reconnecting WiFi...", 5.0)

        def worker():
            try:
                subprocess.run(["nmcli", "dev", "wifi", "rescan"], timeout=10, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                subprocess.run(["nmcli", "dev", "connect", "wlan0"], timeout=15, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                self.tel.refresh(force_slow=True)
                ssid = self.tel.data.get("wifi_ssid") or "none"
                ip = self.tel.data.get("wifi_ip") or "-"
                self.set_toast(f"WiFi: {ssid} ({ip})", 4.0)
            except Exception as e:
                self.set_toast(f"WiFi err: {e}", 3.5)
            finally:
                self.wifi_busy = False

        threading.Thread(target=worker, daemon=True).start()

    def _draw_dashboard(self, d, t):
        # 1. CPU CARD (y=256..672)
        cx1, cy1, cx2, cy2 = 30, 256, 1050, 672
        d.rounded_rectangle([cx1, cy1, cx2, cy2], radius=24, fill=C_CARD, outline=C_BORDER, width=3)
        d.text((56, cy1 + 20), f"CPU  {t['cpu_total']:.0f}%", font=self.fonts["h2"], fill=C_TEXT)
        t_col = C_RED if t["cpu_temp"] >= 68 else (C_AMBER if t["cpu_temp"] >= 55 else C_GREEN)
        t_str = f"SoC {t['cpu_temp']:.0f}°C  ·  MT6768 8-Core"
        bb = d.textbbox((0, 0), t_str, font=self.fonts["small_b"])
        d.text((cx2 - 26 - (bb[2] - bb[0]), cy1 + 24), t_str, font=self.fonts["small_b"], fill=t_col)

        for i in range(8):
            col = i // 4
            row = i % 4
            bx = 56 + col * 498
            by = cy1 + 82 + row * 79
            pct = t["cores"][i]
            mhz = t["freqs"][i]
            tag = "A75" if i >= 6 else "A55"
            d.text((bx, by), f"C{i} {tag}", font=self.fonts["small_b"], fill=C_BLUE if i >= 6 else C_MUTED)
            mstr = f"{pct:4.0f}%  {mhz:4d}MHz"
            bb = d.textbbox((0, 0), mstr, font=self.fonts["mono_sm"])
            d.text((bx + 468 - (bb[2] - bb[0]), by), mstr, font=self.fonts["mono_sm"], fill=C_TEXT)
            self._bar(d, bx, by + 36, 468, 20, pct, C_PURPLE if i >= 6 else self._pct_color(pct))

        # 2. RAM & eMMC CARD (y=696..982)
        ry1, ry2 = 696, 982
        d.rounded_rectangle([30, ry1, 1050, ry2], radius=24, fill=C_CARD, outline=C_BORDER, width=3)
        ram_pct = 100.0 * t["mem_used"] / max(t["mem_tot"], 0.1)
        d.text((56, ry1 + 20), "MEMORY", font=self.fonts["h2"], fill=C_TEXT)
        rstr = f"{t['mem_used']:.2f} / {t['mem_tot']:.2f} GiB  ({t['mem_avail']:.2f}G free)"
        bb = d.textbbox((0, 0), rstr, font=self.fonts["small_b"])
        d.text((1024 - (bb[2] - bb[0]), ry1 + 24), rstr, font=self.fonts["small_b"], fill=C_GREEN if ram_pct < 75 else C_AMBER)
        self._bar(d, 56, ry1 + 70, 968, 26, ram_pct, C_GREEN if ram_pct < 75 else C_AMBER)
        d.text((56, ry1 + 108), f"Swap (zram): {t['swp_used']:.2f} / {t['swp_tot']:.2f} GiB", font=self.fonts["tiny"], fill=C_MUTED)

        dsk_pct = 100.0 * t["disk_used"] / max(t["disk_tot"], 0.1)
        d.text((56, ry1 + 160), "eMMC 5.1 DISK", font=self.fonts["h2"], fill=C_TEXT)
        dstr = f"{t['disk_used']:.1f} / {t['disk_tot']:.0f} GiB  ({t['disk_free']:.0f}G free)"
        bb = d.textbbox((0, 0), dstr, font=self.fonts["small_b"])
        d.text((1024 - (bb[2] - bb[0]), ry1 + 164), dstr, font=self.fonts["small_b"], fill=C_TEXT)
        self._bar(d, 56, ry1 + 210, 968, 26, dsk_pct, C_BLUE)

        # 3. GPU & BATTERY SPLIT CARDS (y=1006..1380)
        gy1, gy2 = 1006, 1380
        # GPU left
        d.rounded_rectangle([30, gy1, 528, gy2], radius=24, fill=C_CARD, outline=C_BORDER, width=3)
        d.text((56, gy1 + 20), "GPU Mali-G52", font=self.fonts["h2"], fill=C_TEXT)
        d.text((56, gy1 + 76), f"{t['gpu_cur']} MHz", font=self.fonts["big"], fill=C_PURPLE)
        d.text((56, gy1 + 152), f"Max {t['gpu_max']} MHz  ·  {t['gpu_temp']:.0f}°C", font=self.fonts["small"], fill=C_MUTED)
        d.text((56, gy1 + 198), f"Load: {t['gpu_util']:.0f}%  ({t['gpu_state']})", font=self.fonts["small_b"], fill=C_TEXT)
        self._bar(d, 56, gy1 + 244, 444, 24, t["gpu_util"], C_PURPLE)
        d.text((56, gy1 + 292), "devfreq: simple_ondemand", font=self.fonts["tiny"], fill=C_DIM)

        # BATTERY right
        d.rounded_rectangle([552, gy1, 1050, gy2], radius=24, fill=C_CARD, outline=C_BORDER, width=3)
        d.text((578, gy1 + 20), "POWER & BATTERY", font=self.fonts["h2"], fill=C_TEXT)
        bcol = C_GREEN if t["bat_pct"] >= 35 else (C_AMBER if t["bat_pct"] >= 18 else C_RED)
        d.text((578, gy1 + 76), f"{t['bat_pct']}%", font=self.fonts["big"], fill=bcol)
        d.text((742, gy1 + 88), f"{t['bat_v']:.3f} V", font=self.fonts["h2"], fill=C_TEXT)
        d.text((742, gy1 + 126), f"{t['bat_ma']:+.0f} mA", font=self.fonts["small_b"], fill=C_BLUE if t["bat_ma"] >= -15 else C_AMBER)
        self._bar(d, 578, gy1 + 184, 444, 26, t["bat_pct"], bcol)
        st_col = C_GREEN if ("CARE" in t["chg_state"] or t["chg_state"] in ("CHARGING", "FULL", "NOT CHARGING")) else C_AMBER
        d.rounded_rectangle([578, gy1 + 234, 1022, gy1 + 288], radius=14, fill=C_GREEN_DK if st_col == C_GREEN else C_AMBER_DK)
        bb = d.textbbox((0, 0), t["chg_state"], font=self.fonts["small_b"])
        d.text((578 + (444 - (bb[2] - bb[0])) // 2, gy1 + 246), t["chg_state"], font=self.fonts["small_b"], fill=st_col)
        d.text((578, gy1 + 306), t["chg_sub"], font=self.fonts["tiny"], fill=C_DIM)

        # 4. NETWORK & SERVICES CARD (y=1404..1740)
        ny1, ny2 = 1404, 1740
        d.rounded_rectangle([30, ny1, 1050, ny2], radius=24, fill=C_CARD, outline=C_BORDER, width=3)
        d.text((56, ny1 + 20), "NETWORK & SERVICES", font=self.fonts["h2"], fill=C_TEXT)
        ssid = t["wifi_ssid"] or "Disconnected"
        d.text((56, ny1 + 72), f"WiFi:  {ssid}  {t['wifi_sig']}", font=self.fonts["body"], fill=C_GREEN if t["wifi_ip"] else C_RED)
        d.text((56, ny1 + 116), f"IPv4:  {t['wifi_ip'] or '-'}   |   Modem: {t['lte_state']}", font=self.fonts["small"], fill=C_TEXT)
        doc_str = f"Docker:  {t['docker_up']}/{t['docker_tot']} containers UP" if t["docker_tot"] else "Docker:  daemon ready (0 containers)"
        d.text((56, ny1 + 170), doc_str, font=self.fonts["body_b"], fill=C_GREEN if t["procs"].get("docker") else C_AMBER)

        px = 56
        for name, label in [("docker", "docker"), ("sshd", "sshd"), ("modem", "modem"), ("nm", "wifi")]:
            ok = t["procs"].get(name, False)
            pw = 228
            d.rounded_rectangle([px, ny1 + 228, px + pw, ny1 + 294], radius=14, fill=C_GREEN_DK if ok else C_RED_DK, outline=C_GREEN if ok else C_RED, width=2)
            txt = f"● {label}" if ok else f"× {label}"
            bb = d.textbbox((0, 0), txt, font=self.fonts["small_b"])
            d.text((px + (pw - (bb[2] - bb[0])) // 2, ny1 + 247), txt, font=self.fonts["small_b"], fill=C_GREEN if ok else C_RED)
            px += pw + 18

        # 5. ACTION BUTTONS DOCK (y=1784..2168)
        self._btn(
            d, 30, 1784, 528, 1904, ">_ Open Terminal", "btn_term",
            lambda: self._switch_tab("term"),
            fill=C_BLUE_DK, border=C_BLUE, text_c=C_BLUE, font_k="btn",
        )
        self._btn(
            d, 552, 1784, 1050, 1904, "Reconnect WiFi", "btn_wifi",
            self._reconnect_wifi,
            fill=C_CARD_ALT, border=C_BORDER, text_c=C_TEXT, font_k="btn",
        )

        self._btn(
            d, 30, 1934, 354, 2064, "Screen Off", "btn_sleep",
            lambda: self._request_sleep(),
            fill=C_CARD_ALT, border=C_BORDER, text_c=C_TEXT, font_k="btn",
        )
        self._btn(
            d, 378, 1934, 702, 2064, "Reboot", "btn_reboot",
            lambda: setattr(self, "confirm", "reboot"),
            fill=C_AMBER_DK, border=C_AMBER, text_c=C_AMBER, font_k="btn",
        )
        self._btn(
            d, 726, 1934, 1050, 2064, "Power Off", "btn_poweroff",
            lambda: setattr(self, "confirm", "poweroff"),
            fill=C_RED_DK, border=C_RED, text_c=C_RED, font_k="btn",
        )

        d.text((36, 2112), "Power button: short tap = sleep/wake  ·  hold 4s = power off", font=self.fonts["tiny"], fill=C_DIM)
        d.text((36, 2150), f"Auto-sleep: {AUTO_SLEEP_SECS}s idle  ·  USB rescue: 172.16.42.1", font=self.fonts["tiny"], fill=C_DIM)

    def _draw_terminal(self, d):
        self.term.ensure_started()
        # Terminal viewport y=250..1360 (34 rows * 31px = 1054px + padding)
        tx1, ty1, tx2, ty2 = 18, 250, 1062, 1360
        d.rounded_rectangle([tx1, ty1, tx2, ty2], radius=18, fill=C_TERM_BG, outline=C_BORDER, width=3)

        f = self.fonts["mono"]
        cw = 16
        ch = 31
        ox, oy = tx1 + 18, ty1 + 16
        scr = self.term.screen

        for r in range(scr.lines):
            row_buf = scr.buffer[r]
            ry = oy + r * ch
            c = 0
            while c < scr.columns:
                ch_obj = row_buf[c]
                fg, bg, rev = ch_obj.fg, ch_obj.bg, ch_obj.reverse
                if rev:
                    fg, bg = bg, fg
                if bg != "default":
                    bc = ANSI_COLORS.get(bg, C_BLUE)
                    d.rectangle([ox + c * cw, ry, ox + (c + 1) * cw, ry + ch], fill=bc)
                    if ch_obj.data and ch_obj.data != " ":
                        d.text((ox + c * cw, ry), ch_obj.data, font=f, fill=ANSI_COLORS.get(fg, C_BG))
                    c += 1
                else:
                    run = [ch_obj.data or " "]
                    c2 = c + 1
                    while c2 < scr.columns:
                        nxt = row_buf[c2]
                        if nxt.fg == ch_obj.fg and nxt.bg == "default" and not nxt.reverse:
                            run.append(nxt.data or " ")
                            c2 += 1
                        else:
                            break
                    s = "".join(run)
                    if s.strip():
                        d.text((ox + c * cw, ry), s, font=f, fill=ANSI_COLORS.get(fg, C_TEXT))
                    c = c2

        cur_x = ox + min(scr.cursor.x, scr.columns - 1) * cw
        cur_y = oy + min(scr.cursor.y, scr.lines - 1) * ch
        d.rectangle([cur_x, cur_y + ch - 5, cur_x + cw, cur_y + ch], fill=C_BLUE)

        # Quick helper bar y=1376..1462
        qkeys = [
            ("ESC", b"\x1b"),
            ("TAB", b"\t"),
            ("CTRL", "CTRL"),
            ("^C", b"\x03"),
            ("←", b"\x1b[D"),
            ("↓", b"\x1b[B"),
            ("↑", b"\x1b[A"),
            ("→", b"\x1b[C"),
            ("/", b"/"),
            ("-", b"-"),
            ("|", b"|"),
        ]
        n = len(qkeys)
        gap = 8
        kw = (W - 32 - gap * (n - 1)) // n
        qx = 16
        for label, payload in qkeys:
            bid = f"qk_{label}"
            active = (payload == "CTRL" and self.ctrl)
            self._btn(
                d, qx, 1376, qx + kw, 1462, label, bid,
                self._make_key_cb(payload),
                fill=C_BLUE_DK if active else C_KEY_SPEC,
                border=C_BLUE if active else C_BORDER,
                text_c=C_BLUE if active else C_TEXT,
                font_k="key_sm", radius=12,
            )
            qx += kw + gap

        # On-screen QWERTY / SYM keyboard y=1476..2260
        if self.sym:
            rows = [
                list("!@#$%^&*()"),
                list("`~_+-={}[]"),
                list(":;\"'<>?,\\"),
                ["ABC"] + list("/.|~`@#") + ["⌫"],
            ]
        else:
            r1 = list("QWERTYUIOP") if self.shift else list("qwertyuiop")
            r2 = list("ASDFGHJKL") if self.shift else list("asdfghjkl")
            r3 = list("ZXCVBNM") if self.shift else list("zxcvbnm")
            rows = [
                list("1234567890"),
                r1,
                r2,
                ["⇧"] + r3 + ["⌫"],
            ]

        ky = 1476
        kh = 142
        for ri, row in enumerate(rows):
            n = len(row)
            pad_x = 16 if ri != 2 else 54
            gap = 9
            kw = (W - 2 * pad_x - gap * (n - 1)) // n
            kx = pad_x
            for ci, label in enumerate(row):
                bid = f"k_{ri}_{ci}_{label}"
                is_spec = label in ("⇧", "⌫", "ABC")
                active = (label == "⇧" and self.shift)
                self._btn(
                    d, kx, ky, kx + kw, ky + kh, label, bid,
                    self._make_key_cb(label, special=is_spec),
                    fill=C_BLUE_DK if active else (C_KEY_SPEC if is_spec else C_KEY),
                    border=C_BLUE if active else C_BORDER,
                    text_c=C_BLUE if active else C_TEXT,
                    font_k="key" if len(label) == 1 else "key_sm",
                    radius=14,
                )
                kx += kw + gap
            ky += kh + 12

        by1, by2 = ky, ky + 142
        bottom = [
            (16, 178, "ABC" if self.sym else "123", "SYM", C_KEY_SPEC),
            (190, 370, "hwstat", b"hwstat\r", C_KEY_SPEC),
            (382, 744, "SPACE", b" ", C_KEY),
            (756, 860, ".", b".", C_KEY),
            (872, 1064, "⏎", b"\r", C_BLUE_DK),
        ]
        for x1, x2, lbl, payload, fill in bottom:
            self._btn(
                d, x1, by1, x2, by2, lbl, f"kb_{lbl}",
                self._make_key_cb(payload, special=(payload == "SYM")),
                fill=fill,
                border=C_BLUE if lbl == "⏎" else C_BORDER,
                text_c=C_BLUE if lbl == "⏎" else C_TEXT,
                font_k="key_sm" if len(lbl) > 1 else "key",
                radius=14,
            )

    def _make_key_cb(self, payload, special=False):
        def cb():
            if payload == "CTRL":
                self.ctrl = not self.ctrl
                return
            if payload == "SYM" or (special and payload == "ABC"):
                self.sym = not self.sym
                return
            if special and payload == "⇧":
                self.shift = not self.shift
                return
            if special and payload == "⌫":
                self.term.write(b"\x7f")
                return
            if isinstance(payload, bytes):
                self.term.write(payload)
                return
            ch = str(payload)
            if self.ctrl and len(ch) == 1:
                code = ord(ch.upper()) - 64
                if 1 <= code <= 26:
                    self.term.write(bytes([code]))
                self.ctrl = False
            else:
                self.term.write(ch.encode("utf-8"))
                if self.shift:
                    self.shift = False
        return cb

    def _draw_confirm_modal(self, d):
        mx1, my1, mx2, my2 = 90, 810, 990, 1340
        d.rounded_rectangle([mx1 - 12, my1 - 12, mx2 + 12, my2 + 12], radius=34, fill=(4, 7, 12))
        is_rb = (self.confirm == "reboot")
        col = C_AMBER if is_rb else C_RED
        dk = C_AMBER_DK if is_rb else C_RED_DK
        d.rounded_rectangle([mx1, my1, mx2, my2], radius=28, fill=C_CARD, outline=col, width=4)

        title = "Confirm Reboot?" if is_rb else "Confirm Power Off?"
        sub = "Running services will stop cleanly\nand Redmi Note 9 will reboot." if is_rb else "Running services will stop cleanly\nand Redmi Note 9 will shut down."
        bb = d.textbbox((0, 0), title, font=self.fonts["title"])
        d.text(((mx1 + mx2 - (bb[2] - bb[0])) // 2, my1 + 60), title, font=self.fonts["title"], fill=col)
        d.multiline_text((mx1 + 100, my1 + 165), sub, font=self.fonts["body"], fill=C_TEXT, align="center", spacing=14)

        self._btn(
            d, mx1 + 54, my2 - 170, (mx1 + mx2) // 2 - 18, my2 - 48,
            "Cancel", "mod_cancel", lambda: setattr(self, "confirm", None),
            fill=C_CARD_ALT, border=C_BORDER, text_c=C_TEXT, font_k="btn",
        )
        self._btn(
            d, (mx1 + mx2) // 2 + 18, my2 - 170, mx2 - 54, my2 - 48,
            "REBOOT" if is_rb else "POWER OFF", "mod_ok",
            lambda: self._do_power_action(self.confirm),
            fill=dk, border=col, text_c=col, font_k="btn",
        )

    def _do_power_action(self, action):
        self.confirm = None
        self.set_toast("Rebooting..." if action == "reboot" else "Powering off...", 10.0)
        self.render()
        time.sleep(0.3)
        subprocess.Popen(["systemctl", "reboot" if action == "reboot" else "poweroff"])

    def _request_sleep(self):
        self._sleep_requested = True

    def render(self, save_png=None):
        img = Image.new("RGB", (W, H), C_BG)
        d = ImageDraw.Draw(img)
        self.buttons = []

        t = self.tel.data
        self._draw_header(d, t)
        if self.tab == "dash":
            self._draw_dashboard(d, t)
        else:
            self._draw_terminal(d)

        if self.confirm:
            self.buttons = []
            self._draw_confirm_modal(d)

        if self.toast and time.monotonic() < self.toast_until:
            bb = d.textbbox((0, 0), self.toast, font=self.fonts["body_b"])
            tw = bb[2] - bb[0] + 72
            tx1 = (W - tw) // 2
            d.rounded_rectangle([tx1, 2248, tx1 + tw, 2314], radius=20, fill=C_BLUE_DK, outline=C_BLUE, width=3)
            d.text((tx1 + 36, 2264), self.toast, font=self.fonts["body_b"], fill=C_TEXT)

        self.fb.blit(img)
        if save_png:
            img.save(save_png)

    def handle_touch(self, ev):
        kind, x, y = ev
        if kind == "down":
            for x1, y1, x2, y2, bid, cb in reversed(self.buttons):
                if x1 <= x <= x2 and y1 <= y <= y2:
                    self.pressed_id = bid
                    return True
        elif kind == "up":
            pid = self.pressed_id
            self.pressed_id = None
            if pid:
                for x1, y1, x2, y2, bid, cb in reversed(self.buttons):
                    if bid == pid and x1 - 18 <= x <= x2 + 18 and y1 - 18 <= y <= y2 + 18:
                        cb()
                        return True
                return True
        return False

    def run(self):
        self._sleep_requested = False
        key_fd = os.open(self.key_dev, os.O_RDONLY | os.O_NONBLOCK)
        pwr_down_t = None
        last_activity = time.monotonic()
        last_dash = 0.0
        awake = screen_is_on()

        if awake:
            set_tty_graphics(True)
            self.tel.refresh(force_slow=True)
            self.render()
        else:
            set_tty_graphics(False)

        while True:
            if not awake:
                # Sleep mode: 0% CPU — block strictly on KEY_POWER
                self.touch.flush()
                r, _, _ = select.select([key_fd], [], [], None)
                if key_fd in r:
                    while True:
                        try:
                            raw = os.read(key_fd, INPUT_EVENT_SIZE)
                            if len(raw) < INPUT_EVENT_SIZE:
                                break
                            _, _, et, code, val = struct.unpack(INPUT_EVENT_FMT, raw)
                            if et == EV_KEY and code == KEY_POWER:
                                if val == 1:
                                    pwr_down_t = time.monotonic()
                                elif val == 0 and pwr_down_t is not None:
                                    held = time.monotonic() - pwr_down_t
                                    pwr_down_t = None
                                    if held >= LONG_PRESS_SECS:
                                        subprocess.Popen(["systemctl", "poweroff"])
                                        return
                                    awake = True
                                    self._sleep_requested = False
                                    self.confirm = None
                                    last_activity = time.monotonic()
                                    self.touch.flush()
                                    set_tty_graphics(True)
                                    self.tel.refresh(force_slow=True)
                                    self.render()
                                    screen_set(True)
                                    break
                        except BlockingIOError:
                            break
                continue

            # Awake mode: purely event-driven select() on power key, evdev touch, and PTY
            need_render = False
            watch = [key_fd, self.touch.fd]
            if self.tab == "term" and self.term.master_fd is not None:
                watch.append(self.term.master_fd)
            timeout = max(0.05, 1.0 - (time.monotonic() - last_dash))
            r, _, _ = select.select(watch, [], [], timeout)

            if key_fd in r:
                while True:
                    try:
                        raw = os.read(key_fd, INPUT_EVENT_SIZE)
                        if len(raw) < INPUT_EVENT_SIZE:
                            break
                        _, _, et, code, val = struct.unpack(INPUT_EVENT_FMT, raw)
                        if et == EV_KEY and code == KEY_POWER:
                            if val == 1:
                                pwr_down_t = time.monotonic()
                            elif val == 0 and pwr_down_t is not None:
                                held = time.monotonic() - pwr_down_t
                                pwr_down_t = None
                                if held >= LONG_PRESS_SECS:
                                    subprocess.Popen(["systemctl", "poweroff"])
                                    return
                                self._sleep_requested = True
                    except BlockingIOError:
                        break

            if self.touch.fd in r:
                for tev in self.touch.drain():
                    last_activity = time.monotonic()
                    if self.handle_touch(tev):
                        need_render = True

            if self.tab == "term":
                if self.term.pump():
                    need_render = True
                    last_activity = time.monotonic()

            now = time.monotonic()
            if now - last_dash >= 1.0:
                last_dash = now
                self.tel.refresh()
                need_render = True

            if self._sleep_requested or (now - last_activity >= AUTO_SLEEP_SECS):
                awake = False
                self._sleep_requested = False
                self.confirm = None
                self.pressed_id = None
                screen_set(False)
                self.touch.flush()
                continue

            if need_render:
                self.render()


if __name__ == "__main__":
    ui = MerlinUI()
    if "--snapshot" in sys.argv:
        ui.tel.refresh(force_slow=True)
        ui.tab = "dash"
        ui.render("/tmp/redmi_dash.png")
        ui.tab = "term"
        ui.term.ensure_started()
        time.sleep(0.5)
        ui.term.write(b"hwstat | head -n 8\r")
        time.sleep(0.8)
        ui.term.pump()
        ui.render("/tmp/redmi_term.png")
        ui.term.close()
        print("Snapshots saved: /tmp/redmi_dash.png /tmp/redmi_term.png")
        sys.exit(0)
    try:
        ui.run()
    finally:
        set_tty_graphics(False)
        ui.touch.close()
        ui.fb.close()
