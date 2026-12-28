# Offline test bench for hw_port/sensors/phosh: the Debian 13 iio-sensor-proxy binary (the package
# the phone gets) run against mocked IIO devices (umockdev) on a private D-Bus, with polkit mocked
# by python-dbusmock. Same method as the package's own tests/integration-test.py.
FROM debian:trixie
RUN apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
	iio-sensor-proxy umockdev gir1.2-umockdev-1.0 python3 python3-gi python3-dbus python3-dbusmock \
	python3-psutil dbus dbus-daemon gir1.2-glib-2.0 udev systemd device-tree-compiler cpp \
	&& rm -rf /var/lib/apt/lists/*
