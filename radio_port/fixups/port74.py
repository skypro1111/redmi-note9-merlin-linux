#!/usr/bin/env python3
"""Source fixups for building the lancelot-patched 4.14 connsys stack against
the mt6768-mainline 7.4-rc kernel. Run in /src/port on a clean git checkout.
Every edit asserts that it matched, so a silent no-op is impossible."""
import re, sys, pathlib

ROOT = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "/src/port")
G = "connectivity/wlan/core/gen4m/os/linux/"
C = "connectivity/common/common_main/"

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

# ---------------------------------------------------------------- procfs ---
def proc_fix(rel):
    def fn(s):
        handlers = set(re.findall(r"\.proc_(?:read|write)\s*=\s*(\w+)", s))
        readers = set(re.findall(r"\.proc_read\s*=\s*(\w+)", s))
        assert handlers, rel
        s = re.sub(r"\.proc_read(\s*=)", r".proc_read_buf\1", s)
        s = re.sub(r"\.proc_write(\s*=)", r".proc_write_buf\1", s)
        # prototypes + definitions of the handlers: buffer is a kernel pointer now
        for h in handlers:
            def strip(m):
                return re.sub(r"\bconst\s+char\s+__user\s*\*|\bchar\s+__user\s*\*|\bconst\s+char\s*\*", "char *", m.group(0))
            s, k = re.subn(r"\b%s\s*\([^)]*\)" % re.escape(h), strip, s)
        # every copy to "user" happens inside a read handler and is checked
        # against that handler's count argument (see port_compat74.h)
        total = s.count("copy_to_user(")
        done = 0
        for h in sorted(readers):
            m = re.search(r"\b%s\s*\(([^)]*)\)\s*\{" % re.escape(h), s)
            assert m, f"{rel}: definition of {h} not found"
            params = [p.strip() for p in m.group(1).split(",")]
            assert len(params) == 4, (rel, h, params)
            cnt = re.search(r"(\w+)$", params[2]).group(1)
            end = s.index("\n}\n", m.end())
            body, k = re.subn(r"\bcopy_to_user\(([^;]*?)\)(\s*[;)])",
                              lambda c: "port_proc_copy_to(%s, %s)%s" % (c.group(1), cnt, c.group(2)),
                              s[m.end():end])
            done += k
            s = s[:m.end()] + body + s[end:]
        assert done == total, f"{rel}: {done} of {total} copy_to_user converted"
        s = s.replace("copy_from_user(", "port_proc_copy_from(")
        return s
    edit(rel, fn)

# the one seq_file entry: procfs drives the seq_file itself now
sub(G + "gl_proc.c",
    r"static int procEfuseDumpOpen\(struct inode \*inode, struct file \*file\)\n\{\n"
    r"\tstatic const struct seq_operations procEfuseDump_ops = \{\n(.*?)\n\t\};\n\n"
    r"\treturn seq_open\(file, &procEfuseDump_ops\);\n\}\n",
    lambda m: "/* PORT74 */\nstatic const struct seq_operations procEfuseDump_ops = {\n"
              + m.group(1).replace("\t\t", "\t") + "\n};\n",
    expect=1, flags=re.S)
sub(G + "gl_proc.c",
    r"\t\.proc_open = procEfuseDumpOpen,\n\t\.proc_read = seq_read,\n"
    r"\t\.proc_lseek = seq_lseek,\n\t\.proc_release = seq_release,\n",
    "\t.proc_seq_ops = &procEfuseDump_ops,\n", expect=1)

for f in (G + "gl_proc.c", C + "linux/wmt_proc_dbg.c", C + "linux/wmt_dbg.c",
          C + "linux/wmt_user_proc.c", C + "linux/stp_sdio.c", G + "gl_kal.c"):
    proc_fix(f)

