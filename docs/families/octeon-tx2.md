<!-- reviewed: 2026-12-18 -->
# OCTEON TX2 - Marvell CN9xxx

    PCI id     177d:b200   (VF 177d:b203)
    driver     none here
    platforms  xgs1ul, xgs1ul_4x80, xgs2u, xgs2ub
    hardware   XGS 4500r1 observed under SFOS only
    state      host and firmware observations, no FreeBSD attach or packet test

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

These are software interface indices. Packet tags still need separate verification. The host
bound all 16 enabled `177d:b203` virtual functions to `vfio-pci`. The NPU logged 16 rings for
VF0, one per VFx and 16 VFs in its SDP negotiation. Assigning a VF to each jack would not
reproduce the observed interface structure.

### Two different readiness checks

* The NPU startup log records a scratch write of `0x02000000abcdabcd`. The low word matches
  `OCTEP_READY_MAGIC` in [the XGS 3300 driver](../../contrib/octep/octep.h). Interpreting the
  upper word as that driver does gives a candidate table offset of 32 MiB. The same log names
  four 1 MiB facilities, `control`, `mgmt-netdev`, `nwa` and `rpc`. These match the functions
  handled by [octep](../../contrib/octep/octep.c). The register address ends in `205e0`,
  consistent with [Marvell's CN9K definition](https://github.com/MarvellEmbeddedProcessors/pcie_ep_octeon_host/blob/feff516abfa141766045a2d4d91a38d74e4ff445/drivers/octeon_ep/octep_regs_cn9k_pf.h#L64-L65).
  The CN83XX code uses `0x20180`. Which BAR holds the TX2 table, its version, and how long
  the word stays valid are still open. Both BAR2 (256 MiB) and BAR4 (64 MiB) could fit it.
* [Marvell's FreeBSD reference driver](https://github.com/MarvellEmbeddedProcessors/pcie_ep_octeon_host/blob/feff516abfa141766045a2d4d91a38d74e4ff445/drivers/octeon_ep/octep_main.c#L1470-L1497)
  accepts the physical function but [waits for up to 30 seconds](https://github.com/MarvellEmbeddedProcessors/pcie_ep_octeon_host/blob/feff516abfa141766045a2d4d91a38d74e4ff445/drivers/octeon_ep/octep_main.c#L1743-L1774)
  for byte 8 of vendor-specific extended capability (VSEC) `0x00a3` to equal 1. Here the
  capability was at `0x4c8`. All 32 samples at one-second intervals read 0 at `0x4d0` while
  the SFOS host driver reported RUNNING. This measures a running system only. The value during
  a cold boot with FreeBSD is unknown.

Keep the CN83XX probe restricted to `177d:a300`. The next hardware milestone is a separate
TX2 lab check of the table location, version and channel layout before any queue or DMA setup.
The first packet test needs both directions on one direct cage and one switched copper port,
with port isolation checked before introducing VLANs or offload.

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
stays null because this project has no TX2 network driver. Only replay reports a candidate
table offset, since only the startup log supplied the scratch value.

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
and exits 2, and the installer says which model it is and why, and installs nothing. Every script that
touches the hardware acts only on the two families with a driver, so nothing runs on it. The problem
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
| hardware | XGS 4500r1 under SFOS only |
| fast path | `usfp` for this family, **6.8 MB, with full symbols and DWARF** |
| firmware | U-Boot for `xgs1ul`, `xgs1ul_4x80`, `xgs2u`, `xgs2ub`, both BSP versions |
| launcher | `usfp_startup_octtx2.sh`, and `DP_1UL/2U/2UB_STARTUP_SCRIPT` in `dp_startup.conf` |
| source | the shared GPL drop, whose `sources-dpdk_app` builds this same application |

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
