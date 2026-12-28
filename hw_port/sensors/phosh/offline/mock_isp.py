#!/usr/bin/python3
"""Offline test of the Phosh sensor setup for the Redmi Note 9 (hw_port/sensors/phosh).

Runs the Debian 13 iio-sensor-proxy binary (the package the phone gets) against mocked IIO devices
(umockdev) on a private system bus with a mocked polkit, the same way the package's own
tests/integration-test.py does. Started by run.sh inside the sensors-isp-test image, under
umockdev-wrapper.

What it can show: how the real daemon turns chip-frame accelerometer values and a mount matrix
into "normal / left-up / right-up / bottom-up", which matrix source wins, how it reads the light
sensor, and that test/rotation_test.sh parses the real monitor-sensor output.

What it cannot show: how the chip is really mounted. The chip-frame vectors below are the MODEL
(stock sensor-hub firmware direction 3 for X and Y, the phone's own reading for Z, see NOTES.md 1).
"""
import math
import os
import subprocess
import sys
import tempfile
import threading
import time

import dbus  # noqa: F401  (dbusmock needs it)
import dbusmock
import gi

gi.require_version('UMockdev', '1.0')
from gi.repository import Gio, GLib, UMockdev  # noqa: E402

SP = 'net.hadess.SensorProxy'
SP_PATH = '/net/hadess/SensorProxy'
DAEMON = '/usr/libexec/iio-sensor-proxy'
SCRIPT = '/w/test/rotation_test.sh'

SCALE = '0.004788403'          # m/s2 per count at +-16 g
ONE_G = 2049                   # counts

# Chip-frame vectors (in g) of the model. Android device frame: X right, Y up, Z out of the screen,
# +g on the axis that points up. Stock direction 3: Xdev = -Ychip, Ydev = +Xchip, Zdev = +Zchip.
POSES = {
    'FLAT':        (0, 0, 1),     # screen up:            Zdev = +g  (measured on the phone)
    'PORTRAIT':    (1, 0, 0),     # top edge up:          Ydev = +g
    'LEFT':        (0, 1, 0),     # left edge up:         Xdev = -g
    'RIGHT':       (0, -1, 0),    # right edge up:        Xdev = +g
    'UPSIDE-DOWN': (-1, 0, 0),    # top edge down:        Ydev = -g
    'FACE-DOWN':   (0, 0, -1),
}
ORDER = ['PORTRAIT', 'LEFT', 'RIGHT', 'UPSIDE-DOWN', 'FLAT', 'FACE-DOWN']

M_DT_ROUND2 = '0, -1, 0; 1, 0, 0; 0, 0, 1'     # kernel binding / Android sense (overlay of round 2)
M_PROXY = '0, 1, 0; -1, 0, 0; 0, 0, 1'         # the same mounting in the daemon's sense

failures = []


def check(cond, text):
    print(('  ok   ' if cond else '  FAIL ') + text)
    if not cond:
        failures.append(text)


class Shared:
    """One private system bus and one mocked polkit for the whole run."""
    bus = None
    con = None
    polkitd = None

    @classmethod
    def up(cls):
        cls.bus = Gio.TestDBus.new(Gio.TestDBusFlags.NONE)
        cls.bus.up()
        os.environ.pop('DBUS_SESSION_BUS_ADDRESS', None)
        os.environ['DBUS_SYSTEM_BUS_ADDRESS'] = cls.bus.get_bus_address()
        cls.con = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)
        cls.polkitd, obj = dbusmock.DBusTestCase.spawn_server_template(
            'polkitd', {}, stdout=subprocess.PIPE)
        obj.SetAllowed(['net.hadess.SensorProxy.claim-sensor'])

    @classmethod
    def down(cls):
        cls.polkitd.kill()
        cls.polkitd.wait()
        cls.con.close_sync(None)
        cls.bus.down()