# ------------------------------------------------------------------ btif ---
sub("btif/common/mtk_btif.c", r"class_create\(THIS_MODULE,\s*", "class_create(", expect=1)
sub("btif/common/mtk_btif.c",
    r"struct platform_driver mtk_btif_dev_drv = \{\n\t\.probe = mtk_btif_probe,\n\t\.remove = mtk_btif_remove,",
    "/* PORT74: platform ->remove() returns void */\n"
    "static void port_btif_remove(struct platform_device *pdev)\n{\n\tmtk_btif_remove(pdev);\n}\n\n"
    "struct platform_driver mtk_btif_dev_drv = {\n\t.probe = mtk_btif_probe,\n\t.remove = port_btif_remove,",
    expect=1)
# sched_setscheduler() is not exported to modules; sched_set_fifo() is the supported way
sub("btif/common/mtk_btif.c",
    r"i_ret = sched_setscheduler\(p_btif->p_task, policy,\s*&param\);",
    "(void)policy;\n\t\t\tsched_set_fifo(p_btif->p_task);\n\t\t\ti_ret = 0;", expect=1)
mk = ROOT / "btif/common/Makefile"   # already obj-m in the volume's git baseline
if "obj-y += btif.o" in mk.read_text():
    sub("btif/common/Makefile", r"obj-y \+= btif\.o", "obj-m += btif.o", expect=1)

# ------------------------------------------------------- wmt platform -----
sub(C + "platform/mt6768.c", r"KERNEL_clk_buf_ctrl\(CLK_BUF_CONN,",
    "connectivity_export_clk_buf_ctrl(1 /* CLK_BUF_CONN */,", expect=2)

# syscore: ops take a data pointer and are registered through struct syscore
sub(C + "platform/mtk_wcn_consys_hw.c",
    r"static struct syscore_ops wmt_dbg_syscore_ops = \{\n\t\.suspend = mtk_wmt_suspend,\n\t\.resume = mtk_wmt_resume,\n\};",
    "/* PORT74 */\n"
    "static int port_wmt_syscore_suspend(void *data)\n{\n\treturn mtk_wmt_suspend();\n}\n\n"
    "static void port_wmt_syscore_resume(void *data)\n{\n\tmtk_wmt_resume();\n}\n\n"
    "static const struct syscore_ops wmt_dbg_syscore_ops = {\n"
    "\t.suspend = port_wmt_syscore_suspend,\n\t.resume = port_wmt_syscore_resume,\n};\n\n"
    "static struct syscore wmt_dbg_syscore = {\n\t.ops = &wmt_dbg_syscore_ops,\n};",
    expect=1)
sub(C + "platform/mtk_wcn_consys_hw.c", r"\bregister_syscore_ops\(&wmt_dbg_syscore_ops\)", "register_syscore(&wmt_dbg_syscore)", expect=1)
sub(C + "platform/mtk_wcn_consys_hw.c", r"\bunregister_syscore_ops\(&wmt_dbg_syscore_ops\)", "unregister_syscore(&wmt_dbg_syscore)", expect=1)

# EMI MPU: the regions are requested from the project's TF-A by the shim
sub(C + "platform/mt6768.c",
    r"(static INT32 consys_emi_mpu_set_region_protection\(VOID\)\n\{\n)(#ifdef CONFIG_MTK_EMI)",
    r"\1\t/* PORT74: region 26 = the consys EMI block, AP + CONN read/write */\n"
    r"\tport_emimpu_set(26, gConEmiPhyBase, gConEmiSize);\n\2", expect=1)
sub(G + "plat/mt6768/plat_priv.c", r"\nint32_t kalGetFwFlavor\(uint8_t \*flavor\)",
    """
#ifndef CONFIG_MTK_EMI
/*
 * PORT74. Downstream also moves region 25 (the WiFi firmware window inside the
 * consys EMI block) between "AP may write" for the download and "CONN only"
 * afterwards. The mainline TF-A serves regions 26 and 29 only, and region 26
 * already gives both the AP and CONN that window, so there is nothing to do.
 */
void kalSetEmiMpuProtection(phys_addr_t emiPhyBase, bool enable)
{
}

/* region 29 = the WiFi driver's reserved memory (rings and buffers) */
void kalSetDrvEmiMpuProtection(phys_addr_t emiPhyBase, uint32_t offset,
			       uint32_t size)
{
	port_emimpu_set(29, emiPhyBase + offset, size);
}
#endif

int32_t kalGetFwFlavor(uint8_t *flavor)""", expect=1)

