#!/usr/bin/env python3
"""Source fixups for building the vendor GPS and FM drivers against the 7.4-rc kernel.
Same form as radio_port/fixups/port74.py: run on fresh copies of the vendor files, every
edit asserts that it matched."""
import re, sys, pathlib

ROOT = pathlib.Path(sys.argv[1])
ONLY = sys.argv[2:] or ["gps", "fm"]

def edit(rel, fn):
    p = ROOT / rel
    s = p.read_text(errors="surrogateescape")
    n = fn(s)
    assert n != s, f"no change in {rel}"
    p.write_text(n, errors="surrogateescape")

def sub(rel, pat, repl, count=0, expect=None, flags=0):
    def fn(s):
        n, k = re.subn(pat, repl, s, count=count, flags=flags)
        assert k and (expect is None or k == expect), f"{rel}: {pat!r} matched {k}, expected {expect}"
        return n
    edit(rel, fn)

if "gps" in ONLY:
    # ---- 7.4 API
    sub("gps/stp_chrdev_gps.c", r"class_create\(THIS_MODULE, ", "class_create(", expect=2)
    sub("gps/fw_log_gps.c", r"class_create\(THIS_MODULE, ", "class_create(", expect=1)
    # a double constant as do_div() divisor does not compile on arm64
    sub("gps/stp_chrdev_gps.c", r"do_div\(delta_time, 1e3\);", "do_div(delta_time, 1000);", expect=1)

    # ---- what the stock kernel selects with CONFIG_MACH_MT6768
    # gps.h:25-35 turns GPS_FWCTL_SUPPORT and GPS_HW_SUSPEND_SUPPORT on for MT6768. The radio
    # port does not define CONFIG_MACH_MT6768 (other shared headers react to it), so the switch
    # is made here.
    sub("gps/gps.h",
        r"#if defined\(CONFIG_MACH_MT6765\) \|\| defined\(CONFIG_MACH_MT6761\) \|\| defined\(CONFIG_MACH_MT6779\) \\\n"
        r"\|\| defined\(CONFIG_MACH_MT6768\)[^\n]*\\\n[^\n]*\n#define GPS_FWCTL_SUPPORT\n#endif",
        "/* PORT74: this is an MT6768 (stock: CONFIG_MACH_MT6768) */\n#define GPS_FWCTL_SUPPORT", expect=1)
    # ---- bring-up aid, NOT in the stock build
    # gps.h:33 leaves the COMBO_IOC_GPS_FWCTL ioctl (17) compiled out. It passes a command to the
    # GPS part of the connsys firmware through WMT (wmt_core.c opfunc_gps_mcu_ctrl, WMT command
    # 01 32) and returns the reply: the one way to get an answer from the GPS firmware without
    # MediaTek's positioning library and without sky view. Used by stpgps_bridge fwtick / fwctl.
    sub("gps/gps.h", r"/\* Disable: #define GPS_FWCTL_IOCTL_SUPPORT \*/",
        "#define GPS_FWCTL_IOCTL_SUPPORT /* PORT74: enabled for bring-up */", expect=1)

    # ---- addition, NOT in the vendor driver: poll()
    # The vendor file_operations have no .poll, so select()/poll() on /dev/stpgps always say
    # "readable" and a reader with a timeout hangs in read() instead. The Bluetooth character
    # device of the same stack has one built on mtk_wcn_stp_is_rxqueue_empty(); the same here,
    # on the wait queue that GPS_event_cb() already wakes.
    sub("gps/stp_chrdev_gps.c", r"#include <linux/fs\.h>\n", "#include <linux/fs.h>\n#include <linux/poll.h>\n", expect=1)
    sub("gps/stp_chrdev_gps.c", r"const struct file_operations GPS_fops = \{\n",
        lambda m: (
        "/* PORT74: not in the vendor driver */\n"
        "static __poll_t GPS_poll(struct file *filp, poll_table *wait)\n{\n"
        "\t__poll_t mask = EPOLLOUT | EPOLLWRNORM;\n\n"
        "\tpoll_wait(filp, &GPS_wq, wait);\n"
        "\tif (!mtk_wcn_stp_is_rxqueue_empty(GPS_TASK_INDX))\n"
        "\t\tmask |= EPOLLIN | EPOLLRDNORM;\n"
        "\tif (rstflag == 1)\n"
        "\t\tmask |= EPOLLERR;\n"
        "\treturn mask;\n}\n\n"
        "const struct file_operations GPS_fops = {\n"
        "\t.poll = GPS_poll,\n"), expect=1)

