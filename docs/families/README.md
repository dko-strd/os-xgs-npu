<!-- reviewed: 2026-10-01 -->
# Families

Six coprocessor families, read out of the vendor's own `xgs-host-startup.sh`, which probes for one
PCI id per family, or for a CPU model string - two greps, for GR, which wants `Atom` and `P69` -
and exports the result:

| family | probe |
|---|---|
| `OCTEON_TX` | PCI `177d:a300` |
| `OCTEON_TX2` | PCI `177d:b200` |
| `OCTEON_TX2_98XX` | PCI `177d:b100` - **its own family**, and its branch counts the devices, because the id appears more than once |
| `ARMADA` | PCI `11ab:7080` |
| `TOPAZ` | `/proc/cpuinfo` contains `Atom C11` - **no coprocessor** |
| `GR` | `/proc/cpuinfo` contains `Atom` **and** `P69` - **no coprocessor** |

## Assembly to platform

`xgs-check-uboot-version.sh` maps the assembly part number to a platform name, and the platform name
alone selects the boot image `<platform>-boot.img`:

| assembly | platform | family |
|---|---|---|
| AMDA0200-0001..0004 | `xgsdt1` | ARMADA |
| AMDA0201-0001..0004 | `xgsdt2-126136` | ARMADA - **the XGS 126 and 136** |
| AMDA0208-0001..0002 | `xgsdt2-116` | ARMADA |
| AMDA0224-0001 | `xgsdt2-138` | ARMADA |
| AMDA0202-0001..0004 | `xgs1us` | OCTEON TX - **the XGS 3300** |
| AMDA0203-0001..0002 | `xgs1ul` | OCTEON TX2 |
| AMDA0228-0003 | `xgs1ul_4x80` | OCTEON TX2 |
| AMDA0204-0001/0002/0099, AMDA0225-0001/0099 | `xgs2u` | OCTEON TX2 |
| AMDA0205-0001, AMDA0226-0001 | `xgs2ub` | OCTEON TX2 98XX - `dp_startup.conf` starts the `octtx2-98xx` fast path on 2Ub |

Which ports each of these models has, and what each is called on the metal, is in
[front-ports-by-model.md](front-ports-by-model.md).

Anything else hits the default arm and the script exits with `ERROR: unknown system`. GR
assemblies are not in this map at all, because a GR board has no coprocessor bootloader to check -
one would hit that default arm.