# prior-art experiment switches: make the two that matter for bring-up
# settable at load time instead of compile time
sub(C + "core/wmt_ic_soc.c", r"static const int port_addr0_pda = 0x11;",
    "static int port_addr0_pda = 0x11;\n"
    "module_param(port_addr0_pda, int, 0644);\n"
    "MODULE_PARM_DESC(port_addr0_pda, \"low byte of the MCU patch address sent to the chip; <0 = whatever userspace registered\");",
    expect=1)
sub(C + "core/wmt_ic_soc.c", r"static const int port_force_normal_patch = 0;",
    "static int port_force_normal_patch;\n"
    "module_param(port_force_normal_patch, int, 0644);\n"
    "MODULE_PARM_DESC(port_force_normal_patch, \"1 = download the MCU patch the non-PDA way\");",
    expect=1)

# The prior art cut the MCU patch fragments from 1000 to 256 bytes. This phone's
# stock kernel sends 1000 (26 fragments, see stock_connsys_power_cycle_dmesg.txt),
# so keep their value as the default but make it settable.
sub(C + "core/wmt_ic_soc.c", r"#define DEFAULT_PATCH_FRAG_SIZE \(256\)",
    "static int port_patch_frag_size = 256;\n"
    "module_param(port_patch_frag_size, int, 0644);\n"
    "MODULE_PARM_DESC(port_patch_frag_size, \"MCU patch fragment size, 64..1000 (stock: 1000)\");\n"
    "#define DEFAULT_PATCH_FRAG_SIZE (clamp(port_patch_frag_size, 64, 1000))",
    expect=1)