class Bench:
    """One set of mocked devices and one daemon."""

    def __init__(self):
        self.con = Shared.con
        self.testbed = UMockdev.Testbed.new()
        os.environ['UMOCKDEV_DIR'] = self.testbed.get_root_dir()
        self.daemon = None
        self.log = None
        self.proxy = None
        self.accel = None
        self.light = None

    # ---- devices
    def add_accel(self, sysfs_matrix=None, udev_matrix=None, types='iio-poll-accel'):
        attrs = ['name', 'icm40607-accel', 'in_accel_x_raw', '0', 'in_accel_y_raw', '0',
                 'in_accel_z_raw', str(ONE_G), 'in_accel_scale', SCALE, 'sampling_frequency', '50']
        if sysfs_matrix:
            attrs += ['mount_matrix', sysfs_matrix]
        props = ['IIO_SENSOR_PROXY_TYPE', types]
        if udev_matrix:
            props += ['ACCEL_MOUNT_MATRIX', udev_matrix]
        self.accel = self.testbed.add_device('iio', 'iio:device2', None, attrs, props)

    def add_light(self, it='0.094720'):
        # what 80-iio-sensor-proxy.rules gives a stk3337: in_illuminance_raw and
        # in_intensity_clear_raw each add iio-poll-als, in_proximity_raw adds iio-poll-proximity
        self.light = self.testbed.add_device(
            'iio', 'iio:device0', None,
            ['name', 'stk3337', 'in_illuminance_raw', '6', 'in_illuminance_scale', '6.400000',
             'in_illuminance_integration_time', it, 'in_intensity_clear_raw', '0',
             'in_proximity_raw', '25', 'in_proximity_nearlevel', '0'],
            ['IIO_SENSOR_PROXY_TYPE', 'iio-poll-als iio-poll-als iio-poll-proximity'])

    def vector(self, x, y, z):
        """Chip-frame vector in g."""
        for a, v in (('x', x), ('y', y), ('z', z)):
            self.testbed.set_attribute(self.accel, 'in_accel_%s_raw' % a, str(int(round(v * ONE_G))))

    def pose(self, name, lean=0.0, table=None):
        """lean: degrees the upright phone is tipped back (top edge away from the person)."""
        x, y, z = (table or POSES)[name]
        if lean and name != 'FLAT':
            c, sn = math.cos(math.radians(lean)), math.sin(math.radians(lean))
            x, y, z = x * c, y * c, sn
        self.vector(x, y, z)

    def lux_raw(self, raw):
        self.testbed.set_attribute(self.light, 'in_illuminance_raw', str(raw))

    # ---- daemon
    def get(self, name):
        p = Gio.DBusProxy.new_sync(self.con, Gio.DBusProxyFlags.DO_NOT_AUTO_START, None, SP,
                                   SP_PATH, 'org.freedesktop.DBus.Properties', None)
        return p.Get('(ss)', SP, name)

    def start(self):
        env = os.environ.copy()
        env['G_MESSAGES_DEBUG'] = 'all'
        self.log = tempfile.NamedTemporaryFile(prefix='isp-daemon-', suffix='.log')
        self.daemon = subprocess.Popen([DAEMON, '-v'], env=env, stdout=self.log,
                                       stderr=subprocess.STDOUT)
        for _ in range(100):
            time.sleep(0.1)
            try:
                self.get('HasAccelerometer')
                break
            except GLib.GError:
                pass
        else:
            raise RuntimeError('daemon did not start')
        self.proxy = Gio.DBusProxy.new_sync(self.con, Gio.DBusProxyFlags.DO_NOT_AUTO_START, None,
                                            SP, SP_PATH, SP, None)

    def stop(self):
        if self.daemon:
            self.daemon.kill()
            self.daemon.wait()
        self.daemon = None
        self.proxy = None

    def daemon_log(self):
        with open(self.log.name) as f:
            return f.read()

    def close(self):
        self.stop()
        del self.testbed


def settle():
    time.sleep(1.6)     # two polls of 0.7 s


# ------------------------------------------------------------------------------------ test 0
RULE_SRC = '/w/udev/81-merlin-sensors.rules'
RULE_DST = '/etc/udev/rules.d/81-merlin-sensors.rules'


