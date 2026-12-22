#!/usr/bin/env python3
"""Copies the kernel modules the viewer needs, unpacked, with a load order that puts what each one needs first."""
import gzip, os, sys
src, dst = sys.argv[1:]
WANT = """hv_vmbus hv_storvsc hv_netvsc hyperv_drm hyperv_keyboard hid_hyperv hv_utils
usbcore xhci_pci_renesas vmd xhci_pci ehci_pci usb_storage uas sd_mod nvme ahci sdhci_pci sdhci_acpi mmc_block virtio_pci virtio_blk virtio_scsi vmw_pvscsi mptspi mptsas
nls_ascii nls_utf8 nls_cp437 nls_iso8859_1 vfat efivarfs af_packet i915 gma500_gfx virtio_gpu bochs vmwgfx vboxvideo
realtek intel_xway micrel smsc broadcom marvell at803x motorcomm r8169 igb igc e1000 e1000e atlantic alx atl1c atl1e atl2 tg3 dwmac_intel ixgbe i40e 8139too 8139cp forcedeth sky2 jme via_rhine via_velocity vmxnet3 pcnet32
r8152 r8153_ecm asix cdc_ncm smsc95xx smsc75xx lan78xx ax88179_178a cdc_ether virtio_net usbhid hid_generic iTCO_wdt sp5100_tco i2c_i801""".split()
dep = {a: b.split() for a, b in (l.strip().split(":", 1) for l in open(src + "/modules.dep"))}
key = lambda p: os.path.basename(p).split(".ko")[0].replace("-", "_")
name, builtin = {key(p): p for p in dep}, {key(p) for p in open(src + "/modules.builtin").read().split()}
soft = {}
for l in open(src + "/modules.softdep"):
    w = l.split()
    if len(w) > 2 and w[0] == "softdep" and "pre:" in w: soft[w[1].replace("-", "_")] = [x.replace("-", "_") for x in w[w.index("pre:") + 1:] if not x.endswith(":")]
order = []
def add(p):
    if p in order: return
    for d in reversed(dep[p]): add(d)
    for s in soft.get(key(p), []):
        if s in name: add(name[s])
    if p not in order: order.append(p)
for w in WANT:
    if w in name: add(name[w])
    elif w not in builtin: sys.exit("no module " + w)
os.makedirs(dst, exist_ok=True)
for p in order:
    d = open(os.path.join(src, p), "rb").read()
    open(os.path.join(dst, key(p) + ".ko"), "wb").write(gzip.decompress(d) if p.endswith(".gz") else d)
open(dst + "/order", "w").write("".join(key(p) + ".ko\n" for p in order))