# -------------------------------------------------------------- cfg80211 ---
WRAP = r'''
/*
 * PORT74: cfg80211 now passes the wireless_dev and the key type to the key and
 * station ops, and hands remain_on_channel/mgmt_tx a cookie it allocated
 * itself. The key/station wrappers are exact. The two cookie wrappers are NOT:
 * the driver still invents its own cookie for the later ready_on_channel /
 * mgmt_tx_status events, so P2P and offchannel TX need real work. Plain STA
 * (scan/connect/WPA2) does not use them.
 */
static int port_cfg_add_key(struct wiphy *wiphy, struct wireless_dev *wdev,
			    int link_id, u8 key_index,
			    enum nl80211_key_type type, const u8 *mac_addr,
			    struct key_params *params)
{
	if (!wdev->netdev)
		return -EOPNOTSUPP;
	return mtk_cfg_add_key(wiphy, wdev->netdev, link_id, key_index,
			       type == NL80211_KEYTYPE_PAIRWISE, mac_addr,
			       params);
}

static int port_cfg_get_key(struct wiphy *wiphy, struct wireless_dev *wdev,
			    int link_id, u8 key_index,
			    enum nl80211_key_type type, const u8 *mac_addr,
			    void *cookie,
			    void (*callback)(void *cookie, struct key_params *))
{
	if (!wdev->netdev)
		return -EOPNOTSUPP;
	return mtk_cfg_get_key(wiphy, wdev->netdev, link_id, key_index,
			       type == NL80211_KEYTYPE_PAIRWISE, mac_addr,
			       cookie, callback);
}

static int port_cfg_del_key(struct wiphy *wiphy, struct wireless_dev *wdev,
			    int link_id, u8 key_index,
			    enum nl80211_key_type type, const u8 *mac_addr)
{
	if (!wdev->netdev)
		return -EOPNOTSUPP;
	return mtk_cfg_del_key(wiphy, wdev->netdev, link_id, key_index,
			       type == NL80211_KEYTYPE_PAIRWISE, mac_addr);
}

static int port_cfg_set_default_mgmt_key(struct wiphy *wiphy,
					 struct wireless_dev *wdev,
					 int link_id, u8 key_index)
{
	if (!wdev->netdev)
		return -EOPNOTSUPP;
	return mtk_cfg_set_default_mgmt_key(wiphy, wdev->netdev, link_id,
					    key_index);
}

static int port_cfg_get_station(struct wiphy *wiphy, struct wireless_dev *wdev,
				const u8 *mac, struct station_info *sinfo)
{
	if (!wdev->netdev)
		return -EOPNOTSUPP;
	return mtk_cfg_get_station(wiphy, wdev->netdev, mac, sinfo);
}

#if CFG_SUPPORT_TDLS
static int port_cfg_change_station(struct wiphy *wiphy,
				   struct wireless_dev *wdev, const u8 *mac,
				   struct station_parameters *params)
{
	if (!wdev->netdev)
		return -EOPNOTSUPP;
	return mtk_cfg_change_station(wiphy, wdev->netdev, mac, params);
}

static int port_cfg_add_station(struct wiphy *wiphy, struct wireless_dev *wdev,
				const u8 *mac,
				struct station_parameters *params)
{
	if (!wdev->netdev)
		return -EOPNOTSUPP;
	return mtk_cfg_add_station(wiphy, wdev->netdev, mac, params);
}
#endif

static int port_cfg_del_station(struct wiphy *wiphy, struct wireless_dev *wdev,
				struct station_del_parameters *params)
{
	if (!wdev->netdev)
		return -EOPNOTSUPP;
	return mtk_cfg_del_station(wiphy, wdev->netdev, params);
}

static int port_cfg_remain_on_channel(struct wiphy *wiphy,
				      struct wireless_dev *wdev,
				      struct ieee80211_channel *chan,
				      unsigned int duration, u64 cookie,
				      const u8 *rx_addr)
{
	u64 drv_cookie = cookie;

	return mtk_cfg_remain_on_channel(wiphy, wdev, chan, duration,
					 &drv_cookie);
}

static int port_cfg_mgmt_tx(struct wiphy *wiphy, struct wireless_dev *wdev,
			    struct cfg80211_mgmt_tx_params *params, u64 cookie)
{
	u64 drv_cookie = cookie;

	return mtk_cfg_mgmt_tx(wiphy, wdev, params, &drv_cookie);
}

static struct cfg80211_ops mtk_cfg_ops = {
	.add_virtual_intf = mtk_cfg_add_iface,'''

def cfg_fix(s):
    head = "static struct cfg80211_ops mtk_cfg_ops = {\n\t.add_virtual_intf = mtk_cfg_add_iface,"
    assert s.count(head) == 1
    a, b = s.split(head)
    end = b.index("\n};")
    table, rest = b[:end], b[end:]
    for op in ("add_key", "get_key", "del_key", "set_default_mgmt_key", "get_station", "change_station",
               "add_station", "del_station", "remain_on_channel", "mgmt_tx"):
        table, k = re.subn(r"(\.%s = )mtk_cfg_%s," % (op, op), r"\1port_cfg_%s," % op, table)
        assert k == 1, op
    return a + WRAP + table + rest
edit(G + "gl_init.c", cfg_fix)

sub(G + "gl_init.c", r"static const struct net_device_ops wlan_netdev_ops = \{",
    "/* PORT74: ndo_do_ioctl is gone; private ioctls arrive here */\n"
    "static int port_wlan_siocdevprivate(struct net_device *dev, struct ifreq *ifr,\n"
    "\t\t\t\t    void __user *data, int cmd)\n{\n\treturn wlanDoIOCTL(dev, ifr, cmd);\n}\n\n"
    "static const struct net_device_ops wlan_netdev_ops = {", expect=1)
sub(G + "gl_init.c", r"\.ndo_do_ioctl = wlanDoIOCTL,", ".ndo_siocdevprivate = port_wlan_siocdevprivate,", expect=1)

