Mock i2ctransfer / i2cdetect / dmesg and sysfs trees used to run scripts/phone/i2c_vnd_test.sh
without the phone. From hw_port/i2c:
  docker run --rm --platform linux/arm64 -v "$PWD/scripts/mock":/m -v "$PWD":/w:ro \
    -e MOCK=good -e MOCKROOT=/m mt6768-radio-build /m/run.sh -b 4 -n 2 -X -L -K
MOCK = good | broken (the old controller behaviour) | hang (the transfer after a probe of 0x21
waits 2 s) | hang2 (the second transfer after 0x20) | hangfast (as hang, inside one process only).
MOCK_FOREIGN=1 adds timeout lines of another bus to the log; MOCKBUS=2|3 with -b 2|3.