def udev_test(path):
    """Properties udev gives a mocked device (udevadm test), and the hwdb key it looked up."""
    r = subprocess.run(['udevadm', 'test', '--action=add', path], capture_output=True, text=True)
    props, key = {}, None
    for line in (r.stdout + r.stderr).splitlines():
        line = line.strip()
        if "builtin command 'hwdb '" in line:
            key = line.split("'hwdb '")[1].rstrip("'")
        elif '=' in line and line.split('=')[0].isupper() and ' ' not in line.split('=')[0]:
            k, v = line.split('=', 1)
            props[k] = v
    return props, key


def test_udev_rules():
    print('=== 0. udev: rules of Debian 13 (60-sensor, 80-iio-sensor-proxy) and 81-merlin-sensors.rules on mocked devices')
    tb = UMockdev.Testbed.new()
    os.environ['UMOCKDEV_DIR'] = tb.get_root_dir()
    ctl = tb.add_device('platform', '11010000.spi', None,
                        ['modalias', 'of:NspiT(null)Cmediatek,mt6765-spi'], ['DRIVER', 'mtk-spi'])
    chip = tb.add_device('spi', 'spi1.0', ctl, ['modalias', 'spi:icm40607'], ['DRIVER', 'inv-icm42600-spi'])
    acc = tb.add_device('iio', 'iio:device2', chip,
                        ['name', 'icm40607-accel', 'in_accel_x_raw', '0', 'in_accel_y_raw', '0',
                         'in_accel_z_raw', str(ONE_G), 'in_accel_scale', SCALE,
                         'mount_matrix', M_DT_ROUND2], [])
    os.makedirs(tb.get_root_dir() + acc + '/scan_elements')
    for a in 'xyz':
        with open(tb.get_root_dir() + acc + '/scan_elements/in_accel_%s_en' % a, 'w') as f:
            f.write('0\n')
    gyr = tb.add_device('iio', 'iio:device1', chip, ['name', 'icm40607-gyro', 'in_anglvel_x_raw', '0'], [])
    als = tb.add_device('iio', 'iio:device0', None,
                        ['name', 'stk3337', 'in_illuminance_raw', '6', 'in_intensity_clear_raw', '0',
                         'in_proximity_raw', '25'], [])
    if os.path.exists(RULE_DST):
        os.unlink(RULE_DST)
    p, key = udev_test(acc)
    print('--- accelerometer, Debian rules alone')
    print('    IIO_SENSOR_PROXY_TYPE = %s' % p.get('IIO_SENSOR_PROXY_TYPE'))
    print('    ACCEL_MOUNT_MATRIX    = %s' % p.get('ACCEL_MOUNT_MATRIX'))
    print('    hwdb key of 60-sensor.rules: %s' % key)
    check(p.get('IIO_SENSOR_PROXY_TYPE') == 'iio-poll-accel iio-buffer-accel',
          'without the rule the accelerometer is offered to the buffer driver too')
    check(key is not None and 'icm' not in key and 'spi' in key,
          'the hwdb key holds the modalias of the SPI controller, not of the chip')
    with open(RULE_SRC) as f, open(RULE_DST, 'w') as g:
        g.write(f.read())
    r = subprocess.run(['udevadm', 'verify', RULE_DST], capture_output=True, text=True)
    check(r.returncode == 0, 'udevadm verify accepts 81-merlin-sensors.rules')
    p, _ = udev_test(acc)
    print('--- accelerometer, with 81-merlin-sensors.rules')
    for k in ('IIO_SENSOR_PROXY_TYPE', 'ACCEL_MOUNT_MATRIX', 'SYSTEMD_WANTS'):
        print('    %-21s = %s' % (k, p.get(k)))
    check(p.get('IIO_SENSOR_PROXY_TYPE') == 'iio-poll-accel', 'the rule leaves only iio-poll-accel')
    check(p.get('ACCEL_MOUNT_MATRIX') == M_PROXY, 'the rule sets ACCEL_MOUNT_MATRIX=' + M_PROXY)
    check(p.get('SYSTEMD_WANTS') == 'iio-sensor-proxy.service', 'the device still starts the daemon')
    p, _ = udev_test(gyr)
    check('IIO_SENSOR_PROXY_TYPE' not in p and 'ACCEL_MOUNT_MATRIX' not in p, 'the gyroscope device gets nothing')
    p, _ = udev_test(als)
    print('--- stk3337: IIO_SENSOR_PROXY_TYPE = %s' % p.get('IIO_SENSOR_PROXY_TYPE'))
    check(p.get('IIO_SENSOR_PROXY_TYPE') == 'iio-poll-als iio-poll-als iio-poll-proximity'
          and p.get('SYSTEMD_WANTS') == 'iio-sensor-proxy.service',
          'the light sensor is tagged for polling by the Debian rule alone')
    del tb