sub(G + "gl_p2p.c", r"const struct net_device_ops p2p_netdev_ops = \{",
    "/* PORT74: ndo_do_ioctl is gone; private ioctls arrive here */\n"
    "static int port_p2p_siocdevprivate(struct net_device *dev, struct ifreq *ifr,\n"
    "\t\t\t\t   void __user *data, int cmd)\n{\n\treturn p2pDoIOCTL(dev, ifr, cmd);\n}\n\n"
    "const struct net_device_ops p2p_netdev_ops = {", expect=1)
sub(G + "gl_p2p.c", r"\.ndo_do_ioctl = p2pDoIOCTL,", ".ndo_siocdevprivate = port_p2p_siocdevprivate,", expect=1)

sub(G + "gl_p2p_kal.c", r"(cfg80211_(?:new|del)_sta\(prP2pGlueInfo->aprRoleHandler)(,)",
    r"\1->ieee80211_ptr\2", expect=2)


# ------------------------------------------------- netdev MAC address ------
# net_device->dev_addr is const since 5.17 and tracked by the core: writing it with memcpy
# compiles with a warning and trips WARN in dev_addr_check() at "ip link set up".
MEMCPY_DEV_ADDR = r"(?:kalMemCopy|memcpy)\(\s*([^,;]+?)->dev_addr,\s*([^;]+?),\s*(?:ETH_ALEN|PARAM_MAC_ADDR_LEN|MAC_ADDR_LEN)\s*\);"
COPY_DEV_ADDR = r"COPY_MAC_ADDR\(\s*([^,;]+?)->dev_addr,\s*([^;]+?)\);"
SET = r"eth_hw_addr_set(\1, (const u8 *)(\2));"
sub(G + "gl_init.c", MEMCPY_DEV_ADDR, SET, expect=2)
sub(G + "gl_init.c", COPY_DEV_ADDR, SET, expect=1)
sub(G + "gl_p2p.c", MEMCPY_DEV_ADDR, SET, expect=1)
sub(G + "gl_p2p.c", COPY_DEV_ADDR, SET, expect=1)
sub(G + "gl_p2p_cfg80211.c", MEMCPY_DEV_ADDR, SET, expect=1)
sub(G + "gl_kal.c", MEMCPY_DEV_ADDR, SET, expect=1)

# ----------------------------------------------------------- log noise ------
# One "In HIF ISR" line per ratelimit window, forever: about a line a second in the journal.
sub(G + "hif/axi/axi.c", r"\tif \(__ratelimit\(&_rs\)\)\n\t\tpr_info\(\"\[wlan\] In HIF ISR\.\\n\"\);\n", "", expect=1)


# ------------------------------------------------------------ bluetooth ----
B = "connectivity/bt/mt66xx/legacy/"
sub(B + "stp_chrdev_bt.c", r"class_create\(THIS_MODULE, ", "class_create(", expect=1)
sub(B + "fw_log_bt.c", r"class_create\(THIS_MODULE, ", "class_create(", expect=1)
# The screen on/off notifier only dumps a debug register; FB_EVENT_BLANK no longer exists.
sub(B + "stp_chrdev_bt.c", r"if \(\(event != FB_EVENT_BLANK\)\)", "if (1) /* PORT74: no FB_EVENT_BLANK */", expect=1)
sub(B + "stp_chrdev_bt.c", r"ret = fb_register_client\(&bt_fb_notifier\);", "ret = 0; /* PORT74 */", expect=1)
sub(B + "stp_chrdev_bt.c", r"\tfb_unregister_client\(&bt_fb_notifier\);", "\t/* PORT74 */", expect=1)
sub(B + "dbg_bt.c",
    r"static const struct file_operations bt_dbg_fops = \{\n\t\t\.owner = THIS_MODULE,\n\t\t\.read = bt_dbg_read,\n\t\t\.write = bt_dbg_write,\n\t\};",
    "static const struct proc_ops bt_dbg_fops = {\n\t\t.proc_read = bt_dbg_read,\n\t\t.proc_write = bt_dbg_write,\n\t};", expect=1)
proc_fix(B + "dbg_bt.c")

print("port74 fixups applied")
