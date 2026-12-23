<!-- reviewed: 2026-12-23 -->
# OCTEON TX2 - Marvell CN9xxx

    PCI id     177d:b200   (VF 177d:b203)
    driver     octep_tx2_offer and companions (lab only)
    platforms  xgs1ul, xgs1ul_4x80, xgs2u, xgs2ub
    hardware   XGS 4500r1 under SFOS and OPNsense 26.7
    state      Eight copper interfaces up together, one 1 Gbit/s peer. VLAN and local PF tested.

## XGS 4500r1 under SFOS

One XGS 4500r1 running SFOS 22.0.3 MR-3 Build 576 reported assembly `AMDA0203-0002` at
DPDK startup. The [recorded fields](../../tools/fixtures/xgs4500r1.json) combine the host's
PCI configuration and sysfs with the existing startup logs. No modules were loaded or stopped,
no BARs were mapped and no traffic was captured. The CN9265 part number below comes from the
board file. The PCI ID alone cannot distinguish the different boards.

The x86 host runs Linux 6.6.116. Its management jack has a separate Intel controller
(`8086:1533`, `igb`). The twelve front ports all reported the PPORT driver, with the same
lower interface `oct0` (OCTNIC on `177d:b200`, named `mux_dev0` in sysfs). The host startup
script selects the OCTEON TX2 branch by that PCI ID. It loads `mv_pport`, `octeon_drv`,
`mgmt_net`, `octnic` and `mv_nwa_host` in that order. NetAgent reported three switches and
seven SoC ports. The status in `/sys/kernel/nwa_pports/status` was 1 (ports created).

| Front label | Original name in xgs-host.log | fp_lifindex in sysfs |
|---|---|---|
| Port1 through Port8 | pport_l6s2p4 through pport_l6s2p11 | 4 through 11 |
| PortF1 | pport_l3 | 1 |
| PortF2 | pport_l2 | 0 |
| PortF3 | pport_l5 | 3 |
| PortF4 | pport_l4 | 2 |