# ------------------------------------------------------------------------------------ test 1
def test_matrix_table():
    print('=== 1. Daemon result per pose and matrix source (chip-frame model, real daemon)')
    cases = [
        ('A no matrix anywhere (identity)', None, None, None),
        ('B device tree matrix of round 2 only: mount_matrix = ' + M_DT_ROUND2, M_DT_ROUND2, None,
         ['bottom-up', 'right-up', 'left-up', 'normal']),
        ('C as B plus udev ACCEL_MOUNT_MATRIX = ' + M_PROXY + ' (81-merlin-sensors.rules)',
         M_DT_ROUND2, M_PROXY, ['normal', 'left-up', 'right-up', 'bottom-up']),
        ('D device tree matrix of the phosh overlay only: mount_matrix = ' + M_PROXY, M_PROXY, None,
         ['normal', 'left-up', 'right-up', 'bottom-up']),
    ]
    for title, sysfs_m, udev_m, want in cases:
        b = Bench()
        try:
            b.add_accel(sysfs_m, udev_m)
            b.pose('FLAT')
            b.start()
            b.proxy.ClaimAccelerometer()
            got = {}
            for p in ORDER:
                b.pose(p)
                settle()
                got[p] = (b.get('AccelerometerOrientation'), b.get('AccelerometerTilt'))
            print('--- ' + title)
            for p in ORDER:
                print('    %-12s chip (%2d,%2d,%2d) g -> orientation %-10s tilt %s'
                      % ((p,) + POSES[p] + got[p]))
            if want:
                seen = [got[p][0] for p in ORDER[:4]]
                check(seen == want, 'case %s: portrait/left/right/upside-down = %s' % (title[0], seen))
                check(got['FLAT'][1] == 'face-up' and got['FACE-DOWN'][1] == 'face-down',
                      'case %s: tilt face-up when flat, face-down when turned over' % title[0])
                check(got['FLAT'][0] == got['UPSIDE-DOWN'][0],
                      'case %s: flat keeps the last orientation (flat is not an orientation)' % title[0])
            log = b.daemon_log()
            check('Found IIO poll accelerometer' in log, 'case %s: daemon took the polling driver' % title[0])
        finally:
            b.close()


# ------------------------------------------------------------------------------------ test 2
def test_light():
    print('=== 2. Light sensor as the stk3310 driver shows it (raw, scale, integration time)')
    b = Bench()
    try:
        b.add_light()
        b.start()
        check(b.get('HasAmbientLight') is True, 'HasAmbientLight is true with only in_illuminance_raw')
        b.proxy.ClaimLight()
        lvl, unit = b.get('LightLevel'), b.get('LightLevelUnit')
        check(abs(lvl - 38.4) < 0.01 and unit == 'lux', 'raw 6 x scale 6.4 -> %.1f %s' % (lvl, unit))
        b.lux_raw(100)
        time.sleep(0.5)
        lvl = b.get('LightLevel')
        check(abs(lvl - 640.0) < 0.01, 'raw 100 -> %.1f lux within 0.5 s' % lvl)
        n0 = b.daemon_log().count('Light read from')
        time.sleep(2.0)
        n = b.daemon_log().count('Light read from') - n0
        check(15 <= n <= 25, 'integration time 0.094720 s: %d reads in 2 s (period 94 ms)' % n)
        prox = b.get('HasProximity')
        print('  note HasProximity = %s; daemon warning: %s' % (
            prox, 'yes' if 'no PROXIMITY_NEAR_LEVEL' in b.daemon_log() else 'no'))
    finally:
        b.close()

    for it in ('0.000185', '0.002960'):
        b = Bench()
        try:
            b.add_light(it=it)
            b.start()
            b.proxy.ClaimLight()
            n0 = b.daemon_log().count('Light read from')
            time.sleep(1.0)
            n = b.daemon_log().count('Light read from') - n0
            print('  note integration time %s s: %d reads in 1 s (period %d ms)'
                  % (it, n, int(float(it) * 1000)))
            if it == '0.000185':
                check(n > 1000, 'a sub-millisecond integration time makes the daemon read in a busy loop')
        finally:
            b.close()