if "fm" in ONLY:
    M = "fm/core/fm_module.c"
    # ---- 7.4 API
    sub(M, r"class_create\(THIS_MODULE, FM_NAME\)", "class_create(FM_NAME)", expect=1)
    sub(M, r"static signed int mt_fm_remove\(struct platform_device \*pdev\)\n\{\n(.*?)\treturn 0;\n\}\n",
        r"static void mt_fm_remove(struct platform_device *pdev)\n{\n\1}\n", expect=1, flags=re.S)

    # /proc/fm: procfs hands the handlers a kernel buffer now (see radio_port/compat/port_compat74.h)
    sub(M, r"static ssize_t fm_proc_read\(struct file \*file, char __user \*buf,", "static ssize_t fm_proc_read(struct file *file, char *buf,", expect=2)
    sub(M, r"static ssize_t fm_proc_write\(struct file \*file, const char \*buffer,", "static ssize_t fm_proc_write(struct file *file, char *buffer,", expect=2)
    sub(M, r"static const struct file_operations fm_proc_ops = \{\n\t\.owner = THIS_MODULE,\n\t\.read = fm_proc_read,\n\t\.write = fm_proc_write,\n\};",
        "static const struct proc_ops fm_proc_ops = {\n\t.proc_read_buf = fm_proc_read,\n\t.proc_write_buf = fm_proc_write,\n};", expect=1)
    sub(M, r"if \(copy_to_user\(buf, tmpbuf, length\)\) \{", "if (port_proc_copy_to(buf, tmpbuf, length, count)) {", expect=1)
    sub(M, r"if \(copy_from_user\(tmp_buf, buffer, copysize\)\) \{", "if (port_proc_copy_from(tmp_buf, buffer, copysize)) {", expect=1)

    # ---- the FM LNA / antenna switch GPIO (a Xiaomi addition to the MediaTek driver)
    # Stock: "#define FM_LAN_ENABLE 398 /* ana swtich gpio73 */", driven with the legacy integer
    # GPIO calls (398 = GPIO73: the stock pin controller has 187 lines and sits at the top of
    # the 512 legacy numbers, base 325). Mainline has neither that numbering nor those calls.
    # The line is now taken from the device tree: node compatible "mediatek,mt6631-fm", property
    # "lna-gpios" (dts/mt6768-xiaomi-merlin-gps-fm.dtso). Without the node the driver still loads and works on the long
    # (wired headset) antenna; stock would refuse to load.
    sub(M, r"#include <linux/gpio\.h>\n", "#include <linux/gpio/consumer.h>\n#include <linux/of.h>\n", expect=1)
    sub(M, r"#define FM_LAN_ENABLE    398 /\* ana swtich gpio73 \*/\n",
        lambda m: (
        "/* PORT74: stock used legacy GPIO 398 (= GPIO73, \"ana swtich\"); see port_fm_lna_get() */\n"
        "static struct gpio_desc *port_fm_lna;\n\n"
        "static void port_fm_lna_set(int on)\n{\n"
        "\tif (port_fm_lna)\n\t\tgpiod_set_value_cansleep(port_fm_lna, on);\n}\n\n"
        "static void port_fm_lna_get(void)\n{\n"
        "\tstruct device_node *np = of_find_compatible_node(NULL, NULL, \"mediatek,mt6631-fm\");\n"
        "\tstruct gpio_desc *d;\n\n"
        "\tif (!np) {\n"
        "\t\tpr_warn(\"fm: no mediatek,mt6631-fm node: short antenna LNA switch (GPIO73) not driven\\n\");\n"
        "\t\treturn;\n\t}\n"
        "\td = fwnode_gpiod_get_index(of_fwnode_handle(np), \"lna\", 0, GPIOD_OUT_LOW, \"fm_lan_enable\");\n"
        "\tof_node_put(np);\n"
        "\tif (IS_ERR(d)) {\n"
        "\t\tpr_warn(\"fm: lna-gpios not usable (%ld): short antenna LNA switch not driven\\n\", PTR_ERR(d));\n"
        "\t\treturn;\n\t}\n"
        "\tport_fm_lna = d;\n"
        "\tpr_info(\"fm: short antenna LNA switch from the device tree\\n\");\n}\n"),
        expect=1)
    sub(M, r"gpio_set_value\(FM_LAN_ENABLE, 1\);", "port_fm_lna_set(1);", expect=1)
    sub(M, r"\tret = gpio_request\(FM_LAN_ENABLE, \"fm_lan_enable\"\);\n\tif \(ret < 0\) \{\n"
           r"\t\tprintk\(\"%s, request fm lan enable failed\\n\", __func__\);\n\t\treturn ret;\n\t\}\n"
           r"\tgpio_set_value\(FM_LAN_ENABLE, 0\);\n",
        "\tport_fm_lna_get();\n", expect=1)
    sub(M, r"gpio_set_value\(FM_LAN_ENABLE, 0\);", "port_fm_lna_set(0);", expect=1)
    # release the line when the module goes
    sub(M, r"(\tremove_proc_entry\(FM_PROC_FILE, NULL\);\n\tfm_cdev_destroy\(fm\);\n)",
        r"\1\tif (port_fm_lna) {\n\t\tgpiod_put(port_fm_lna);\n\t\tport_fm_lna = NULL;\n\t}\n", expect=1)

print("port74 gps/fm fixups applied:", " ".join(ONLY))