These are software interface indices. On the XGS 4500r1, separate
FreeBSD ingress tests measured `0x8446` on Port1, `0x8546` on Port2
and [`0x8646` through `0x8b46`](../octeontx/tx2-lab.md#ports-3-through-8-on-2026-12-23)
in steps of `0x100` on Port3 through Port8. The four SFP+ jacks
still need packet measurements.

The SFOS host bound all 16 enabled `177d:b203` virtual functions to
`vfio-pci`. The NPU logged 16 rings for VF0, one per VFx and 16 VFs
in its SDP negotiation. Assigning a VF to each jack would not
reproduce the observed interface structure.

### Two different readiness checks

* The NPU startup log records a scratch write of `0x02000000abcdabcd`. The low word matches
  `OCTEP_READY_MAGIC` in [the XGS 3300 driver](../../contrib/octep/octep.h). Interpreting the
  upper word as that driver does gives a candidate table offset of 32 MiB. The same log names
  four 1 MiB facilities, `control`, `mgmt-netdev`, `nwa` and `rpc`. These match the functions
  handled by [octep](../../contrib/octep/octep.c). The register address ends in `205e0`,
  consistent with [Marvell's CN9K definition](https://github.com/MarvellEmbeddedProcessors/pcie_ep_octeon_host/blob/feff516abfa141766045a2d4d91a38d74e4ff445/drivers/octeon_ep/octep_regs_cn9k_pf.h#L64-L65).
  The CN83XX code uses `0x20180`. Both BAR2 (256 MiB) and BAR4 (64 MiB) could fit the offset.
  The later FreeBSD snapshot below confirmed BAR4 and version 0.2 on this appliance.
* [Marvell's FreeBSD reference driver](https://github.com/MarvellEmbeddedProcessors/pcie_ep_octeon_host/blob/feff516abfa141766045a2d4d91a38d74e4ff445/drivers/octeon_ep/octep_main.c#L1470-L1497)
  accepts the physical function but [waits for up to 30 seconds](https://github.com/MarvellEmbeddedProcessors/pcie_ep_octeon_host/blob/feff516abfa141766045a2d4d91a38d74e4ff445/drivers/octeon_ep/octep_main.c#L1743-L1774)
  for byte 8 of vendor-specific extended capability (VSEC) `0x00a3` to equal 1. Here the
  capability was at `0x4c8`. All 32 samples at one-second intervals read 0 at `0x4d0` while
  the SFOS host driver reported RUNNING. This measures a running system only. The value during
  the later FreeBSD preflight was also zero.

Keep the CN83XX probe restricted to `177d:a300`. On the XGS 4500r1 an
isolated peer exchanged TCP and UDP data with FreeBSD over IPv4 and
IPv6 on [Port1](../octeontx/tx2-lab.md#port1-traffic-on-2026-12-22),
[Port2](../octeontx/tx2-lab.md#port2-on-the-same-target) and
[Ports 3 through 8](../octeontx/tx2-lab.md#ports-3-through-8-on-2026-12-23)
in separate sessions at 1 Gbit/s full duplex. A later
[live cable move](../octeontx/tx2-lab.md#eight-interfaces-and-one-live-cable)
kept all eight interfaces administratively up. Higher link speeds,
SFP+ operation, concurrent traffic on two physical links, port isolation
and OPNsense firewall enforcement still need physical tests.

### Reading the PCI status

Run the [probe](../../tools/tx2_probe.py) with Python 3.9 or later from the repository root.
The offline mode uses the recorded fields above and works without an appliance.

    python3 tools/tx2_probe.py --replay

On an isolated FreeBSD or OPNsense lab XGS 4500r1, the live mode checks SMBIOS product and
revision, selects exactly one physical function using `pciconf -l`, then uses `pciconf -r` for
extended capability headers, VSEC IDs and the firmware status field. It never loads a module,
accesses BAR memory or sets the ready bit. Access restrictions on /dev/pci or the system
securelevel may prevent the read. A failed read is an error, never a zero status sample.

    python3 tools/tx2_probe.py --live

Exit 0 means the inspection completed. A missing VSEC yields null for both the offset and
status. Only status 1 sets `marvell_ready` to true. This describes one check in the reference
driver. It says nothing about the mailbox, link state or packet delivery. The `driver` field
stays null because TX2 still requires separate lab modules. Only the offline modes include
scratch data. The separate native survey below reads BAR0.

### Passive verification from a Git checkout

On the isolated appliance, run the [checkout verifier](../../install/verify.sh)
from the repository root with Python 3.9 or later available.

    sh install/verify.sh

Since `f984b8cd` this copy selects the TX2 check only when
[board.sh](../../src/opnsense/scripts/xgs/board.sh) exits with status 2 and prints
`4500r1 octeontx2 nodriver`. A supported assembly such as the XGS 3300
keeps its existing checks. The installed verifier has no TX2 probe.

The check requires host planar `AMDA0209-0002`, distinct from the NPU
board file `AMDA0203-0002`. It rejects a competing `177d:a300` or
`11ab:7080` endpoint and uses the live PCI probe above. Look for the
VSEC status byte, an absent VSEC or an unconfirmed identity or read.
The verifier loads no module and makes no port assignments.

**Expect exit 1 on this path even after a successful PCI read.**
The verifier cannot certify the front ports for production. It reports
CPU temperature separately. The [offline regression](../../tools/test-tx2-verify.py)
uses simulated SMBIOS and PCI replies and runs with `python3 tools/test-tx2-verify.py`.

## XGS 4500r1 live boot on 2026-12-18

The [sanitized recording](../../tools/fixtures/xgs4500r1-opnsense.json) covers one
OPNsense 26.7 amd64 live session. It separates the x86 host from the Linux endpoint.
No SSD installation, NPU update, PCI configuration write by the probes, BAR write,
DMA setup, VF enablement or network driver attachment was performed. The installer
and CN83XX probe remain unchanged.

### Measured on the x86 host

* SMBIOS returned Sophos, XGS, 4500r1, planar revision 06. The assembly prefix
  extracted with the rule in `models.py:assembly_of()` was **AMDA0209-0002**.
  The SFOS DPDK log and the board file name **AMDA0203-0002**. Keep the two
  identifiers separate. Their relationship has not been established.
* Intel `8086:1533` was `igb0` at `pci0:3:0:0`. It had no carrier. The live
  image advertised SSH. All appliance work used the 115200 baud serial console.
* One unattached `177d:b200` rev 00 at `pci0:9:0:0`, class 028000, command
  0x0002 (memory decoding only), PCIe 16 GT/s x8. All three 64-bit memory BARs
  enabled, sizes 8/256/64 MiB in order. MSI-X advertised 80 messages, table and
  PBA in BAR0. SR-IOV advertised 128 VFs with device ID b203 and had zero
  configured. SFOS enabled 16. The displayed AER summary remained 0 fatal,
  0 non-fatal and 1 corrected before and after the BAR checks.
* The original Python probe ran unchanged. The VSEC at 0x4c8 was ID 00a3,
  revision 1, length 12. All 32 one-second samples of byte 0x4d0 were zero.
  This agrees with SFOS. Neither run sampled the early boot transition.
* A separate BAR0 survey read **0x02000000abcdabcd** at **0x205e0** in all
  32 one-second samples. The initial survey refused PCIe MAC 2 before reading
  ring control because its limit was 1. The endpoint source permits PEM 2.
  After correcting the bound, EPF_RINFO at 0x205f0 and MAC_PF_RING_CTL(2) at
  0x2c020 both returned zero on repeated reads. The PCIe MAC selector has no
  relationship established here to the numbering on the front panel.

### Firmware publication, observed on both sides

The NPU boot log reported its scratch write at about 48.8 seconds. The host
read the same word. A single native kernel snapshot confirmed **PCI BAR4
+ 0x02000000**, version **0.2**, PEM **2**. The fifth record was zero. The
table contained the value 0x03c00040 for GICD. The interrupt controller itself
was never mapped or read.

| Facility | BAR4 offset | Size | First host-to-target SPI | Count |
|---|---:|---:|---:|---:|
| control | 0x02000000 | 1 MiB | 152 | 1 |
| mgmt-netdev | 0x02100000 | 1 MiB | 153 | 1 |
| nwa | 0x02200000 | 1 MiB | 154 | 1 |
| rpc | 0x02300000 | 1 MiB | 155 | 5 |

At management offsets 128 and 256 the two 64-bit words were 0 (host down)
and 1 (target ready). The target had `mvmgmt0` down. At NWA offsets 0 and 4
the words were both zero. The CN83XX implementation expects a cookie and a
body offset there. A running NetAgent process on the NPU therefore does not
establish a usable host channel. No mailbox messages, doorbells or packets
were exchanged. Version 0.2 identifies the table alone.

Source evidence for the reads, with no imported driver code:

* Marvell's historical GPL-2.0 [octeon_wait_for_npu_base()](https://github.com/MarvellEmbeddedProcessors/pcie_ep_octeon_target/blob/e430692baf5bee377a93a2b7ec857f58a43ac9b6/host/drivers/legacy/modules/driver/src/host/osi/octeon_device.c#L1612-L1676)
  follows `mmio[2]` on CN9xxx, [mapped to PCI BAR4](https://github.com/MarvellEmbeddedProcessors/pcie_ep_octeon_target/blob/e430692baf5bee377a93a2b7ec857f58a43ac9b6/host/drivers/legacy/modules/driver/src/host/linux/kernel/drv/octeon_main.c#L235).
  The [endpoint](https://github.com/MarvellEmbeddedProcessors/pcie_ep_octeon_target/blob/e430692baf5bee377a93a2b7ec857f58a43ac9b6/target/drivers/pcie_ep/src/ep_base.c#L426-L439)
  publishes the scratch word. See the [map fields](https://github.com/MarvellEmbeddedProcessors/pcie_ep_octeon_target/blob/e430692baf5bee377a93a2b7ec857f58a43ac9b6/target/drivers/pcie_ep/src/barmap.h#L10-L96)
  and [management states](https://github.com/MarvellEmbeddedProcessors/pcie_ep_octeon_target/blob/e430692baf5bee377a93a2b7ec857f58a43ac9b6/target/drivers/mgmt_net/bar_space_mgmt_net.h#L11-L46).
* The [FreeBSD CN9K PF implementation](https://github.com/MarvellEmbeddedProcessors/pcie_ep_octeon_host/blob/feff516abfa141766045a2d4d91a38d74e4ff445/drivers/octeon_ep/octep_cn9k_pf.c#L168-L186)
  and [register definitions](https://github.com/MarvellEmbeddedProcessors/pcie_ep_octeon_host/blob/feff516abfa141766045a2d4d91a38d74e4ff445/drivers/octeon_ep/octep_regs_cn9k_pf.h#L60-L80)
  establish the ring survey fields. The consulted files carry three-clause BSD notices.
  This project's diagnostic uses independently written code and interface facts.

### The NPU is running and waiting for the host

On this boot the host UART at I/O port 0x3e8 was `/dev/cuau2`. It initially
returned no bytes. Its interrupt count stopped changing and one terminal setup
blocked until cancelled. Following the recovery in `xgs/npu-run.sh`, the idle
host UART was detached and attached again by its ACPI handle, twice over the
session. This recovered a Linux login at 115200. One command was truncated
during an interruption. Only complete, corroborated readings are used here.
The NPU console was logged out after inspection.

* The live NPU reported Linux 4.14.207-10.22.03 aarch64. The device tree model
  was `Marvell OcteonTX CN96XX board`. CN9265 remains a board-file identification.
  `pcie_ep` reported epf_num 8 and pem_num 2. `mgmt_net`, `mv_nwa_target`,
  `octeontx2_sdp` and `slipf` were present under /sys/module. The CN83XX
  `slipf/parameters/pci_port` path was absent. There were eth0 through eth6
  on the target. No tag or jack assignment follows from these names.
* The endpoint Linux booted and published its facilities without the SFOS host
  stack. This establishes runtime presence on this boot. The origin and integrity
  of the firmware image and behavior across power cycles were not tested.
* The NPU's own SDP PF was `177d:a0f6`. It reported 49 total VFs, zero enabled.
  Its `rvu-sdp@0` device tree had pf-srn 0, num-pf-rings 0 and num-vf-rings
  bytes `00 00 00 40 00 00 00 01`. The boot log reported `Ring info 0xc10006`.
  These values belong to the target, separate from the host's 128-VF capability.
* The live launcher `/opt/sophos/usfp/octtx2/usfp_startup_octtx2.sh` selects
  device a0f6 and sleeps while `sdp_ring_attr/sdp_vf0_rings` is absent
  (lines 433–442). That attribute was missing and the launcher had a sleeping
  child. The target kernel exposed `sdp_host_handshake_fn` and the two ring
  attribute functions.

### Identifying the SDP exchange

The historical [CN93xx host exchange](https://github.com/MarvellEmbeddedProcessors/pcie_ep_octeon_target/blob/43c260ad1f7beb25a15c4644c82995ef858f7d57/host/drivers/legacy/modules/driver/src/host/osi/cn93xx_pf_device.c#L1239-L1339)
and the [target implementation](https://github.com/wkang2050/linux-yocto/blob/c21bc816fb909dc564eb2666e4635b64f0e8b9a6/drivers/soc/marvell/octeontx2-sdp/sdp.c#L1068-L1097)
are GPL-2.0 references. The latter is a different Linux tree. It [publishes](https://github.com/wkang2050/linux-yocto/blob/c21bc816fb909dc564eb2666e4635b64f0e8b9a6/drivers/soc/marvell/octeontx2-sdp/sdp.c#L1317-L1337)
a word whose fields are direction [1:0], rings per additional VF [9:2],
VF0 rings [17:10], additional VFs [25:18] and PF start [33:26]. Decoding
the live boot log gives direction 2, **64/1/48** in VF0/VFx/VF order and
start 0. The independent device tree and VF capacity agree. The earlier
SFOS log recorded **16/1/16 after negotiation**. The two observations describe
different stages. The host ring count of zero precludes queue setup.

The old host first claims ring 0 through a control write and exchanges
information via the ring 0 packet counter. Marvell later [removed this
exchange](https://github.com/MarvellEmbeddedProcessors/pcie_ep_octeon_target/commit/42ba435f5cb7258e4057033e44d8f72f5a7cbedb).
The reference target creates the ring attributes and enables SR-IOV after a
reply. No host access to that counter, ownership change or acknowledgement
was attempted. The BSP cross-check below narrows the protocol question. Verify ring ownership,
DMA isolation and recovery before any write. In particular do not echo the
offer, issue the CN83XX SLI handshake, post HOST_READY, or apply the modern
Marvell attach path. Recheck NWA publication after a separately reviewed handshake. This
December 18 run tested no port tags, isolation, firewall traversal or packet traffic.

### Cross-check against the Sophos BSP

The first inspection used the complete BSP extents of a partial download.
After the download finished, the length of `SFOS_OSS-22.0.3_MR-3-576.iso`
matched its declared 1,360,232 blocks of 2,048 bytes (2,785,755,136 bytes).
The local SHA-256 was
`4faf2ecfcb18628476ebaf20a48c15f7ebe2380b43c93ea0cb4344cc5cd52552`.
All six files in the three BSP subdirectories matched the initial extraction
byte for byte. This digest identifies the local image. No independent vendor
digest or comparison with the installed firmware was available.

* `BSP/kmods-marvell-host-0.1.0/kmods-marvell-host_0.1.0_b989471c68b1_dcc58f3.tar.gz`
  SHA-256 `a4845464fd979dc9687f999213462a03ef7d9bdc1f0fc056b1fc3ea63a778077`.
  Its Makefile selects `pports/drv` for normal operation. The x86-64 ELF
  `octeon_drv.ko` there declares GPL and Linux 6.6.116 vermagic. SHA-256
  `63fa3671472e7f7036b729b13c1dd714e958d7c0d05424d854e696fc787a25b1`.
* `BSP/npuos-gpl-package-2026.0213-1238-56-v22.0.Maint.040.Luzon/`
  contains the outer tar.bz2 with SHA-256
  `7cade18d1555699a57dcbe54d46064864caeac8246ffc72d00028852e94c1e8f`.
  Paths below are in its nested `gpl-package/gpl-pkg.tar.bz2` or the source
  tarballs inside it. The manifest identifies Linux SDK 10.22.03,
  `pcie_ep_octeontx` at `c5bf95b85650575727e0a81f4afbccb5eacdb63c`,
  `sdk-ext-pcie-ep` at `d133e9c8125c15b01c3f595d4cd395d5286f002b+`
  and `sdk-ext-sophos` at `7dfa1f060aeda1346c0b69ecc53b2516427e22c3`.
  The consulted SDP and endpoint C files carry GPL-2.0 notices, while
  `pcie_ep_octeontx.mk` names a proprietary licence. As with the
  [CN83XX provenance rules](../octeontx/provenance.md), only interface facts
  are recorded. No vendor implementation, binary or archive is distributed.

The SDK's Linux 4.14.76 source differs from the running 4.14.207 kernel.
In `drivers/soc/marvell/octeontx2-sdp/sdp.c`, unpatched `sdp_probe()`
uses num_pf_rings and vf_rings[0]. Applying that interpretation to this
device tree predicts 0xc00102, contradicted by the live log.
`sdk-ext-pcie-ep/patches/octeontx2/linux/0001-modify-sdp-handshake-info.patch`
selects vf_rings[0] and vf_rings[1] instead. Together with
`sdk-ext-sophos/patches/octeontx2/cn96xx/marvell-bdk/0005-change-sdp-ring-reservation.patch`
it predicts exactly **0xc10006**. The C function `sdp_host_handshake_fn()`
at lines 1057–1085 acknowledges, creates the attributes and requests
negotiated VFs plus one. An acknowledgement alone does not prove that the
later operations succeeded.

The shipped host module also differs from the generic example. Static
inspection of its .text section shows `setup_cn93xx_octeon_pf_device()`
at 0x1218b–0x121cb reading the MAC number and claiming the first ring.
`octeon_wait_fw_info()` reads 64 bits at offset 0x10080 (0x10688), tests
the direction, and on the first offer computes the VF start from the
**offered** PF span. It packs the **requested** counts into the reply
(0x107a7–0x107ff). This matches the CONFIG_PPORT branch of
`host/drivers/legacy/modules/driver/src/host/osi/cn93xx_pf_device.c`.
The inferred VF start is 64 even when the host uses only 16 PF rings.
This distinction matters to future queue bounds. The TX2 branch of
`xgs-bsp/scripts/x86/xgs-host-startup.sh` (8–9, 151–163) defaults both
requests to the logical CPU count with separate caps of 48 VFs and 63
instruction queues. Module defaults alone do not describe the SFOS run.

In `sdk-ext-sophos/patches/custom/common/pcie_ep_octeontx`, patch 0031
adds up to ten retries for an all-ones table version. The lab snapshot
instead stops on the first failed read. The TX2 DPDK patch
`octeontx2/common/dpdk/0004-sdp-override-pkind.patch` under the Sophos
patch directory specifies PKIND 59, 64 metadata bytes and two private
tag bytes. Neither the tag encoding nor the packet path was verified.

Both `xgs-bsp/data/AMDA0203-0002R00.txt` and `AMDA0203-0002R05.txt`
match all twelve previously recorded labels and LIF indices. Both assign
1G to ports 1–4, 2.5G to 5–8 and 10G to F1–F4. The files differ in MDIO
selection and LED polarity. SMBIOS revision 06 does not select one of
these NPU files by itself.

### NetAgent and switch tags in the complete image

The additional archive `Warhol/WARHOL_usfp-0.0.1/usfp-firewall_0.0.1_87418fe0d5_6a7f73de.tar.gz`
has SHA-256 `6e2a2a606551a9228ef39aecb44877763b18c2c3e80319ad99d3ea6b9d941627`.
Use the files under `usfp-firewall-npu/opt/sophos/usfp/octtx2/` for this
board. Static inspection established the following checks, without running
the extracted launcher or loading vendor modules.

1. `usfp_startup_octtx2.sh` (433–442) repeats the wait for the a0f6 SDP
   attribute seen on the live NPU. The XGS 4500 branch (457–467) uses the
   default 16 transmit queues and sets 18 available cores. These settings
   alone say nothing about how many host queues have been configured.
2. In `dump_qlm_info()` (311–353) the launcher adds a0f7 devices to its SDP
   list and requires `/sys/kernel/nwa_ports_info/ready` to equal 1. It matches
   QLM, lane and lane count before selecting a switch header for type 2.
   This target-side readiness check is separate from the host mailbox check.
3. In the nested BSP `netagent.tar.bz2`, the host function
   `nwa_host_mailbox_register_client()` in `module-host/mv_nwa_host.c`
   (226–246) requires both **0xcafebabe at offset 0** and **0x34 at offset 4**.
   The observed zeros fail both tests. After registration, `nwa_get_pports_info()`
   (297–341) obtains each tag from the SWITCH_INIT reply. Validate response
   bounds, version, record count and uniqueness before using any tag.

The 6,851,728-byte AArch64 `usfp` ELF has SHA-256
`8410e2e42f0a375c1d2a1da6c4b875c34467ecb7ba74b7ef208def7ef5b5b931`.
Its `prep_mbuf_for_app_soc_switch_edsa()` at 0x888280 reads a 16-byte
extended DSA header after the two Ethernet addresses. For a forward frame
it constructs internal metadata with the switch flag in bit 15, trunk flag
in bit 14, switch port in bits 13–8 and switch device in bits 7–5. This
agrees with the OCTEONTX2 code in `common/lib/soc_agent/soc_agent_tag.c`
and `soc_agent_core.h` from `sources-dpdk_app-SDK10.22.03.tar.bz2`.
The accompanying `soc_agent.h` defines a two-byte port tag and 64 bytes of
metadata. These Marvell files carry limited-use notices. Only interface
observations are recorded here.

The [first physical ARP reply](#first-physical-arp-reply) later
confirmed the two-byte tag in network order at RX buffer offset 16.
This observation does not establish how the switch constructs every
bit of the tag. Compare NetAgent's value with isolated ingress on each
jack before assigning an interface.

### Reproducing the diagnostics

From the repository root on the development machine:

    python3 tools/test-tx2-probe.py
    python3 tools/tx2_probe.py --replay
    python3 tools/tx2_probe.py --replay-opnsense
    cc -std=c11 -O2 -Wall -Wextra -Werror tools/test-tx2-map.c -o /tmp/test-tx2-map
    /tmp/test-tx2-map
    cc -std=c11 -O2 -Wall -Wextra -Werror tools/test-tx2-sdp.c -o /tmp/test-tx2-sdp
    /tmp/test-tx2-sdp

The C test checks 1,789 synthetic tables. A separate local run also checked the
23 reconstructed words from the recorded fields against the same compiled validator.
The Python replays compare recorded data.
Neither accesses the endpoint. Keep a fresh private build directory and all
inputs on the development computer. Use a disposable, offline amd64 guest
booted from the matching OPNsense serial image. For this run:

* `uname -v` was `FreeBSD 15.1-RELEASE-p1 stable/26.7-n283674-12334a596709 SMP`,
  kern.osreldate 1501000. The build guest and appliance kernel files had
  identical SHA-256 digests. Both had FreeBSD clang 19.1.7. The live
  appliance had Python 3.13.14 and make, with neither Git nor /usr/src/sys.
* The [source commit](https://github.com/opnsense/src/commit/12334a596709d195acb73f0f069da82c570a3d84)
  has sys tree `199dcdc17578f46a708bf89ff743a683733c675a`. The
  [archive used here](https://codeload.github.com/opnsense/src/tar.gz/12334a596709)
  had SHA-256 `19d3ada82cc0088c71e0dd5a55477e465ecd01396f9122d361b67cc889626626`.
  Verify the archive before extraction. A path containing a revision alone
  does not authenticate its contents.

In the matching guest, with the verified source archive named
`src-12334a596709.tar.gz` in the working directory and the repository
files in place, run in a fresh copy:

    DST="$PWD/src-26.7-12334a596709"
    NONET=1 SRCPOOL="$PWD" DST="$DST" sh contrib/npuep/fetch-sources.sh
    SYSDIR="$DST/sys" sh contrib/octep_tx2/build.sh
    cd contrib/octep_tx2
    cc -O2 -Wall -Wextra -Werror -o survey survey.c
    uname -v | cmp - octep_tx2.ko.kernel
    nm -u octep_tx2.ko
    sha256 /boot/kernel/kernel octep_tx2.ko survey inspect.sh

Check all strong undefined symbols against `nm -D /boot/kernel/kernel` in
the guest. Copy only the diagnostic files to a private tmpfs directory on
the isolated appliance. Keep the module, stamp, survey and
[inspection script](../../contrib/octep_tx2/inspect.sh) together. Verify the
script's digest separately. Run the Python probe first. Confirm the PF is
unattached, memory decoding alone is enabled, SR-IOV is off and the link
and AER summary are stable. Rediscover the selector every time.

    python3 tools/tx2_probe.py --live
    pciconf -a <selector>
    pciconf -lbc <selector>
    pciconf -r -h <selector> 4

[Survey](../../contrib/octep_tx2/survey.c) maps BAR0 read-only via
[PCIOCBARMMAP](https://github.com/opnsense/src/blob/12334a596709/sys/dev/pci/pci_user.c#L949-L1018).
Flags are zero. FreeBSD requires an O_RDWR descriptor. Leave securelevel
unchanged if access is denied. Run `./survey --scratch` first. Only the exact
recorded word permits the optional `./survey --rings` reads. Exit 2 means
a different scratch value, exit 1 an inspection error. Zero rings block
queue setup even when the survey succeeds.

**BAR4 can stall the host during a concurrent NPU reset.** Only proceed on a
stable isolated lab system with independent recovery available. The
[one-shot module](../../contrib/octep_tx2/octep_tx2.c) repeats the full scratch
check immediately before each BAR4 read with local interrupts disabled,
following the [CN83XX reset finding](../../contrib/octep/octep.c#L196-L215).
This narrows the race. It cannot eliminate it. The module maps fixed pages,
accepts only the profiled table, never follows offsets into other pages and
releases all mappings before returning. It registers no PCI driver.

    sh inspect.sh "$kernel_sha256" "$module_sha256" "$survey_sha256"
    dmesg | grep 'octep_tx2'
    kldstat -q -n octep_tx2.ko
    pciconf -a <selector>

Keep the raw PCI listing private because it can contain a serial number.
Use digests from the trusted build machine. The last two checks should show
the module absent and PF unattached. Verify PCI command, link and AER again.
A successful snapshot establishes neither stable liveness nor a usable datapath.

### Test history and limits

The standalone survey had identical SHA-256 digests in the build guest and
on the appliance. Static inspection confirmed 64-bit loads for its BAR0 CSRs.
The Python test suite passed 15 original cases on the appliance and 17 after
the capability bounds fix. The final 20-case suite ran on the development host.

The initial module (SHA-256
`38f44ea9e5d4bfb9b7f9364e2e14df9b383ba85e23f2207c0f633517b8e133e3`)
loaded and unloaded on hardware. The loader reported missing .SUNW_ctf
(error 79). The snapshot above completed. Subsequent builds added explicit
SR-IOV and BAR type checks. Enabling CTF alone left no type data. Compiling
with DWARF 4 produced .SUNW_ctf. Two clean native VM builds of that revision
were identical (SHA-256
`a0557d1f79f9d8064cf837166af45516775949fc2a10610ff0a95e2150f9b138`).
The VM rejected a wrong module hash and a non-Sophos system before load.

The external serial console stopped returning data during transfer of the
revised build, before extraction or load. The cause is unknown. A prior
two-second measurement showed roughly 197,000 interrupts per second on each
of uart0 and uart2. Do not infer a kernel crash from lost serial output.
The USB serial adapter subsequently re-enumerated. A new serial session
remained silent. The development computer later reported a 1 Gbit/s link,
but an isolated DHCP request and a check of the default LAN address did not
establish access. That session ended before a reboot or persistence test.

## XGS 4500r1 RAM boot and repeat snapshot on 2026-12-21

The lab stick loads a custom OPNsense 26.7 serial RAM image with
`/boot/root.uzip`. The loader identifies it as **XGS 4500 - RAM Boot**.
The installed system on the internal disks was left untouched.

### Getting a responsive diagnostic shell

The normal start passed the filesystem check and configuration importer
after long pauses. Even a fresh single-user boot was slow. A FreeBSD
status sample showed the shell in `biord` with 41.30 seconds of system
time over 60.47 seconds elapsed. The kernel checksum command also showed
`biord` and took over a minute to return its digest.

On this image, press Space during the loader countdown and choose
**3. Escape to loader prompt**. For this boot only, enter

    set debug.uart_force_poll=1
    show debug.uart_force_poll
    boot -sv

Check that `show` returns 1. Accept the default `/bin/sh` when asked.
Check the console and mounts before transferring files.

    mount
    sysctl debug.uart_force_poll debug.uart_poll_freq
    vmstat -i
    uname -mv
    sha256 -q /boot/kernel/kernel

| Single-user measurement | Default UART handling | Forced polling |
|---|---:|---:|
| uart0 interrupts/s | 275,164 | no entry |
| uart2 interrupts/s | 277,007 | no entry |
| Total interrupts/s | incomplete output | 113 |

These are boot averages from separate `vmstat -i` runs. The polling boot
reported 50 Hz on uart0, uart1 and uart2. The first kernel digest was
visible within 1.3 seconds of submitting the command sequence. A later
warm read took 0.10 seconds. This strongly implicates the UART interrupt
load. The electrical or firmware cause remains unknown. In the matched
FreeBSD tree, `uart_bus_attach()` checks `!uart_force_poll` before IRQ
allocation and uses a callout when no IRQ resource exists
(`sys/dev/uart/uart_core.c`, lines 694–720 at 12334a596709).
Pace serial input and check the echo before submitting commands.
The host console accepted short bursts of seven characters spaced
about 52 ms apart. On the idle internal UART at 0x3e8, two separate
115200-baud prompt checks each returned 17 bytes. Neither contained a
complete login or shell prompt. The second sample ended in a NUL.
No credentials or commands were sent to the NPU. The host tty settings
were restored and the scratch word was unchanged.

At 50 Hz a 20 ms polling interval can span about 230 bytes at 115200
baud, 8N1. Receive overrun is a hypothesis. The next boot raised
`debug.uart_poll_freq` at the loader while retaining forced polling.
The measured kernel tick rate was 1000 Hz. Check the actual interval
in `uart_intr()` at `hz / uart_poll_freq` before choosing a value.

Only `/dev/md0.uzip` (read-only) and devfs were mounted initially.
With that layout and this image's tmpfs entry in `/etc/fstab`, run

    mount /tmp
    df -T /tmp

Confirm tmpfs. Use a private directory there for all diagnostic files.
The direct Intel management link negotiated 1 Gbit/s full duplex. A
temporary key-only SSH service bound to that link carried a fresh
archive, with the SSH host key checked over serial and SHA-256 verified
before extraction. Single-user mode skips normal OPNsense service and
firewall initialization. Keep this link physically isolated.

### Hardware results

The kernel version and SHA-256 matched the build guest. The standalone
probe found the unattached b200 PF. All 32 one-second samples returned
VSEC status zero and scratch `0x02000000abcdabcd`. Both ring registers
were zero on MAC 2. The revised module (`a0557d1f…` above) loaded and
unloaded successfully. Its BAR4 v0.2 snapshot reproduced the four
facilities, empty fifth entry, PEM 2 and GICD offset above. Management
was host 0, target 1. NWA cookie and body offset were both zero.
Before and after, PCI command was 0x0002, the link was 16 GT/s x8,
zero VFs were enabled and AER showed 0 fatal, 0 non-fatal and 1 corrected.
The PF remained unattached and the module was absent after inspection.
No ring ownership change, packet-counter access, DMA or doorbell was
attempted. A host reboot alone does not establish an NPU power cycle.

### Offline SDP trace check

[tx2_sdp.h](../../contrib/octep_tx2/tx2_sdp.h) consumes ordered events
without hardware access. The initial offer came from the earlier NPU log.
The request and acknowledgement in [test-tx2-sdp.c](../../tools/test-tx2-sdp.c)
were first modelled from the SFOS counts and BSP sources. The native
exchange below subsequently confirmed all three words.

* In the BSP host `octeon_wait_fw_info()`, the CONFIG_PPORT assignment
  `rinfo.s.pf_srn + rinfo.s.rppf` precedes replacement of the offer
  (`cn93xx_pf_device.c`, lines 1262–1296). For 16/1/16, the inferred PF
  range is 0–15 and additional VFs start at 64 and end at 79.
  Marvell's FreeBSD `octep_regs_cn9k_pf.h` at feff516a defines
  `CN93_RING_OFFSET` as `(0x1ULL << 17)` (line 58). Slot 64 starts
  exactly at the end of the 8 MiB host PF BAR0. Never use global VF
  ring numbers as local PF register indices.
* In the BSP target `sdp_host_handshake_fn()`, `host_rinfo.s.dir = FW_TO_HOST`
  precedes both sysfs creation and `sdp_sriov_configure(sdp, neg_vf + 1)`
  (`sdp.c`, lines 1064–1080). A repeated offer has the same direction.
  Require the pending request payload to match and reject reserved bits.
  Even a matching echo cannot establish freshness across resets or prove
  that target configuration succeeded.

The 20 Python tests, 1,789 map cases and the new trace tests passed on
the development computer and in the FreeBSD shell with clang 19.1.7.
The trace tests cover reordered events, stale offers, duplicate ACKs,
zero, all ones and every one-bit mutation of each of the three words.
The snapshot module does not include this offline validator.

## First native PF attachment on 2026-12-21

### Console and target

With the same RAM image, use the following settings at the loader prompt.
The first reboot missed the loader and stalled during startup. The next
boot reached the single-user shell in about 36 seconds.

    set debug.uart_force_poll=1
    set debug.uart_poll_freq=1000
    show debug.uart_force_poll
    show debug.uart_poll_freq
    boot -sv

All three UARTs reported 1000 Hz polling. `vmstat -i` showed 1,005 total
interrupts/s, 994 on HPET and no UART entries. The internal console on
`/dev/cuau2` returned a complete 49-byte login prompt. Longer responses
can still lose bytes. Pace requests, check the echo before sending Return
and check bulk results against a digest from the other end. Restore the
tty and verify logout. Only the dedicated Intel jack was connected.

The target again reported Linux 4.14.207-10.22.03 aarch64, PEM 2 and
EPF 8. Both `/sys/kernel/nwa_ports_info/ready` and
`/sys/kernel/nwa_switch_info/ready` returned 1. The respective counts
were 7 and 3. The current port, switch and switch port selectors were
all -1. Reading the unselected port and switch returned EINVAL. No
selector was written. `/sys/module/mgmt_net/version` returned 1.0.0,
`mvmgmt0` was down, and the target log contained one `Ring info 0xc10006`
and no negotiated counts. No SDP ring attributes or running `usfp` were
found. NetAgent was running with one thread sleeping, two System V shared
memory mappings and no visible /dev/mem mapping at the time sampled.

Static inspection of the target ELF modules from this boot adds two
checks. SHA-256 identified `mv_nwa_target.ko` as
`924a617f1c44c148b3383f0557ecf233880e0f64197283fabfb8e54928e14a06`
and `pcie_ep.ko` as
`84a15f1f50df6136070d28fca50b429cec1107d59bc4e72a509a591a22e5968a`.
In the former, `nwa_get_pcie_mailbox_addr()` calls
`mv_get_facility_handle` and `mv_get_bar_mem_map` (.text 0xf44 and
0xf8c) and caches the result at 0xfa0 for `nwa_addr_show()` (0x10d8).
There is no import of the latter module's `nwa_internal_addr`. The BSP's
control interrupt handler sets that variable in
`target/drivers/pcie_ep/src/ep_base.c` (87–111). This does not establish
any need to trigger that handler or write test patterns into the facilities.

The `usfp` ELF above distinguishes NWA_PCIE_MAILBOX (0) and
NWA_DPDK_AP_MAILBOX (2) in DWARF. Its `main()` at 0x406cfc–0x406d24
registers and marks **2** ready. Whether NetAgent waits for that local
channel before publishing mailbox 0 remains open.

### Newbus driver

The opt-in [PF driver](../../contrib/octep_tx2/octep_tx2_pf.c) follows
the [CN83XX lifecycle](../../contrib/octep/octep.c). It has a separate
probe and register layout. It uses the same [guarded reads](../../contrib/octep_tx2/tx2_pci.h)
as the standalone lab module. The standalone build is still the default.
Build the PF in the matching guest using the source procedure above.

    SYSDIR="$DST/sys" sh contrib/octep_tx2/build.sh pf
    cd contrib/octep_tx2
    uname -v | cmp - octep_tx2_pf.ko.kernel
    nm -u octep_tx2_pf.ko
    sha256 /boot/kernel/kernel octep_tx2_pf.ko

The build guest matched the appliance kernel digest above. All strong
imports resolved against the kernel exports and the module carried CTF.
The module loaded and unloaded in the guest without attaching a device.
Copy the module and its stamp to the appliance tmpfs, verify both digests
and the full stamp again, then repeat the PCI and ring checks above.
Never load the standalone module and PF driver together.

Loading a PCI driver affects other unbound devices too. FreeBSD
[`pci_driver_added()`](https://github.com/opnsense/src/blob/12334a596709/sys/dev/pci/pci.c#L4808-L4831)
calls `pci_cfg_restore()` during reprobe. The PF driver does not enable
bus mastering. Reading its sysctls returns cached results. Only request
the BAR4 scan on a stable NPU, with the reset hazard described above.

    kldload ./octep_tx2_pf.ko
    sysctl dev.octep_tx2.0.status
    sysctl dev.octep_tx2.0.rescan=1
    sysctl dev.octep_tx2.0.ready dev.octep_tx2.0.status
    kldunload octep_tx2_pf

The first hardware build's module SHA-256 was
`e844b9d19ac15d4734345bee632a3143790b89c508a4f5c586c3177bcbf3a2f8`.
The b200 PF attached as `octep_tx20` with scratch `0x02000000abcdabcd`
and map_valid=0. Writing 2 to rescan returned EINVAL and left ready=0.
Writing 1 returned success and ready=1. The v0.2 map, PEM 2, SPIs
152–155, management pair 0/1 and NWA pair 0/0 matched the standalone
observation. Here ready means only that a scan validated the table.
After unload, the sysctls and module were absent and the PF unbound.
Both ring registers were still zero. PCI command stayed 0x0002, the link
16 GT/s x8, MSI-X disabled (80 entries), host VFs 0 of 128 and AER
0 fatal, 0 non-fatal and 1 corrected. No NPU register was written.
No DMA, network interface or packet exchange was tested.

## Native SDP and NetAgent exchanges on 2026-12-21

On the isolated 4500r1, FreeBSD claimed ring zero and observed the
entire **0xc10006 → 0x404005 → 0x404006** exchange. The target's own
VF count changed from 0 to 17. Its two ring attributes read 16 and 1.
Host SR-IOV and bus mastering remained disabled. See the [lab record](../octeontx/tx2-lab.md)
for the kernel, IOMMU checks, build instructions, limits and stop conditions.
The NWA cookie was still zero at the first check after the reply. A later
check returned `0xcafebabe` and body offset `0x34`. NetAgent was running
even before SDP. Its process alone cannot identify a usable mailbox.

The SDK's `sources-atf-v2.2-SDK10.22.03.tar.bz2` has local SHA-256
`93dd886ec3d7c598fdf79d533f3edcda8207a22b2787f58abc1560b2d81313d0`.
Its BSD-3-Clause `include/plat/marvell/octeontx/csr/cavm-csrs-dpi.h`
describes CN96XX RPPF at bits 21–16 (14503–14543). It bounds the
host's indexed ring accesses (16904–16932). The temporary claim exposes
one ring. The 36-bit packet counter also has counter-clearing semantics.
No clear, release, PF expansion or per-ring assignment took place in this
experiment. The idle tests use bits 28 and 40, respectively, in the input
and output control words (16232–16258 and 17529–17553).

### What the agent returned

The [NWA module](../../contrib/octep_tx2/octep_tx2_nwa.c) sent
SWITCH_INIT exactly once over the BAR4 NWA facility. The measured
command capacity, event offset and event length were 0x7fcc, 0x8000
and 0x8000. TURN, STATUS and reply length were all zero beforehand.
Four 32-bit writes sufficed. They set length 4 at +0x1c, command 1 at
+0x34 and TURN 1 at +0x18. After STATUS became 1, the host read 2,020
bytes from +0x38 and acknowledged by setting TURN to 2. STATUS returned
to zero. No doorbell, polling-mode change or interrupt was required.
The CN83XX discovery's 32-byte request would move the reply start to
+0x54. A 32-byte request applies to TX2 attribute GETs.

The original decoder returned EPROTO after receipt and release. A
protected read of the retained reply, with the original command still
in place, found marker 0x14, status zero, 18 entries, one mux and a
**zero version word** at reply offset 2016. The original handler did
not report that word before acknowledgement. These observations refer
to the retained bytes. The SDK host warns when the version check fails
and continues. The [FreeBSD decoder](../../contrib/octep_tx2/tx2_nwa.h)
restricts the zero-trailer exception to this exact inventory profile.
It still rejects unknown nonzero versions. All 18 maximum MTU fields
were 9182. This is a reported limit, with no jumbo frame test.

| Record numbers, zero-based | Tags in reply order | Flags | Role |
|---|---|---|---|
| 0–2 | 0x0006, 0x0000, 0x0001 | 0 | internal |
| 3–6 | 0x0002, 0x0003, 0x0004, 0x0005 | 1 | external |
| 7 | 0x8c46 | 0 | internal |
| 8–15 | 0x8446, 0x8546, 0x8646, 0x8746, 0x8846, 0x8946, 0x8a46, 0x8b46 | 1 | external |
| 16–17 | 0x8c20, 0x8c01 | 0 | internal |

The [attribute module](../../contrib/octep_tx2/octep_tx2_attrs.c)
validated the existing inventory before replacing the request area.
The original discovery handler still reported its cached rejection.
No second SWITCH_INIT was sent. Each GET used eight LE32 words, namely
4, attribute number, zero-extended tag and five zero words. The reply
began at +0x54. All **48** requests completed with marker 0x14 and
status zero. All 48 receipts were followed by release. The last sizes
per attribute were 16, 12, 12 and 20 bytes, respectively, for MAC (3),
TYPE (10), STATE (0) and KSETTINGS (0x55). Twelve distinct nonzero
unicast addresses passed the check. The module omits their values from
its reports.

| Tags | Type | State | Autonegotiation | Speed field | Duplex field |
|---|---|---|---|---|---|
| 0x8446 through 0x8b46 in steps of 0x100 | 0 | 0 | 1 | 0 | 0 |
| 2, 3, 4, 5 | 3 | 0 | 0 | 10000 | 1 |

Every front jack was empty. These values distinguish eight twisted-pair
ports from four optical ports. A configured 10000 does not demonstrate
carrier. The eight copper settings do not distinguish 1G and 2.5G limits.
All twelve tags match the set inferred from the SFOS port names. The
[port checks](../../contrib/octep_tx2/tx2_ports.h) still require isolated
ingress measurements before assigning a physical jack to a packet.
No host data queues, physical link transitions, Ethernet packets,
interface isolation or firewall behaviour were tested in this run.

### Source cross-checks and replay

* In the BSP's `netagent.tar.bz2` (SHA-256
  `0757ccab1e35f941fd1f09666fac7f57d532a763a545ecafd5b161298ded759f`),
  see `module-host/mv_nwa_host.h` (6–16, 113–159, 249–259, 306–396)
  and `mv_nwa_host.c` (133–180, 297–341, 537–559, 873–892, 1404–1420).
  The flag test for an external port is `(flags & 3) == 1`. Bit 1
  selects a LAG even if bit 0 is also set.
* The matching host archive's `pports/drv/mv_nwa_host.ko` has SHA-256
  `f52f95003cbcbbdb09137ae24adfb7ffb6d2d8132f16f2432187b36aab8f232a`.
  See .text 0x447–0x538, 0x10af–0x1102 and 0x23db–0x245b for
  polling, GET and SWITCH_INIT. The target `usfp` mailbox library
  at 0x981f0c–0x981f78 sets the geometry. Its polling reply path
  at 0x982430–0x9824c8 waits for a receipt. A lost receipt may wedge
  that channel. Never acknowledge a reply of unknown ownership.
* The host's `mv_pport.ko` (SHA-256
  `fff6e5e12be404d6691e91f4d5a2edb9b8ee21f47ba711addb3eca10cbfb65d4`)
  forms port names in .text 0x14f0–0x1546 and 0x158f–0x15ae.
  Its link event code (0x77b–0x8dc) consumes cached state from
  `mv_nwa_host.ko` (0x1d1f–0x1e07). This uses a combined query.
  The [Port2 cable move](../octeontx/tx2-lab.md#port2-on-the-same-target)
  later showed why a cached speed alone cannot establish carrier.

These tests passed on Linux and on the live amd64 FreeBSD system, with
no further mailbox transactions. The inventory fixture reconstructs
only the measured fields. Attribute responses in the tests are synthetic.

    set -eu
    python3 tools/test-tx2-probe.py
    python3 tools/tx2_probe.py --replay
    python3 tools/tx2_probe.py --replay-opnsense
    out=$(mktemp -d)
    for name in sdp map frame nwa ports offer reply discover attrs; do
        cc -std=c11 -O2 -Wall -Wextra -Werror "tools/test-tx2-$name.c" -o "$out/$name"
        "$out/$name"
    done

Use `sh contrib/octep_tx2/build.sh nwa` and `sh contrib/octep_tx2/build.sh attrs`
with the same SYSDIR and kernel checks as the lab PF. These are explicit
one-shot lab stages. They have no automatic startup hook. Inspect cached
`dev.octep_tx2.0.inventory` and `dev.octep_tx2.0.attrs` for the separate
outcomes. Stop on an error, a changed identity or a stuck mailbox.

## First native RPC reads on 2026-12-22

On a fresh target boot the XGS 4500r1 repeated the full SDP exchange.
At +38 s the NetAgent mailbox was ready. This time the host checked
the entire SWITCH_INIT reply **before acknowledgement**, including
version 0. The inventory and all 48 attribute GETs matched the previous
run. The [lab record](../octeontx/tx2-lab.md#fresh-boot-through-the-first-rpc-reads-on-2026-12-22)
gives the exact order, build checks and cached reports.

FreeBSD expanded the PF to 16 stopped ring pairs and assigned all 16
to the PF. With one 4 KiB DMA page mapped, the target accepted an
eight-slot low priority RPC ring and answered two requests. No high
priority ring, active packet queue or host VF was needed for these
reads. The host disabled bus mastering after each request. The page
remained pinned.

| RPC | Payload returned by the NPU | Interpretation |
|---|---|---|
| 36 | 232 bytes, `XGS_1UL`, `UNKNOWN_VERSION`, `AMDA0203-0002` | ID 3, 18 cores, 128 maximum interfaces, one RPC ring, one PF, 16 VFs and 15 workers |
| 37 | 14 bytes for base LIF 4, zero MAC, MTU, flags and DF | Empty logical interface at the time of this read |

RPC 36 independently confirms the NPU board identifier seen in the
SFOS DPDK log. Preserve the separate SMBIOS-derived `AMDA0209-0002`.
The version string cannot identify the firmware build. The 16 VFs
reported by the target do not represent individual Ethernet jacks.
RPC 37 cannot show whether another physical port already references
LIF 4. A controlled binding requires a fresh target and exclusive RPC
ownership, a measured link transition and the expected MAC and tag.
The [port checks](../../contrib/octep_tx2/tx2_ports.h) also require an
independent ingress measurement. The later Port1 trial supplied one.

### RPC source cross-checks

The target's `usfp` digest matched the [Build 576 archive](#netagent-and-switch-tags-in-the-complete-image)
and `usfp_rh.ko` matched SHA-256
`971bf93b89bfa8778eee3bbec08a47be66e23dbdb8ed8d6f82dc88bb3d5d0d82`.
Offsets below refer to that archive's TX2 target and the host's
`usfp-firewall-hw/usfp_firewall.ko`. Both kernel modules declare GPL
in their module metadata. This does not establish a licence for the
userspace executable. The BSD-2-Clause lab code implements the observed
interface independently. No vendor implementation is included.

* **Notification.** In the BSP endpoint tree,
  `target/drivers/pcie_ep/src/barmap.h`, `npu_bar_map_init()` (92–117,
  156–160) includes the SPI base and the SETSPI_NSR offset in the
  published map. In `host/drivers/legacy/modules/driver/src/host/linux/kernel/drv/facility.c`,
  `mv_send_facility_dbell()` (161–184) adds the local index to the
  published start. For RPC index 0 the resulting interrupt is 155.
  The [TX2 transport](../../contrib/octep_tx2/tx2_transport.h) uses
  that absolute value once per notification.
* **DPI.** The BSD-3-Clause SDK `cavm-csrs-dpi.h` cited above
  (5603–5641, 5697–5702) gives MPS at bits 6–4, MRRS at 2–0 and MOLR
  at 17–8. The target's `drivers/dpi_dma/soc_otxx.c`,
  `otxx_dma_sync()` (227–230, 262–278), selects port 1 for this route.
  The GPL-2.0 host `osi/octeon_device.c`, `octeon_wait_for_npu_base()`
  (1731–1762), adjusts DPI limits. The two FreeBSD calls completed
  with the original target limits of 128 bytes each for MPS and MRRS.
* **Ring layout.** The [CN83XX configuration](../../contrib/octep/octep_rpc.c)
  writes zero at RPC state offset 88 in `octep_rpc_configure()`.
  The SFOS host at .text 0x11998–0x119c0 and 0x11ed6–0x11eef uses
  72 there, the offset of the posted counter. It places 256 slots at
  +232. In `usfp_rh.ko`, `rpc_handler_init` (0x29a8–0x29c0),
  `refresh_cfg` (0x22b0–0x258c) and `process_ring` (0x136c–0x1384)
  allow zero active high priority rings and use the descriptor offset
  and count at +92 and +96. The [tested TX2 profile](../../contrib/octep_tx2/tx2_rpc.h)
  used 72 at +88 and eight slots at +4096.
* **Completion.** Target `rpc_cmd_put` (0x10d4–0x1160) and host
  `__rpc_cmd` (0x11ff7–0x1203a) agree on the additive trailer after
  the padded reply. Target `platform_read` (0x3048) and `lif_fpop_read`
  (0xc884–0xc8ec) supply the two payloads. The latter leaves the last
  two bytes untouched. The [LIF decoder](../../contrib/octep_tx2/tx2_lif.h)
  gives them no meaning.
* **Binding limits.** In `usfp`, `fp_state_init` (0x885ef0–0x885f1c)
  initializes both physical port maps to all ones. The target module's
  `pport_fpop_update` (0xb3b0) updates two entries without removing
  other aliases. A host restart or an empty RPC ring alone cannot
  establish that those initial maps survive unchanged.

## Port1 on 2026-12-22

Only the NetAgent entry for `0x8446` changed when an isolated peer
connected to Port1. Both ends reported 1 Gbit/s full duplex. The NPU
accepted LIF 4 with offload disabled and acknowledged its physical port
update. The [lab record](../octeontx/tx2-lab.md#port1-link-and-stopped-queues-on-2026-12-22)
records this link evidence separately from the later packet measurement.

* **NetAgent.** The BSP's `module-host/mv_nwa_host.h` (306–313,
  327–329, 390–396) places `port` and `dev_id` at command offsets +8
  and +12. The first MTU SET showed the target replacing `0x8446, 0`
  with `4, 2` there. Those values match bits 13–8 and 7–5 of the tag.
  Since `97745851`, [tx2_attr_owned()](../../contrib/octep_tx2/tx2_attrs.h)
  requires the original eight words before posting. At receipt time
  it also accepts the exact translated pair for a known switch tag
  with all other words unchanged. The SET still requires an eight-byte
  reply with marker `0x14` and return code zero.
* **Link sequence.** The Build 576 host's `mv_pport.ko` at .text
  0x2bf6–0x2c8c sets MTU, MAC and STATE 1. Its link worker uses STATE 3
  after carrier rises (0x8b4–0x8dc). The [lab sequence](../../contrib/octep_tx2/tx2_link_state.h)
  additionally checks both scans and requires independent peer evidence.
* **Stopped queues.** In `octeon_drv.ko`, `cn93xx_setup_oq_regs`
  (0xfd69–0xfd8c) writes the low 32 bits of OUT_CONTROL. The lab
  driver preserved the upper half on all 16 output queues and checked
  the full 64-bit readback. The [write order](../../contrib/octep_tx2/tx2_storage.h)
  accounts for 10 stores on pair 0 and seven each on pairs 1–15.
  Only pair 0 received instruction queue storage. All 115 readbacks
  matched with the queues disabled.

### First physical ARP reply

On 2026-12-22 the XGS 4500r1 received three separate broadcast ARP
requests on Port1. All three arrived on output queue 14 with the
network-order tag `0x8446`. This is the first packet evidence for the
mapping of a front jack. LIF 4 is its software index. The OQ number
identifies where those frames arrived and does not identify a jack.

The [frame parser](../../contrib/octep_tx2/tx2_frame.h) matched the
big-endian length 134, the little-endian response word with opcode
`0x8003`, metadata magic `0xa29943b4` and a zero security association
index. The length excludes the first eight bytes and includes the
eight-byte response, 66 private bytes and a 60-byte Ethernet frame.
The tag starts at byte 16 and the destination MAC at byte 82.

After the third observation the [trial](../../contrib/octep_tx2/octep_tx2_trial.c)
created `oxp0` and delivered just that request through normal FreeBSD
Ethernet input. The [backend](../../contrib/octep_tx2/tx2_backend.c)
captured one matching 60-byte stack reply. The host posted a single
[IQ0 instruction](../../contrib/octep_tx2/tx2_send.h) with the Port1 tag.
The counters confirmed a fetch. The independent Linux peer observed
the reply on the wire and its neighbor entry reached `REACHABLE`.

The [lab record](../octeontx/tx2-lab.md#physical-port1-arp-trial-on-2026-12-22)
includes the stop checks, retained queue state and one unexplained output
error. A further OQ13 count was left unconsumed. No ICMP response was
verified during this first trial. The separate [guest tests](../octeontx/tx2-lab.md#isolated-ethernet-guest-tests)
used synthetic ingress and exercised additional protocols entirely in KVM.

## Port1 traffic and IPv6 multicast on 2026-12-22

The [next bounded session](../octeontx/tx2-lab.md#port1-traffic-on-2026-12-22)
at `34f40f07` verified echo and small TCP and UDP request/response
exchanges over both IP versions on the physical Port1 jack. A local
FreeBSD PF rule selectively blocked IPv4 echo requests. The driver
completed 159 sends and delivered 153 of 155 received frames. The two
skips coincided with the admin-down test.

IPv6 neighbor discovery succeeded when FreeBSD sent the first request.
In the other direction the peer captured three outgoing solicited-node
multicast requests with no reply. No corresponding OQ completions
appeared. The loss is consistent with filtering before host reception.
These counts cannot identify the component responsible.

### Multicast handling in the host and target

At that revision [tx2_ifnet.c](../../contrib/octep_tx2/tx2_ifnet.c)
(176–180, 277–289) acknowledged multicast list changes locally. It
did not program membership on the target. For IPv6 multicast,
`tx2_accept()` checks the `33:33` destination against the low 32 bits of
the IPv6 group and the interface's link-layer memberships. The
[RX parser](../../contrib/octep_tx2/tx2_frame.h) also checks the
physical tag. These checks occur after a frame reaches an OQ.

The [Build 576 BSP](#cross-check-against-the-sophos-bsp) shows separate
controls for physical ports and the NPU's Ethernet receiver.

* **Linux physical ports.** The nested `pport.tar.bz2` (SHA-256
  `ca62f7cc9e115a54382406bc68eea88ac53ec7e2b9fb708adfbf19ea5e1bb7e6`)
  has the multicast worker in `pport_dev.c` (601–692, 700–748, 753–775,
  851–854). It adds and deletes individual group addresses by physical
  port. `IFF_ALLMULTI`, exceeding the multicast limit or exceeding the
  total MAC capacity including the primary address selects all-multicast
  reception. The [SWITCH_INIT parser](../../contrib/octep_tx2/tx2_nwa.h)
  reads the unicast, multicast and total limits at +6, +8 and +10.
* **NetAgent commands.** See `module-host/mv_nwa_host.h` (160–171,
  250–259, 344–359, 390–396) and `mv_nwa_host.c` (666–718, 995–1005)
  in `netagent.tar.bz2`. The host `mv_nwa_host.ko` confirms `MC_ADD`
  (`0x49`, .text 0x7c0–0x823), `MC_DELETE` (`0x4a`, 0x850–0x8b3)
  and `ALLMULTI` (`0x46`, 0xb80–0xbdc). In the 32-byte SET (3) the
  attribute is at +4, the physical tag at +8 and zero at +12. The
  value at +16 is six MAC bytes in wire order for a group or a
  one-byte boolean for `ALLMULTI`. Unused value bytes are zero.
* **NPU Ethernet receiver.** In the GPL package, the Sophos DPDK patch
  `sdk-ext-sophos/patches/octeontx2/common/dpdk/0004-keep-allmulti-enabled-always.patch`
  enables all-multicast at device start (8–9) and after promiscuous
  mode ends (19–22). It makes disable return success without changing
  the receiver (28–35) and allows a group MAC add to return success
  without programming the address (43–45). The matching [TX2 usfp](#netagent-and-switch-tags-in-the-complete-image)
  calls the enable routine at 0x92df80 and 0x9381f4. See the disable
  return at 0x9382d0–0x9382d4 and group path at 0x922168–0x922198.
  The enable path at 0x938190–0x9381b8 requests `NIX_SET_RX_MODE`
  (`0x800b`) with mode 5 and ignores the result. See DPDK 19.11
  `drivers/common/octeontx2/otx2_mbox.h` (273, 1030–1034).

The restricted Marvell SDK archive `sources-dpdk_app-SDK10.22.03.tar.bz2`
(SHA-256 `d9a220027bb7a3f049bab7e373b2efb9ffc8c8cfca9721364652f58ceddd22c1`)
describes the SoC agent's separate application mailbox in
`common/lib/soc_agent/soc_agent.c` (827–908, 1132–1149, 1176–1183,
1547–1562). Compare `soca_process_port_attr_set` in `usfp` at
0x889acc–0x889ad0, 0x889b68–0x889b7c and 0x88a1b0. Only interface
observations are recorded. The inspected package did not include the
external switch implementation of `/usr/marvell/NetAgent`.

### Receiving neighbor solicitations on Port1

The [next two sessions](../octeontx/tx2-lab.md#solicited-node-multicast-and-payload-checks)
used one MC_ADD followed by its corresponding MC_DELETE on the measured
tag. Cold peer discovery worked after the add. It also worked for
another local address with a different group, and continued after the
delete. The commands alone do not establish which component changed its
filter or how to reverse it. Three requests for an unjoined group
reached the host in each session. The interface discarded them.
Keep the per-port tag, destination and membership checks enabled.

The target advertised these cached limits in the original SWITCH_INIT.
The internal tag and SFP+ record are included for comparison. Their
control-plane values do not prove packet delivery.

| Tag | Unicast | Multicast | Total | Valid / configured features |
|---|---:|---:|---:|---|
| `0x8446` | 2 | 14 | 17 | `0x3 / 0` |
| `0x2` | 65535 | 7 | 8 | `0x3 / 0x3` |
| `0x6` | 0 | 0 | 0 | `0x3 / 0` |

Do not treat 65535 as usable capacity. The SoC agent in Build 576
calculates the unicast field before updating the total MAC field
(`soc_agent_octeon.c`, lines 981–987).

### VLANs and copper port bindings

The [VID 100 test](../octeontx/tx2-lab.md#physical-vlan-tests-on-port1)
verified a 1500-byte IP MTU, byte-checked TCP and UDP over both IP
versions and a PF block on the VLAN interface. The direct link also
carried concurrent untagged traffic. Three frames on an unconfigured
VID reached the port and were discarded before Ethernet input.

The [handoff](../octeontx/tx2-lab.md#handoff-on-a-stopped-pf) keeps
the first Port1 trial and the same firmware RPC ring pinned.
Additional jacks need separate cable observations, four LIF calls
and three independent ARP measurements each. The Port2 setup on
2026-12-23 crossed from LO slot 7 to slot 0 at sequence 9. On unplug
Port1 retained 1000/full while reporting STATE 0. Treat the settings
as negotiation history on a disconnected port.

The [next six cable moves](../octeontx/tx2-lab.md#ports-3-through-8-on-2026-12-23)
brought the measured mask to `0xff` on the same NPU boot. Each jack
had its own FreeBSD interface, `oxp0` through `oxp7`. The earlier
interfaces stayed administratively down as each new one was tested.

With [all eight interfaces up](../octeontx/tx2-lab.md#eight-interfaces-and-one-live-cable),
FreeBSD reported `1000baseT` full duplex on `oxp7` and no carrier on
the other seven. Moving the only cable to Port1 changed the carrier
mask from `0x80` to `0x01` without a restart or another NetAgent SET.
Both parents had a VID 100 child. Only Port1 carried tagged traffic
in that test. The [2.5 Gbit/s media check](../octeontx/tx2-lab.md#isolated-ethernet-guest-tests)
used a simulated link in a guest.

After parking, rings 1 and 4 showed `DBELL_EMPTY`. A
[guarded acknowledgement](../octeontx/tx2-lab.md#parked-ring-error-acknowledgement)
cleared only bit 34 on those rings. All 16 retained `PORT_DIS`.

The [next Port1 session](../octeontx/tx2-lab.md#session-3-routing-on-port1)
routed IPv4 and IPv6 between VLANs 101 and 102 on the same copper
link. FreeBSD PF counted and blocked six IPv4 echoes while IPv6 kept
working. Both families passed again after removing the rule. The test
used a temporary stateless policy and one physical peer.

## What is known without the hardware

The target-side kernel modules are **the same build** as OCTEON TX's. Checked on the BSP: all 105
modules in each of the three trees differ by exactly 20 bytes at file offset `0x50` - the GNU
build-id - and nothing else, with identical module version magic. Family selection happens at
runtime: the endpoint module carries the string `Unsupported CPU type` and the device-tree aliases
`marvell,octeontx-ep` and `marvell,octeontx2-ep`, and takes `epf_num`, `pem_num` and `host_sid` as
parameters, the last with its formula stated in the module itself.

Per-family divergence lives in **user space**, not in the modules. The vendor's fast-path binaries
differ genuinely between families: the TX2 one is dominated by `otx2_ssogws` and `otx2_nix` symbols
and whitelists real PCI addresses with a DSA switch header and an IPsec SPI limit, where OCTEON TX
presents a single `eth_octeontx` virtual device and counts host-facing ports as a parameter of it.
The host-facing plumbing is therefore shaped differently again, and an implementation should not
assume either of the other two families.

## The models

From the vendor's board files and class tools, and its installer's model table (vendor versions 22
and 23). Each model whose board a board file describes whole has [its page on the
site](https://npuforge.org/devices/#others), from those files alone.

| model | assembly, class | coprocessor | front ports |
|---|---|---|---|
| XGS 4300 | AMDA0203-0001 | CN9265 | 4 x 1G and 4 x 2.5G RJ45, 4 SFP+ |
| XGS 4500 | AMDA0203-0002 | CN9265 | the same |
| XGS 5580 | AMDA0228-0003, a | CN9670 | 8 x 2.5G RJ45, 4 SFP28 |
| XGS 5500 | AMDA0204-0001 | CN9670 | 8 x 1G RJ45, 8 SFP+ |
| XGS 6500 | AMDA0204-0002 | CN9670 | 8 x 1G RJ45, 12 SFP+ |
| XGS 4380, 4580 | not known | not known | 8 x 2.5G RJ45, 4 SFP28 in the vendor's pictures |
| XGS 5510, 6510 | not known | not known | the vendor's settings and port grids disagree |
| XGS 6580 | AMDA0225-0001, a | CN9670 | its board file and the vendor's picture disagree |

~~XGS 4310~~ is no model: it is the name the AMDA0228 board files carry in their first line, and no
list of the vendor's models has it; class a of AMDA0228-0003 is the XGS 5580. The XGS 5500 has three
module bays, A to C, as its datasheet and the vendor's port grid have it, though its board file
declares a fourth.

## How an appliance of it is named (since 2026-12-02)

`board.sh` and `scripts/xgs/models.py` name every model of the range, this family's too, by the host's
SMBIOS system version - `<number>[W]r<revision>` under the system product `XGS`, the key the vendor's
own installer picks a model by. On one of these `board.sh` prints `<system version> octeontx2 nodriver`
and exits 2, and the installer says which model it is and why, and installs nothing. The installed hardware scripts
act only on the two supported families. The TX2 lab tools require a separate manual invocation. The problem
reporter expects no driver there either, and a report from one names its board by that system version.
`models.py --json` gives its model, family, its coprocessor where a board file names it and `driver: null`, and no ports.

## Where upstream already helps

Linux's mainline `octeon_ep` driver **does** bind this part. Its id table, in
`drivers/net/ethernet/marvell/octeon_ep`, covers `0xB100`, `0xB200`, `0xB203`, `0xB400`, `0xB900`,
`0xBA00`, `0xBC00` and `0xBD00`, all under vendor `0x177d`. It does **not** cover `0xA300`.

It is a different protocol generation, though: its ready magic is `0xdeaddeadbeefbeef`, and it finds
its control mailbox **by construction** - a PEM BAR index into BAR4 - rather than by following a
pointer out of a scratch register. Two things do carry over: the PEM BAR index mechanism with its
4 MB windows, and the BAR0 window-address/window-data register pair that lets a host read target
physical memory without mapping it.

## What is held here, and what could be done without the hardware

| material | detail |
|---|---|
| hardware | XGS 4500r1 under SFOS and OPNsense 26.7 |
| fast path | `usfp` for this family, **6.8 MB, with full symbols and DWARF** |
| firmware | U-Boot for `xgs1ul`, `xgs1ul_4x80`, `xgs2u`, `xgs2ub`, both BSP versions |
| launcher | `usfp_startup_octtx2.sh`, and `DP_1UL/2U/2UB_STARTUP_SCRIPT` in `dp_startup.conf` |
| source | the SDK archive includes SoC agent code and sample applications. A complete source rebuild of the shipped `usfp` remains unverified |

The symbols are the point. Most of what this project learned about OCTEON TX was recovered from the
equivalent binary, so a reader with no CN9xxx hardware can still establish the message numbering, the
port model and the startup configuration for this family from what is here.

## The 2U boards wait for the host

Read on 2026-10-27 from the XGS 3300's coprocessor software (vendor version 22), which carries the
start-up of every board. On the 2U boards - AMDA0204 and AMDA0225, and as 2Ub AMDA0205 and AMDA0226
([octeon-tx2-98xx.md](octeon-tx2-98xx.md)) - the coprocessor's start-up waits, with no time limit,
for a mark the vendor's host leaves on it at every boot. Only then does it rebuild its platform
database and start NetAgent's side ([netagent.md](../npuep/netagent.md)). The one other way past the
wait is the vendor's host having given the coprocessor its address; that is taken as an older host,
and the rebuild is skipped.

This project does neither. So under OPNsense a 2U board's NetAgent would not start, and no front port
would come up, until the host did the same. The 1U, 1UL and desktop boards do not wait for it. None of
this is tested: there is no 2U board here.