# ------------------------------------------------------------------------------------ test 3
def run_script(b, args, on_step=None, timeout=200):
    """Run rotation_test.sh; on_step(tag) is called one second after each '>>> STEP tag' line."""
    p = subprocess.Popen(['sh', SCRIPT] + args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                         text=True, env=os.environ.copy())
    out = []
    killer = threading.Timer(timeout, p.kill)
    killer.start()
    for line in p.stdout:
        out.append(line)
        sys.stdout.write('    | ' + line)
        if on_step and line.startswith('>>> STEP '):
            tag = line.split()[2].rstrip(':')
            threading.Timer(1.0, on_step, [tag]).start()
    rc = p.wait()
    killer.cancel()
    return rc, ''.join(out)


def test_script():
    print('=== 3. test/rotation_test.sh against the real daemon and monitor-sensor')

    def mover(b, lean=0.0, table=None):
        def on_step(tag):
            if tag in POSES:
                b.pose(tag, lean, table)
            elif tag == 'LIGHT-OPEN':
                b.pose('PORTRAIT', lean, table)
                b.lux_raw(6)
            elif tag == 'LIGHT-COVERED':
                b.lux_raw(0)
        return on_step

    print('--- 3a. check, rule installed (case C)')
    b = Bench()
    try:
        b.add_light()
        b.add_accel(M_DT_ROUND2, M_PROXY)
        b.start()
        rc, out = run_script(b, ['check'])
        check(rc == 0 and 'RESULT: PASS' in out, 'check passes (exit %d)' % rc)
        check('orientation undefined, tilt face-up' in out, 'check reports a flat phone as undefined / face-up')
        check('udev property ACCEL_MOUNT_MATRIX' in out, 'check names the udev property as the matrix source')

        print('--- 3b. run 6, rule installed (case C), poses of the model, phone leaned back 35 degrees')
        rc, out = run_script(b, ['run', '6'], mover(b, 35))
        check(rc == 0 and 'RESULT: PASS' in out, 'run passes (exit %d)' % rc)
        check('ACCEL_MOUNT_MATRIX=' + M_PROXY in out and 'Nothing to change' in out,
              'run fits the matrix in use from the raw values')
    finally:
        b.close()

    print('--- 3c. run 6, only the round 2 device tree matrix (case B), leaned back 40 degrees: must fail and name the cure')
    b = Bench()
    try:
        b.add_light()
        b.add_accel(M_DT_ROUND2, None)
        b.start()
        rc, out = run_script(b, ['run', '6'], mover(b, 40))
        check(rc == 1 and 'RESULT: FAIL' in out, 'run fails (exit %d)' % rc)
        check('ACCEL_MOUNT_MATRIX=' + M_PROXY in out and 'differs from the matrix in use' in out,
              'run prints the fitted matrix ' + M_PROXY)
    finally:
        b.close()

    print('--- 3d. run 6, rule installed but the chip is mounted another way (model wrong by 90 degrees)')
    b = Bench()
    try:
        b.add_light()
        b.add_accel(M_DT_ROUND2, M_PROXY)
        b.start()
        other = {'FLAT': (0, 0, 1), 'PORTRAIT': (0, 1, 0), 'LEFT': (-1, 0, 0), 'RIGHT': (1, 0, 0),
                 'UPSIDE-DOWN': (0, -1, 0)}
        rc, out = run_script(b, ['run', '6'], mover(b, 20, other))
        check(rc == 1, 'run fails (exit %d)' % rc)
        check('ACCEL_MOUNT_MATRIX=-1, 0, 0; 0, -1, 0; 0, 0, 1' in out,
              'run fits the matrix of that other mounting: -1, 0, 0; 0, -1, 0; 0, 0, 1')
    finally:
        b.close()

    print('--- 3g. run 6, rule put in place after the daemon had started (daemon not restarted)')
    b = Bench()
    try:
        b.add_light()
        b.add_accel(M_DT_ROUND2, None)
        b.start()
        b.testbed.set_property(b.accel, 'ACCEL_MOUNT_MATRIX', M_PROXY)
        rc, out = run_script(b, ['run', '6'], mover(b, 30))
        check(rc == 1 and 'restart iio-sensor-proxy' in out and 'Nothing to change' not in out,
              'run fails and says the daemon has to be restarted (exit %d)' % rc)
    finally:
        b.close()

    print('--- 3h. check with a light sensor whose integration time is 0.000185 s')
    b = Bench()
    try:
        b.add_light(it='0.000185')
        b.add_accel(M_DT_ROUND2, M_PROXY)
        b.start()
        rc, out = run_script(b, ['check'])
        n = b.daemon_log().count('Light read from')
        check(rc == 1 and 'light sensor not claimed' in out and 'PASS: iio-sensor-proxy has an accelerometer' in out,
              'check warns, tests the accelerometer only and fails (exit %d)' % rc)
        check(n == 0, 'check did not make the daemon poll the light sensor (%d reads)' % n)
    finally:
        b.close()

    print('--- 3e. check without an accelerometer (IMU modules not loaded)')
    b = Bench()
    try:
        b.add_light()
        b.start()
        rc, out = run_script(b, ['check'])
        check(rc == 1 and 'FAIL: iio-sensor-proxy has no accelerometer' in out
              and 'PASS: iio-sensor-proxy has a light sensor' in out, 'check fails on the accelerometer only (exit %d)' % rc)
    finally:
        b.close()

    print('--- 3f. check with no daemon')
    b = Bench()
    try:
        b.add_light()
        rc, out = run_script(b, ['check'])
        check(rc == 1 and 'the daemon does not answer on D-Bus' in out, 'check fails and says the daemon is missing (exit %d)' % rc)
    finally:
        b.close()