**A defect in that map, worth knowing before trusting it.** In the 22.x version, `AMDA0228-0001` and
`AMDA0228-0002` appear in **two** case arms - first under `xgs1ul`, then again under `xgs1ul_4x80`.
A shell `case` takes the first match, so those two assemblies can never reach `xgs1ul_4x80`; only
`AMDA0228-0003` does. This is the script that decides whether to reflash a coprocessor bootloader and
with which image, so treat the map as a starting point and not as an authority for boards nobody here
owns. Vendor version 23 EAP 1's copy of the script has it mended: `AMDA0228-0001` and `AMDA0228-0002` are gone
from the `xgs1ul` arm, and all three `AMDA0228` assemblies reach `xgs1ul_4x80` (read 2026-10-25 from
its text dump, beside 22.0.2 MR-2's).

## Two identity mechanisms, and they are independent

- **The assembly part number**, above, picks the **U-Boot image**.
- **A hash of two DMI strings** picks the **model, the install target and the coprocessor firmware**.
  The installer never reads a model name: for each row of its table it runs a probe, hashes the
  output with MD5 and compares digests, over `dmidecode -s system-version` and
  `-s system-product-name`. The format is `<model>[W]r<revision>`, and the hash covers the trailing
  newline that the probe leaves in place.

If a board ever reports the wrong model, or gets the wrong coprocessor image written to it, suspect
DMI before suspecting hardware.

## What is held, per family

Scope is set by material, not by ambition. This is what exists on the bench, so that a reader can see
at a glance which families can be worked on and which can only be described.

| family | hardware | fast path binary | U-Boot | coprocessor rootfs | state |
|---|---|---|---|---|---|
| ARMADA | **XGS 136** | `usfp` 1.9 MB | 4 platforms, both BSPs | complete | all fourteen ports carry traffic; board powered off, work deferred |
| OCTEON TX | **XGS 3300** | `usfp` 2.9 MB, two builds | `xgs1us`, both BSPs | complete, plus a 591 MB image of the running v22.0.2 | ports raise and link, the control plane works in both facilities, and traffic crosses in both directions - frames leave a front port for a machine off the appliance, and frames entering a copper panel port arrive on a FreeBSD interface with that port's own address. The 88E6193X is programmed, all eight copper ports run at a gigabit, and the SFP cages' lasers are enabled over the CPLD |
| [OCTEON TX2](octeon-tx2.md) | **XGS 4500r1** | `usfp` 6.8 MB, symbols and DWARF | 4 platforms | the v21 BSP rootfs, holding the `octtx2` fast path and its `OCTEONTX2` module tree | [Port1 carried traffic both ways](../octeontx/tx2-lab.md) in the lab. No installable TX2 driver. |
| OCTEON TX2 98XX | none | `usfp` 6.9 MB, symbols and DWARF, distinct binary | both BSPs | the v21 BSP rootfs, holding the `octtx2-98xx` fast path and its `OCTEONTX2-98XX` module tree; none from a running board | described only |
| GR | none | not applicable | none | not applicable | no coprocessor exists |
| TOPAZ | none | not applicable | none | not applicable | no coprocessor exists |

Two things follow that are easy to miss.

**The fast path binaries carry full symbols and DWARF.** Most of what this project knows about the
OCTEON TX control plane was recovered from one of them rather than from source, and the same
method applies to both TX2 families. The first TX2 notes came from the vendor's files. On 2026-12-22
the XGS 4500r1 confirmed the [Port1 tag](octeon-tx2.md#first-physical-arp-reply) in packets
received by FreeBSD. The separate TX2 98XX family still has no hardware here.

### Which copy of a file is being read, and why it matters

Three versions are on the bench at once, and a claim is only as good as the copy it came from:

| copy | release | SDK |
|---|---|---|
| the XGS 3300's coprocessor rootfs, and its `usfp` | `v22.0.Maint.060.Bali` | 10.22.03 |
| the GPL source drop - the only one held | `v22.0.Maint.040.Luzon` | 10.22.03 |
| the XGS 136's `NPU-BSP-slot1` rootfs, and `bsp-21.0.0.169` | `v21.0.Dev.020.Agatti` | - |

Each of those states its own version in `etc/sophos/version-rootfs`, and the GPL drop states its
branch in `gpl-manifest.json`, so there is no need to guess.

**And the coprocessor itself runs whichever of them the appliance's last vendor install put there.** The vendor's software
writes its coprocessor rootfs to a standby partition - the scripts ping-pong between partitions 2
and 3 of the coprocessor's eMMC (`xgs-npu-rootfs-update.sh`) - and points the coprocessor's U-Boot
at it (`xgs-npu-rootfs-set-boot.sh`), so the version before it stays on the other partition.
Nothing on OPNsense changes either. Since vendor version 23 numbers the control channel's commands
differently, which software a board runs is something both drivers find out for themselves at its
first command - [rpc-numbering.md](rpc-numbering.md). They know vendor versions 21, 22 and 23's; vendor
version 19's, left on an XGS 136, never brought the datapath up, and support for 19 and 20 is coming
([#1303](https://github.com/AbdelmonemAwad/os-xgs-npu/issues/1303)). **No source for Maint.060 exists here**,
which is why a reading taken from the drop describes Maint.040 and has to say so.

**The U-Boot environment the vendor ships boots neither of them.** Every one in vendor versions 21,
22 and 23, unchanged across the three, boots partition 1 of the coprocessor's eMMC, on the ARMADA
boards and the OCTEON TX ones alike. None of them holds the board's assembly number, which a board's
own environment carries and U-Boot hands on to the fast path. Partitions 2 and 3 are named only in
the environment a board has saved. So a coprocessor whose environment goes back to the shipped one
boots partition 1, whatever is on it, with no assembly number. Writing the shipped environment is not
a recovery step.

The rule this project follows: read the device copy when the claim is about this appliance, read the
GPL drop when the claim is about how something is written, and name the release either way. A v21
BSP copy has already produced one published error, and a v22 source drop twenty maintenance builds
behind the board is the standing explanation for anything the board does that the source does not.

**U-Boot is held for all nine platforms** across the XGS line.
The per-platform launchers in `etc/sophos/dp_startup.conf` and the `usfp_startup_*.sh`
scripts are held with them, and they are the clearest statement of how the vendor configures each
family that exists anywhere - clearer than the source, because they are the version that ships.