# ------------------------------------------------------------------------------------ test 4
def test_hotplug():
    print('=== 4. Boot order of the phone: daemon and a client first, accelerometer 95 s later')
    b = Bench()
    try:
        b.add_light()
        b.start()
        check(b.get('HasAccelerometer') is False and b.get('HasAmbientLight') is True,
              'daemon runs on the light sensor alone, HasAccelerometer false')
        b.proxy.ClaimAccelerometer()        # what a shell does at its start
        b.add_accel(M_DT_ROUND2, M_PROXY)   # hw-up imu loads the modules; udev applies the rule
        b.pose('PORTRAIT', 30)
        b.testbed.uevent(b.accel, 'add')
        for _ in range(50):
            if b.get('HasAccelerometer'):
                break
            time.sleep(0.1)
        check(b.get('HasAccelerometer') is True, 'HasAccelerometer turns true when the device appears')
        settle()
        o = b.get('AccelerometerOrientation')
        check(o == 'normal', 'the standing claim is served: orientation %s for an upright phone' % o)
        b.pose('LEFT', 30)
        settle()
        o = b.get('AccelerometerOrientation')
        check(o == 'left-up', 'and it follows: %s' % o)
        check('Found hotplugged device' in b.daemon_log() and 'IIO Poll accelerometer' in b.daemon_log(),
              'daemon log: hotplugged device taken by the polling driver')
    finally:
        b.close()


if __name__ == '__main__':
    which = sys.argv[1:] or ['0', '1', '2', '3', '4']
    if '0' in which:
        test_udev_rules()
    Shared.up()
    if '1' in which:
        test_matrix_table()
    if '2' in which:
        test_light()
    if '3' in which:
        test_script()
    if '4' in which:
        test_hotplug()
    Shared.down()
    print('=== %s (%d failed checks)' % ('OFFLINE TEST PASS' if not failures else 'OFFLINE TEST FAIL', len(failures)))
    for f in failures:
        print('    failed: ' + f)
    sys.exit(1 if failures else 0)
