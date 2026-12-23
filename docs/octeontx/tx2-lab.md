<!-- reviewed: 2026-12-23 -->
# XGS 4500r1 native FreeBSD network tests

All eight copper jacks on the XGS 4500r1 carried TCP and UDP over
IPv4 and IPv6 in separate physical tests at 1 Gbit/s full duplex.
By 2026-12-23 the host had measured the ingress tags for [Port1](#port1-after-a-fresh-start),
[Port2](#port2-on-the-same-target) and [Ports 3 through 8](#ports-3-through-8-on-2026-12-23)
on one NPU boot. With [all eight interfaces administratively up](#eight-interfaces-and-one-live-cable),
carrier followed the isolated peer from Port8 to Port1. Traffic and
isolation between two live physical links remain untested.

On 2026-12-22 FreeBSD and an isolated peer exchanged TCP and UDP
application data over IPv4 and IPv6 through one copper jack. A short
[Port1 session](#port1-traffic-on-2026-12-22) also exercised local PF
filtering. [Subsequent tests](#solicited-node-multicast-and-payload-checks)
verified cold IPv6 discovery from the peer and byte-checked TCP
transfers of 256 KiB in both directions. The scope of the switch
multicast filter still needs investigation.

The [VID 100 test](#physical-vlan-tests-on-port1) then exercised a
native vlan(4) child on the same copper jack, including TCP, UDP,
both IP versions, a negative VID test and a local PF rule.

On 2026-12-22 an isolated Linux peer received a 60-byte ARP reply from
FreeBSD `oxp0` over the physical Port1 jack at 1 Gbit/s full duplex.
Three separate requests confirmed the ingress tag `0x8446`. The NPU
had already acknowledged the association with logical interface (LIF) 4.
The [one-shot trial](#physical-port1-arp-trial-on-2026-12-22) ended with
the queues stopped, bus mastering off and all DMA mappings pinned.
That trial covered ARP on Port1 only. The lab modules require manual
setup and do not provide a working firewall installation.

On 2026-12-21 the XGS 4500r1, board revision 06, acknowledged a FreeBSD
host request for 16 VF0 rings and 16 additional VFs with one ring each.
The NPU subsequently exposed the negotiated counts and a NetAgent cookie.
The host PF stayed at zero enabled VFs out of 128, with bus mastering off.
No host DMA, queue start, packet transfer or firewall test took place.
See the [TX2 family notes](../families/octeon-tx2.md) for the earlier
observations and the origin of the register definitions.

**Keep every front port disconnected through the Port1 baseline scan.** The SDP
reply can start services on the NPU even while the host queues are
stopped. Each hardware action needs its own review and approval.
The stages below describe a single run. Never replay the controls as a
batch or apply them to an already used target.

## Rebuild and check in a native guest

Use a private working copy in an amd64 OPNsense 26.7 guest. The guest and
the test host ran the same kernel. Check both again after every boot.

| Check | Value in this run |
|---|---|
| `uname -v` | `FreeBSD 15.1-RELEASE-p1 stable/26.7-n283674-12334a596709 SMP` |
| `sysctl -n kern.osreldate` | `1501000` |
| `sha256 -q /boot/kernel/kernel` | `1cf340786b61bebc12a65556b416007baceefd8cfcb4f3750910e5243c9d8994` |
| Kernel source commit | `12334a596709d195acb73f0f069da82c570a3d84` |
| Source `sys` tree | `199dcdc17578f46a708bf89ff743a683733c675a` |

### Building the complete lab set

On the matching FreeBSD guest, start at a clean checkout with the
verified archive. The [build wrapper](../../contrib/octep_tx2/build-lab.sh)
uses a fresh extraction and checks the guest kernel digest, release,
headers, CTF, strong imports and stamps. The output must be a new
directory. The script does not install or load modules.

    sh contrib/octep_tx2/build-lab.sh src-12334a596709.tar.gz build-tx2

Keep the output and the printed digest on the development computer.
Check the digest of `SHA256SUMS` against the console and then verify
its contents from inside that directory. Check `SOURCES.sha256` from
the corresponding fork root. For example, on the development computer
with the directory next to the checkout, use

    (cd ../build-tx2 && sha256sum SHA256SUMS && sha256sum -c SHA256SUMS)
    sha256sum -c ../build-tx2/SOURCES.sha256

The first native run on 2026-12-22 flagged `memcpy` and `memset` as
missing. On this exact kernel, `nm -D` lists both with type `i` and
`readelf --dyn-syms` identifies global IFUNCs. The corrected wrapper
verified and exported the initial 21 targets in a single KVM boot. A fixture
with a local `t` symbol in place of a kernel export fails the check.
The subsequent build at `87e79239` verified all 22 targets including
`lan` and matched all source and exported artifact digests.
The targets include mutually exclusive drivers and diagnostic modules.
Never load the directory as a set.

### Individual builds and simulated tests

The development host can run the [portable suite](../../tools/test-tx2-c.py)
with `python3 tools/test-tx2-c.py --cc clang --sanitize`. Both GCC and
Clang passed all 32 cases at the end of the 2026-12-22 session.
The Clang run included address and undefined behavior sanitizers.
For manual checks inside the FreeBSD guest, start at the repository
root with only the recorded source archive there
and a fresh extraction directory. The [source helper](../../contrib/npuep/fetch-sources.sh)
reuses an existing `sys` directory without checking its contents.

    set -eu
    sha256 -c 19d3ada82cc0088c71e0dd5a55477e465ecd01396f9122d361b67cc889626626 src-12334a596709.tar.gz
    DST="$PWD/src-26.7-12334a596709"
    test ! -e "$DST"
    NONET=1 SRCPOOL="$PWD" DST="$DST" sh contrib/npuep/fetch-sources.sh
    mkdir -m 700 build-tx2
    for source in tools/test-tx2-*.c; do
        out=build-tx2/$(basename "$source" .c)
        cc -std=c11 -O2 -Wall -Wextra -Werror "$source" -o "$out"
        "$out"
    done
    nm -D /boot/kernel/kernel > build-tx2/exports
    for name in offer reply nwa attrs check layout buffers service calls link binding program \
        trial cycle filter slots fabric net lan; do
        SYSDIR="$DST/sys" sh contrib/octep_tx2/build.sh "$name"
        m="contrib/octep_tx2/octep_tx2_$name.ko"
        uname -v | cmp - "$m.kernel"
        readelf -S "$m" | grep '\.SUNW_ctf'
        nm -u "$m" > build-tx2/imports
        awk 'NR == FNR { if (NF == 3) exports[$3] = 1; next }
            $1 == "U" && !($2 in exports) { print "missing", $2; exit 1 }' build-tx2/exports build-tx2/imports
        cp "$m" "$m.kernel" build-tx2/
        sha256 "$m" "$m.kernel"
    done

The C tests use simulated samples. [build.sh](../../contrib/octep_tx2/build.sh)
pins the lab kernel, checks the headers and rejects unresolved internal
symbols. The guest checks above also found CTF and resolved strong
imports against kernel exports. In a guest without a matching PF the
offer driver loaded and unloaded, and the reply module alone refused to
load. Neither check exercises device access.

Build the offer driver and all companions from one revision. They share the private
[PF layout](../../contrib/octep_tx2/tx2_pf.h), including its lock and BAR
mappings. Keep the revision, digests and `.ko.kernel` stamps with the
build off the appliance. Compare every transferred file to that build
and every stamp to the running host's `uname -v` before use.

The separate [KVM mapping test](../../contrib/octep_tx2/tests/dma/README.md)
grew one private allocation to 35 regions and 33,058 pages and checked
65,536 output descriptors. No addresses reached a device in that test.
On the appliance only the RPC page was mapped until all five calls completed.

### Isolated Ethernet guest tests

These are separate from the appliance results. Each guest used the
matching OPNsense 26.7 kernel in single-user mode, with no network
adapter or device passthrough. Use a fresh snapshot for each case.
The guest modules inject synthetic ingress into the real FreeBSD
Ethernet stack. They access no TX2 device or DMA queues.

* The [ifnet test](../../contrib/octep_tx2/tests/ifnet/README.md)
  checked ARP replies, multicast membership, unsupported transmit
  requests, carrier changes and refusal to detach on backend failures.
* The [one-reply backend test](../../contrib/octep_tx2/tests/backend/README.md)
  passed both `reply` and `abort`. The first compared all 60 output
  bytes including 18 bytes of zero padding. The second stopped before
  delivery. Both rejected a matching frame submitted too early, a
  gratuitous announcement and a VLAN frame. After a further admin
  down/up cycle, RUNNING stayed clear, carrier stayed down, baud rate
  stayed zero and direct RX and TX attempts failed. In this kernel
  `net/if.c` discards the driver's return value for `SIOCSIFFLAGS`.
  A successful `ifconfig up` alone cannot establish readiness.
* The later [multi-frame test](../../contrib/octep_tx2/tests/native/README.md)
  ran two simulated jacks through separate bounded FIFOs. It checked
  wraparound, overflow, wrong-tag rejection, queue discard on admin
  or carrier loss, deadline expiry and detach. A stopped native test
  instance could be renamed and a new one attached under the original
  name. The guest also produced ARP, IPv4 and IPv6 echo replies and an
  IPv6 neighbor advertisement. A TCP SYN to a closed port elicited
  RST+ACK and a UDP datagram elicited ICMP port unreachable. These
  results cover neither application transfers nor physical isolation.
  The first physical ARP trial used the one-reply backend.
* The [two-port guest](../../tools/tx2-ifnet-guest/README.md) passed
  six steps on 2026-12-22. Two synthetic bindings created separate
  interfaces. The stopped second interface rejected RX and TX even
  after admin-up. The first rejected a stale carrier report after a
  down/up cycle, replied to ARP on VID 100, rejected VID 101 and a
  foreign jack tag, then refused detach while the VLAN existed. Both
  interfaces and the guest module were removed successfully.
* On 2026-12-23 the default guest test passed again. After unload, the
  same KVM guest built and ran `tests.sh dual`. Both parents had an
  active link and a VID 100 child on a different subnet. Two synthetic
  requests produced two correctly tagged ARP replies from FreeBSD.
  Stopping the first parent preserved the second reply. The test
  rejected cross-port tags, unicast destinations and transmit sources.
  Both six-step runs ended with all test interfaces and the module
  removed. There was no PCI device or switch in this test.
* Both [guest cases](../../tools/tx2-ifnet-guest/tests.sh) passed again
  with [read-only media reporting](../../contrib/octep_tx2/tx2_ifnet.c).
  `ifconfig -m` used `SIOCGIFXMEDIA` on the parents. The VLAN child
  forwarded `SIOCGIFMEDIA` to its parent. The simulated links showed
  `1000baseT` and, in the dual case, `2500Base-T` at full duplex.
  Admin down cleared carrier on the selected interface. The only
  listed mode was `autoselect` and an attempt to set it failed.
  These queries read the driver's published link state. They send no
  PHY commands. A cage's speed alone leaves the module type unknown.

## Reproduce the isolated boot

The host used the existing **XGS 4500 - RAM Boot** image, a serial console
at 115200 baud and a direct link to the dedicated Intel management port.
At the loader menu interrupt the countdown with Space and choose 3.
These settings lasted for one boot.

    set debug.uart_force_poll=1
    set debug.uart_poll_freq=1000
    set hw.amdiommu.enable=1
    set hw.iommu.dma=1
    boot -sv

Stay in single-user `/bin/sh`. The root was read-only `/dev/md0.uzip`.
Check `mount` and `/etc/fstab` first. If the image's `/tmp` tmpfs is still
absent, `mount /tmp` mounts just that entry. Verify with `df -T /tmp`
and use a private temporary directory there. No multi-user startup,
installation, persistent loader change or internal disk mount is needed.

    sysctl debug.uart_force_poll debug.uart_poll_freq dev.amdiommu.0
    python3 tools/tx2_probe.py --live

The [PCI probe](../../tools/tx2_probe.py) needs only its Python script
in live mode. Use the selector it reports for this boot with `pciconf -lbc`
to check the unbound PF. Keep identifying output private. Under
`dev.amdiommu.0` both `dma` and `ir` read 1. The checks below also
inspect the PF's DMA domain.

### Automatic RAM boot on 2026-12-23

The lab's removable 26.7 serial image set the same four tunables and
`boot_single="YES"`, `boot_verbose="YES"` in the loader configuration
on the image. No loader interaction was needed before the single-user
shell prompt. On the XGS 4500r1 revision 06, `uname -vm` reported
`FreeBSD 15.1-RELEASE-p1 stable/26.7-n283674-12334a596709 SMP amd64`.
The kernel digest matched the lab build. UART polling was active at
1000 Hz and DMA translation and interrupt remapping both reported 1.

Check `mdconfig -lv`, `mount` and `swapinfo` together before removing
boot media. Here `md0` was a **preload** of the 556 MiB root image,
the only mounts were read-only `/dev/md0.uzip` and devfs, and swap
was empty. A file-backed memory disk or a mounted partition would
require separate handling. The temporary module bundle went into
tmpfs. The boot media is needed again for the next start.

The isolated Intel management link negotiated 1000 Mbit/s full duplex.
Two bulk transfers stalled, including one after disabling segmentation
and checksum offloads. A fresh transfer to a separate directory passed
all SHA-256 checks with a 1200 kbit/s peer traffic limit and a 96 KiB/s
compressed stream. A subsequent small transfer required another link
restart. The cause is unknown. The rate limit was removed before any
front-panel traffic. These observations concern `igb0` only.

## Checks before the first ring claim

The [offer driver](../../contrib/octep_tx2/octep_tx2_pf.c) owned the sole
`177d:b200` PF, function 0, revision 0. No other TX2 driver or standalone
snapshot module ran alongside it. Attaching a PCI driver can itself
restore configuration on unbound devices through FreeBSD's
`pci_driver_added()`. Attach performed no SDP negotiation.

* `tx2_lab_prepare()` and [`tx2_lab_pci()`](../../contrib/octep_tx2/tx2_pf.h)
  required D0, memory decode only (`0x0002`), 16 GT/s x8, MSI-X disabled,
  host SR-IOV disabled and unchanged BARs of 8, 256 and 64 MiB respectively
  for BAR0, BAR2 and BAR4. Device Status `0x0019`, AER corrected `0x2000`
  and uncorrectable zero were already present before the experiment.
  The guard checks this exact baseline and leaves sticky bits intact.
  VSEC firmware status was independently observed at zero.
* [`tx2_dma_prepare()` and `tx2_dma_check()`](../../contrib/octep_tx2/tx2_iommu.c)
  used FreeBSD's DMA tag to establish translation for this boot. The
  checks covered interrupt remapping, the sole requester, its device
  table entry and an empty domain with a zeroed page-table root. There
  were no DMA mappings or pending unmaps. No test transfer was issued.
* [`tx2_read()`](../../contrib/octep_tx2/tx2_pci.h) checked BAR0 scratch
  `+0x205e0` for `0x02000000abcdabcd` immediately before each guarded
  BAR4 read with local interrupts disabled. The mapped pages covered
  table `+0x02000000`, management `+0x02100000` and NWA `+0x02200000`.
  An independent NPU reset during a read can still hang the host.
* The explicit pre-claim `.rescan` passed `tx2_lab_check()`. The map
  was v0.2, PEM 2, control SPI 152, management host/target 0/1 and NWA
  cookie/body 0/0. Ring control and RINFO were zero. The cached `.offer`
  showed `preflight=1`. A changed baseline ends the run.

## First SDP acknowledgement on 2026-12-21

The following names are relative to `dev.octep_tx2.0`. Reads of `.offer`,
`.sdp`, `.status` and `.ready` return cached results. The table records
the actions taken on this board. Neither store accepts a caller-selected
address or word.

| Stage | Observation |
|---|---|
| [`.claim`](../../contrib/octep_tx2/tx2_offer.h) | One 64-bit store of `0x10000` at BAR0 `+0x2c020` claimed ring 0. Readback matched before the first ring access. `IN_ENABLE0` and `OUT_ENABLE0` were zero, both idle bits were set and RINFO stayed zero. |
| `.offer` | `preflight=0 attempted=1 readback=1 idle=1 sampled=1 word=0xc10006 accepted=1`. The claim consumed the preflight. The offer encoded 64 VF0 rings, one ring per additional VF and 48 additional VFs. |
| [`.reply`](../../contrib/octep_tx2/octep_tx2_reply.c) | The companion rechecked the same PF, stopped pair, facility state and offered word. One 64-bit store of `0x404005` at BAR0 `+0x10080` (`IN_PKT_CNT0`) requested 16, 1 and 16 respectively. |
| `.sdp` | `attempted=1 polls=8 last=0x404006 ack=1`. Only the direction bits changed. The stopped pair was checked again. |
| `.snapshot` after ACK | At about +10 s the NWA cookie was still zero. At +87 s `.status` reported cookie `0xcafebabe` and body `0x34`. These samples bound the transition without dating it exactly. |

On the NPU itself, Linux `4.14.207-10.22.03` on aarch64 showed the
internal `177d:a0f6` SDP function move from 0/49 to 17/49 enabled VFs.
Separate reads confirmed `sdp_ring_attr/sdp_vf0_rings` = 16 and
`sdp_ring_attr/sdp_vfx_rings` = 1. NetAgent was running before and
after the exchange. `usfp` was seen only afterwards. The host PF
remained at 0/128. The [trace decoder](../../contrib/octep_tx2/tx2_sdp.h)
infers global VF slots 64 through 79 from the original reserved span.
Do not use these slots as PF BAR indices or physical port identifiers.

## Fresh boot through the first RPC reads on 2026-12-22

The same revision 06 board booted the kernel identified above with
`boot -sv`, 1000 Hz UART polling and AMD IOMMU translation and interrupt
remapping enabled. The fresh target initially had zero enabled SDP VFs
and no running `usfp`. Its `usfp` and `usfp_rh.ko` digests matched the
[Build 576 files](../families/octeon-tx2.md#rpc-source-cross-checks).
The host PF stayed at 0/128 enabled VFs throughout.

The table gives the order of the one-shot lab controls under
`dev.octep_tx2.0`. Each trigger takes 1. Load only the matching companion
for the next stage alongside the resident modules. Check each cached
report before continuing. Save the report before the next trigger can
replace it. The numbers of polls describe this run only.

| Module | Trigger | Report | Result |
|---|---|---|---|
| offer | `.rescan`, then `.claim` | `.status`, `.ready`, `.offer` | Preflight passed. Ring 0 offered `0xc10006`. |
| reply | `.reply`, then `.snapshot` | `.sdp`, `.status`, `.ready` | Request `0x404005`, ACK `0x404006` on poll 10. At +38 s the NWA cookie was `0xcafebabe` with body offset `0x34`. |
| nwa | `.discover` | `.inventory` | The complete 2,020-byte SWITCH_INIT reply had version 0 **before** acknowledgement. The 18 records included 12 external ports. |
| attrs | `.getattrs` | `.attrs` | All 48 GETs validated again, including 12 distinct unicast MACs. |
| check | `.inspect` | `.rings` | The first RPC word was `0x0100000000000000`, the other 28 words zero. Ring 0 gave `blocked=0x20` as detailed below. |
| layout | `.expand`, then `.inspect16` | `.layout` | PF control read back `0x100001`. All 16 stopped pairs matched the ring 0 profile. |
| layout | `.assign` | `.layout` | EPVF read back `0x800` on 16/16 pairs. The layout stage counted 17 stores including expansion, error 0. |
| buffers | `.rpcpage` | `.buffers` | One 4096-byte read/write mapping, six AMD translation table pages. |
| service | `.configure` | `.service` | Eight empty slots, three 64-bit configuration stores and one notification. ACK `0x01000001d7d3ab00` on poll 7. |
| calls | `.platform` | `.calls` | RPC 36 returned 232 payload bytes on poll 2. |
| calls | `.initial` | `.calls` | RPC 37 returned 14 payload bytes for base LIF 4 on poll 1. All fields were zero. |

### Why the first ring check blocked

The [initial scan](../../contrib/octep_tx2/tx2_queue.h) flags nonzero
interrupt levels. Both LEVELS words were `UINT64_MAX`. The input and
output controls read `0x14000000` and `0x10000000000`. Other sampled
queue configuration including EPVF was zero. The SDP acknowledgement
remained in `IN_PKT_CNT0`. The scan reports `EBUSY` for the levels bit.
The [layout check](../../contrib/octep_tx2/tx2_rings.h) requires the
exact stopped profile. Any other blocker ends the run. Assignment left
the levels, packet counter and disabled queues unchanged.

A target-side read with
`txcsr -q -a0 -b1 DPIX_EBUS_PORTX_CFG` returned `0x10000` in the low
48 bits. For this PEM 2 setup, DPI 0 port 1 had MOLR 256 and both MPS
and MRRS 128 bytes. Host PCIe Device Control was `0x2950`. The lab
driver left the target DPI configuration unchanged.

### How the two calls completed

The [transport](../../contrib/octep_tx2/tx2_transport.h) used the low
priority ring only. Relative to BAR4 `+0x02300000` it wrote the words
at +88 and +96 before publishing `0x00000001d7d3ab00` at +0. The target
raised byte 7. Each notification used a single 32-bit write of absolute
SPI 155 to SETSPI_NSR at BAR4 `+0x03c00040`. Never read the interrupt
distributor, even to flush writes.

For each [call](../../contrib/octep_tx2/tx2_exchange.h), FreeBSD
synchronized the same DMA page for device reads and writes. It staged
and checked a 16-byte descriptor at +4096 plus 16 times the slot index.
The descriptor held the mapped address, request length and
`NO_AGG_DMA` flag, with POST clear. Only then did it enable bus
mastering, publish the posted count at +72 and notify once. The done
count at +80 caught up to 1 and then 2. After each completion the host
waited 100 µs, disabled bus mastering, checked pending transactions and
the mapping, and synchronized the page for CPU access.

The [reply check](../../contrib/octep_tx2/tx2_rpc.h) verifies the
eight-byte header, including status, direction, command, seed progression
and length. The LE32 trailer after the four-byte-aligned payload is the
first LE32 header word plus the new done count modulo 2³². This additive
check uses no CRC. The trailer started at page offset 240 for
RPC 36 and 24 for RPC 37. Both reports had `master_off=1 drained=1
synced=1 trailer=1 bounded=1 complete=1 error=0`. PCI command returned
to `0x0002`.

* RPC 36 had no request payload. The [platform decoder](../../contrib/octep_tx2/tx2_lif.h)
  matched `XGS_1UL`, board `AMDA0203-0002`, ID 3, 18 cores, 128 interfaces
  maximum, one RPC ring, one PF, 16 VFs and 15 workers. These are target
  platform fields. The host did not enable SR-IOV.
* RPC 37 requested one entry using 12 bytes with base index `4 << 12`
  and VLAN 0. An empty LIF 4 does not establish an empty physical port
  table, a jack-to-tag mapping or a working Ethernet path.

## Port1 link and stopped queues on 2026-12-22

### A held MTU reply

After rechecking the fresh target and exclusive ownership, the operator
confirmed `.p1_epoch` with all jacks empty. NetAgent accepted `.p1_mtu`
but the host stopped before sending its receipt. Two reads with the
[passive inspection module](../../contrib/octep_tx2/octep_tx2_held.c)
agreed. The `.held` report showed `turn=1 request=32 status=1 reply=8
changed=0xc zero=0xe0 ack=0x14 rc=0`. NetAgent had translated the
switch tag and device field in place. The [corrected check](../families/octeon-tx2.md#port1-on-2026-12-22)
accounts for this at receipt time.

On this boot a temporary companion kept outside the repository verified
the translated command words `{3, 2, 4, 2, 1500, 0, 0, 0}` and the reply
header twice. It sent exactly one receipt without reissuing the SET.
Its remaining `r1_` operations correspond to the corrected `p1_` controls
below. This recovery was specific to the held transaction. Never replay
a command or release a response of uncertain ownership.

### Link and binding

1. In the [link sequence](../../contrib/octep_tx2/octep_tx2_link.c),
   `.p1_mac` and `.p1_up` set the inventoried MAC and STATE 1.
   `.p1_getmac` returned the same MAC. With all front jacks empty,
   `.p1_before` read STATE and KSETTINGS for each of the 12 tags.
2. With the serial console available, the isolated peer's cable moved
   from the dedicated management port to Port1 only. The second 24 GETs
   in `.p1_after` showed only bit 0 set in both change masks. Tag
   `0x8446` went from state 0 and
   speed 0 to state 1, speed 1000, duplex 1 and autonegotiation 1.
   The peer independently confirmed gigabit full duplex. After
   `.p1_peer`, `.p1_tx` set STATE 3. This stage completed 4/4 SETs and
   49/49 GETs.
3. The [binding module](../../contrib/octep_tx2/octep_tx2_binding.c)
   added LIF 4 with `.p1_add` (RPC 3). The `.p1_read` result (RPC 37)
   confirmed the MAC, MTU 1500, flags `0x0a` (admin up, L3, offload
   disabled) and DF 0. The `.p1_bind` request (RPC 5) associated
   LIF 4 with `0x8446`. The final `.binding` report had `phase=4 completed=5
   rc=0` and `plan=5`. All five calls passed synchronization, trailer
   and pending-transaction checks with bus mastering off after each.

### Stopped queue programming

On the appliance `.packetpages` grew the [DMA allocation](../../contrib/octep_tx2/tx2_buffers.h)
to 35 regions, 33,058 mapped pages and 70 AMD translation table pages.
The original RPC page and 16 receive regions of 8 MiB each were device
read/write. IQ0 (128 KiB), one TX page (4 KiB) and 16 descriptor lists
of 64 KiB each were device read-only. Each receive slot had a 2048-byte
stride and a configured buffer size of 1602 bytes.

[`.program`](../../contrib/octep_tx2/octep_tx2_program.c) verified all
115 writes by readback, including the zero writes to LEVELS and CNTS
on each side of each pair. The `.storage` report showed `checks=2 lists=16
entries=65536 handed=1 returned=1` and `error=0`. The two checks bracketed
the writes and the DMA synchronization of IQ0 and the descriptor lists.
All mappings stayed pinned. No queue was enabled, no credits or packet
doorbells were issued and `IN_PKT_CNT0` retained the SDP acknowledgement.

## Physical Port1 ARP trial on 2026-12-22

The [trial KLD](../../contrib/octep_tx2/octep_tx2_trial.c) came from
`ce1c4d71`. It operates once on the same guarded PF and holds its
exclusive lock throughout. The test briefly enables bus mastering.
It can change state even if the initiating sysctl returns an error.

### Reproduction on a fresh isolated test system

1. Complete the kernel and module checks, fresh target verification,
   exclusive RPC ownership, measured Port1 link, five acknowledged RPCs
   and stopped queue checks above. Require the exact 35-region mapping
   and the verified 115 register writes. A previous trial, uncertain
   target history, changed PCI state or failed check ends the procedure.
2. Keep serial access independent of the test. Connect only Port1 to
   the dedicated peer, with all other front jacks empty. The Linux
   test interface was alone in a network namespace with no route
   beyond the connected TEST-NET-1 subnet. It used `192.0.2.2/30`
   and the synthetic peer MAC in [tx2_stream.h](../../contrib/octep_tx2/tx2_stream.h).
   Verify 1000 Mbit/s full duplex, an unresolved neighbor for
   `192.0.2.1` and no existing `oxp0` on FreeBSD. Restrict changes
   to this isolated peer and the temporary test interface.
3. Prepare independent peer observation with `AF_PACKET` and the Linux
   neighbor table. The peer used a 350 ms ARP solicitation retry
   interval. Arrange a concurrent FreeBSD task to configure the new
   interface as soon as it appears. Keep other local transmitters off
   this port. FreeBSD can print its MAC at attach. Keep raw captures,
   console logs and neighbor output private.
4. With the verified trial companion loaded, the single trigger was
   `dev.octep_tx2.0.trial=1`. During the active window the first
   ordinary peer ping to `192.0.2.1` caused kernel ARP resolution.
   The [duplex check](../../contrib/octep_tx2/tx2_duplex.h) requires
   three distinct observations at least 50 ms apart. It rejects a
   queued burst as multiple witnesses. Only after the third qualifying
   request did `oxp0` appear. The concurrent FreeBSD task issued
   `ifconfig oxp0 inet 192.0.2.1/30 up`. The polling window is at
   most ten seconds with the final second reserved for IQ0. Do not
   wait for the trial sysctl to return before configuring the interface.
5. After the trigger returns, read the cached `dev.octep_tx2.0.traffic`
   report. Check the independent peer observation, `netstat` counters,
   queue stop results and PF PCI command. Do not trigger a second run.
   Neither a fetch count nor a successful local output call establishes
   delivery to the peer.

### What crossed the wire

All three peer ARP requests arrived on OQ14. The driver needed no slot
copy retries. It delivered only the third request to the stack after
the measured binding, admin-up and carrier checks. The reported
big-endian length was 134. The response word matched, the tag at
offset 16 was `0x8446` in network order, the metadata magic matched,
the security association index was zero and Ethernet began at byte 82.

FreeBSD produced one 60-byte ARP reply. The
[backend](../../contrib/octep_tx2/tx2_backend.c) copied the frame and
the [send check](../../contrib/octep_tx2/tx2_send.h) correlated it with
the request before the IQ0 post. The Linux peer independently observed
the 60-byte reply via `AF_PACKET` and its neighbor entry reached
`REACHABLE`. The ping initiated address resolution. No ICMP reply
was verified.

| Observation | Result |
|---|---|
| Output queues | `resets=16 enabled=16 credits=16 oq_stores=64`. Each queue received one grant of 4096 credits. The store total includes stops. |
| Input queue | `iq_stores=4 issued=1 fetched=1 returned=1`. IQ0 reset, enable, one post, disable. |
| IQ0 counters | `pkt=0x404007`, one above the SDP ACK. Low 32 bits of IN_CNTS were 1. `dbell=0x4000000000` had byte offset 64 and pending count zero. |
| [Stop checks](../../contrib/octep_tx2/tx2_stop.h) | `phase=9 error=0 stop=0 backend=0 complete=1 stopped=16 iq_idle=1 idle=1 master_off=1 drained=1 synced=1`. An independent PCI read returned command `0x0002`. |
| Interface counters | `netstat` showed one input and one output packet, 60 bytes each, with `Oerrs=1`. The backend reported `rejected=0`. The cause of the output error remains unknown. |

These last two counters cover different paths. The
[ifnet transmit routine](../../contrib/octep_tx2/tx2_ifnet.c) can count
an error before it invokes the backend. No trace identified which path
accounted for this event.

OQ13 also counted one packet that the trial did not consume. The
[later audit](#port1-traffic-on-2026-12-22) identified it as IPv4.
OQ13 and OQ14 retained `OUT_SLIST_DBELL=0x10000000ff0`, byte offset
256 and 4080 credits remaining. OQ0 retained 4096. The 16-credit
change on each active queue exceeds its packet count. Do not derive a
software consumer position or a safe refill count from that difference.

Two post-stop observations on the NPU with `txcsr` showed low 16 bits
`0x0001` for `SDPX_OUT_MCAST_CTL` and `0xffff` for
`SDPX_OUT_DROP_STATEX[0]`. `OUT_WMARK` read `0x400`. These readings
describe the stopped state only. The trial retained the mappings,
queue data and closed interface.

## Port1 traffic on 2026-12-22

The [cycle companion](../../contrib/octep_tx2/octep_tx2_cycle.c) at
`34f40f07` ran on the same boot. Only Port1 had a cable, connected to
the isolated peer. The operator deleted the original `oxp0` address,
set the interface down and renamed it `trial0`. That instance remained
permanently stopped.

1. Both target observations above showed SDP multicast idle and all
   16 drop-state bits set. These are queue checks. They say nothing
   about Ethernet multicast membership. The `.p1_audit=1`
   [slot check](../../contrib/octep_tx2/tx2_rest.h) validated all
   four retained slots under CPU ownership, including the extra IPv4
   frame on OQ13.
2. Within the 120-second audit validity period, `.p1_window=1` started
   one new `oxp0` with a 180-second upper bound. The
   [restart checks](../../contrib/octep_tx2/tx2_cycle.h) covered the
   inactive doorbell resets for IQ0 and all 16 OQs. The driver
   subtracted the recorded counts on three queues (`IQ0=1`, `OQ13=1`,
   `OQ14=3`) and preserved IQ0's packet statistic. Each OQ received
   one credit grant. The [service loop](../../contrib/octep_tx2/tx2_service_loop.h)
   used IQ0 for [single-buffer sends](../../contrib/octep_tx2/tx2_linear.h).
3. Check both endpoints, with the listener bound to the peer's
   isolated Ethernet interface. Keep cold neighbor tests separate
   from tests with a learned entry. At this checkpoint the host had
   made no multicast filter changes on the NPU.

| Test | Physical result |
|---|---|
| IPv4 echo | Peer to FreeBSD 5/5, reverse 4/4. The peer received 10/10 replies with 1472 bytes of data and DF set, another 12/12 at 1472 and 50/50 at 512. |
| Cold IPv6 discovery from the peer | An independent `AF_PACKET` capture confirmed three correct multicast neighbor solicitations. No advertisement returned and `oxp0` counters stayed unchanged. |
| Cold IPv6 discovery from FreeBSD | Fresh resolution and 3/3 echo replies. With the neighbor learned, the peer received 5/5 replies and 15/15 with 1452 bytes of data, filling the 1500-byte IPv6 MTU. |
| TCP and UDP over each IP version | In four separate exchanges, FreeBSD `nc` sent a small application request and received the checked response from the peer. |
| Interface controls | Admin down suppressed both IPv4 replies. Admin up restored 5/5. A request to change the MTU to 1600 failed. |

PF was initially disabled, with no rules, states, NAT or anchors.
The sole temporary rule `block drop in quick on oxp0 inet proto icmp icmp-type echoreq`
matched three packets (252 bytes). IPv4 echo returned 0/3 while IPv6
returned 3/3. Disabling PF and removing the rule restored the initial
empty ruleset and 4/4 IPv4 replies. This tested local FreeBSD PF input
only. Forwarding, port isolation and OPNsense policy remain untested.

`netstat` showed 153 received and 159 transmitted packets with zero
errors or drops on the new interface. After admin down and `.p1_halt=1`,
`.packets` reported `complete=1 fault=0`, 159 IQ0 completions and
`pkt=0x4040a6`. All 16 OQs stopped, IQ0 and the output path were idle,
DMA synchronization and drain checks passed and PCI command `0x0002`
confirmed bus mastering off. After removal of the lab addresses,
`.p1_release=1` detached only the new native interface. DMA memory
remained pinned.

The final audit validated all 155 completed slots, comprising four ARP,
101 IPv4 and 50 IPv6 frames. Two skips account for the two IPv4 probes
while down. There were zero FIFO drops and no extra completions for
the missing solicitations. See the [multicast evidence](../families/octeon-tx2.md#port1-traffic-and-ipv6-multicast-on-2026-12-22).

## Solicited-node multicast and payload checks

On the same isolated Port1 link, the
[filter companion](../../contrib/octep_tx2/octep_tx2_filter.c) at
`4d48178b` checked a stopped session after address removal and
`.p1_release`. Each new window required fresh confirmation of target
multicast IDLE and drop state followed by `.p1_audit`. The NetAgent
companion rechecked all twelve port states and the selected port's
speed and duplex before each filter change. The firmware reported
14 multicast slots and 17 total slots on Port1.

1. With only Port1 linked at 1000 Mbit/s full duplex, `.p1_join=1`
   sent SET `0x49` for the solicited-node group of `2001:db8:1::1`.
   The eight-byte reply had marker `0x14` and return code zero. The
   host returned ownership once. No ALLMULTI or PROMISC request was sent.
2. Start the bounded session as above. Enable IPv6 on `oxp0` and assign
   the lab address with a /64 prefix. Wait for address validation. With
   the isolated peer's neighbor entry removed, capture its outgoing
   solicitation and the incoming advertisement. One of each appeared.
   Repeat with a fresh peer entry before each pair of 1452-byte IPv6
   echo payloads. All five attempts ended in REACHABLE and returned
   both replies.
3. Add a temporary local IPv6 alias with a different solicited-node
   group. It too was reachable from an empty cache. Remove the alias.
   Three solicitations for a third, unconfigured address produced no
   reply, three additional interface input drops and no increase in the
   stack's received frame count.
4. After stopping the session and verifying the next audit,
   `.p1_leave=1` sent SET `0x4a` with the same group. Its ACK and
   release matched the add. In a third window cold discovery still
   worked twice. The negative control again produced three host drops.
   The host must enforce group membership independently of the switch.

The second window also exercised larger payloads. The peer listener
was restricted to the isolated link and verified the expected source
and data before sending the bytes back in reverse order. The sender
checked every returned byte. Each TCP transfer used 256 KiB of the
repeating byte sequence 0 through 255. UDP used one prefix of that
sequence per test, 1472 bytes for IPv4 and 1452 bytes for IPv6.
All four exchanges succeeded. A separate IPv4 run with 1400-byte
payloads, DF and 5 ms spacing returned 400/400 echoes.

A temporary local PF rule matching incoming IPv6 echo requests on
`oxp0` counted four packets and 416 bytes. IPv6 returned 0/4 while
IPv4 returned 4/4. Restoring the original disabled PF and empty rule
set restored IPv6 to 4/4. This experiment used the FreeBSD kernel
in single-user mode. It did not apply an OPNsense configuration.

| Window | Delivered to stack | Software drops | IQ0 posted and retired | Final IN_PKT_CNT |
|---|---:|---:|---:|---|
| After add | 1114 | 3 | 1013 | `0x40449b` |
| After delete | 12 | 3 | 19 | `0x4044ae` |

Both runs reported zero FIFO drops, all 16 OQs stopped, IDLE, drain
and busdma synchronization. The PCI command returned to `0x0002`.
The post-add audit accounted for 1117 slots including all three drops.

## Handoff on a stopped PF

The 2026-12-22 Port1 session had ended and its addresses and interface
had been removed. The original, renamed trial interface stayed down.
No new SDP negotiation, SWITCH_INIT, LO setup or page mapping was needed.

1. Recheck the global multicast idle and drop indicators as above and
   the direct peer link. From the same boot, run `.p1_audit=1` and
   require `ready=1`. The two reads of all eight descriptors by
   [slots](../../contrib/octep_tx2/octep_tx2_slots.c) agreed. The
   first five had the registered page, flags 2 and lengths 232, 14,
   0, 14 and 0. The final three were zero. There was no read of the
   interrupt distributor.
2. With the released, checked owner, load the matching
   [fabric module](../../contrib/octep_tx2/octep_tx2_fabric.c).
   The retained LIF readback in host RAM ended in LE16 `0x000a`.
   The target writes only the first 12 of these 14 bytes
   (`usfp_rh.ko`, `lif_fpop_read` at 0xc884–0xc8ec). A subsequent
   empty entry must have all 12 defined bytes clear. Permit the
   two flag bytes only when the previous confirmed readback retained
   them. An initial empty LIF still requires all 14 bytes clear.
3. Within the audit interval, `.jack_take=1` transferred ownership
   once. The previous window cannot run again. The new owner preserved
   the five receipts and the measured binding. The queue packet count
   stayed at `0x4044ae`. A `.jack_sense=1` query reported link mask 1
   and 1000 Mbit/s. These observations preceded any second LIF.

Only the untagged handoff module accesses the original cycle layout.
The [net module](../../contrib/octep_tx2/octep_tx2_net.c) has its own
1518-byte frame buffers and distinct FIFO and ifnet symbols. Its
`.net_check` rechecks the parked rings, the last RX memory, the LO
ring and the link. Run it only on an isolated peer after the two
independent target checks. Each check is for one session on the
current jack. All numbers used as jack IDs below start at 1.

## Physical VLAN tests on Port1

The first hardware test of the optional single-tag path used
`bf813275` and the preceding handoff. On the isolated peer, create
one 802.1Q child with VID 100, a /30 IPv4 link and a /64 IPv6 link.
Keep forwarding, router advertisements and default routes disabled.
Use a different subnet on the untagged parent. Configure a static
child on FreeBSD before releasing the packet loop. The example uses
documentation prefixes. The previous untagged lab peer still applies.

    sysctl dev.octep_tx2.0.net_check=1
    sysctl dev.octep_tx2.0.net_status
    sysctl dev.octep_tx2.0.net_run=1 >net.log 2>&1 &
    # Wait for oxp0 to attach with carrier down.
    ifconfig oxp0 up
    ifconfig oxp0.100 create
    ifconfig oxp0.100 up
    sysctl dev.octep_tx2.0.net_go=1
    # Require carrier up and active=1 phase=4.
    ifconfig oxp0.100 inet 198.51.100.1/30
    ifconfig oxp0.100 inet6 -ifdisabled
    ifconfig oxp0.100 inet6 2001:db8:100::1/64

The peer used address 2 on both subnets. It received 6/6 echoes of
1472 IPv4 payload bytes with DF and 6/6 echoes of 1452 IPv6 bytes.
An empty IPv6 neighbor cache produced a multicast solicitation and
a matching advertisement. Each IP version also passed the 256 KiB
TCP and single-datagram UDP payload checks described above.

| Test | Result on the direct cable |
|---|---|
| Three broadcast ARPs on VID 100, three on unconfigured VID 101, three more on VID 100 | 3, 0, 3 replies. The parent recorded three new input drops. The child recorded six new arrivals. |
| Local PF blocking incoming IPv4 echo requests on `oxp0.100` only | PF counted 20 packets and 1680 bytes. No IPv4 replies. IPv6 passed 4/4. Restoring disabled PF with no rules or states restored IPv4 to 4/4. |
| Concurrent IPv4 echoes with DF and 1472-byte payloads after clearing both neighbor entries | 50/50 on `oxp0` and 50/50 on `oxp0.100`. |

End the session with `.net_halt=1`, wait for the background process
and check `.net_status` and the PCI command. The controller audited
832 slots, including the three deliberate drops, delivered 829
frames, and retired all 702 sends. The final packet count was
`0x40476c`. All 16 OQs stopped, idle, master-off, drain and sync
were confirmed and PCI command was `0x0002`. Remove the VLAN child,
delete the parent address, bring the parent down, then issue
`.net_release=1`. Verify that only the earlier closed trial remains.

This session had a 240-second upper bound and one cabled jack. It
does not validate inter-jack isolation, 802.1ad, dynamic trunk changes,
or OPNsense rule generation. The [guest test](../../contrib/octep_tx2/tests/vlan/README.md)
describes the other restrictions, including untagged multicast on a trunk.

## Handoff for the next physical session

On 2026-12-22 the driver released the Port1 VLAN session and completed
`.jack_prepare=2` with the direct peer still on Port1. Port2 accepted
the three setup requests for MTU, MAC and admin-up. All three replies
were acknowledged and released. The driver read back the MAC and
recorded the initial link mask `0x1`. The cable stayed on Port1.
The later `.jack_sense=2` therefore returned `ENOLINK`, with no fault.
The reported speed of zero refers to the selected, empty Port2.

The final cached state was `cable=1 pending=2 up=0x1 rpc=5 acked=0x1
measured=1 pkt=0x40476c`. The PCI command remained `0x0002`. Only the
closed `trial0` remained among the experimental interfaces. The PF and
DMA mappings stayed pinned for that boot. Port2 remained a candidate
until the [next day's cable move](#port2-on-the-same-target).

* On this same boot, verify the state above, the stopped queues and
  the isolated peer. Do not repeat `.jack_take` or `.jack_prepare`.
  Move only the direct cable to Port2. Require an independent
  down/up event at the peer and `.jack_sense=2` reporting exactly
  `up=0x2` with matching full-duplex speed. A speed mismatch stops
  the experiment.
* After that match, `.jack_moved` takes the observed peer speed in
  Mbit/s. Recheck global idle, drops and errors before the one-shot
  `.jack_bind=2`. Verify all four replies, including the first
  eight-slot LO ring wrap, stopped DMA and `acked=0x3`. Require three
  spaced, isolated ARP arrivals in `.net_learn=2` after a fresh
  `.net_check=2`. Audit shutdown and the resulting two measured
  bindings before trying a separate `.net_run=2` session.
* On a different boot, rediscover the device, firmware state and
  ownership from the beginning. No retained counter or successful
  measurement licenses a replay of a write across boots.

## Fresh target on 2026-12-23

The lab modules came from `87e79239`. The unbound PF was again
`177d:b200` with VSEC status 0. The independent NPU console showed
Linux `4.14.207-10.22.03` on aarch64, PEM 2, 0/49 internal VFs,
NetAgent running and no `usfp`. Both Build 576 digests matched.
The host saw the same scratch, v0.2 facility table and empty NWA
mailbox. The offer was `0xc10006`. The `0x404005` request received
`0x404006` on poll 7. A sample about 37 seconds after the request
showed cookie `0xcafebabe` and body `0x34`. The target now reported
17/49 internal VFs, 16 VF0 rings, one ring per other VF, NetAgent
and `usfp`. The internal console's ring attributes required an explicit
newline after each read to distinguish the value from the shell prompt.

The 2020-byte version 0 inventory again had 18 records. All 48 GETs
completed, with 12 distinct unicast addresses and every link down.
Ring inspection reproduced only `blocked=0x20`. All 16 pairs passed
before assignment and read back after 17 stores. The target DPI
configuration again ended in `0x10000`. RPC setup took seven polls.
Commands 36 and 37 returned the same 232-byte platform and 14-byte
empty LIF 4 in two polls and one poll respectively.

This boot exercised the corrected [SET receipt check](../../contrib/octep_tx2/tx2_get.h)
directly. The Port1 MTU, MAC and STATE 1 each completed with one
receipt and one release. MAC readback matched. The first 24 STATE
and KSETTINGS GETs completed with all front jacks down.

### Port1 after a fresh start

The peer observed a link drop and recovery at 1000 Mbit/s full duplex
on moving from management to Port1. Both change masks were 1. The
second series of 24 GETs showed autonegotiation and 1000/full. The
STATE 3 receipt completed the fourth SET. All three LIF RPCs completed
on poll 1. The read returned MTU 1500, the expected address, flags
`0x0a` and DF 0. The host retained 35 mapped regions, 33058 pages,
70 translation table pages, 65536 RX entries and 115/115 verified
configuration stores.

The target CSR utility rejected an unindexed `SDPX_RX_ERR_TYPE`
lookup. This is the per-ring `SDP()_R()_ERR_TYPE` register. The
SDK's `CAVM_SDPX_RX_ERR_TYPE(a,b)` requires the SDP and ring indices.
For ring 0 the read was `txcsr -q -a0 -b0 SDPX_RX_ERR_TYPE`.
It returned zero before the trial and only bit 35 (`PORT_DIS`) after
the stop. A single truncated UART result was discarded. Comparing
the complete expected word on the target with `grep -cx` gave two
independent matches. The host audited all 16 rings separately.

* The peer observed ARP requests at 4, 356 and 708 ms, received the
  60-byte reply and entered REACHABLE. The initiating ping received
  no ICMP response in this ARP-only trial. Three requests were
  consumed on OQ14, with length 134 and Ethernet offset 82. The
  additional IPv4 frame arrived on OQ2 this time, previously OQ13.
  The stopped trial again reported one output error at the interface
  and zero backend rejections. IQ0 advanced to `0x404007`.
* The subsequent native window delivered 6/6 DF echoes from the peer
  and 4/4 from FreeBSD with 1472-byte payloads. Round-trip means were
  0.974 and 1.073 ms respectively. Interface counters were 11 RX
  (15200 bytes), 12 TX (15260 bytes), no errors. OQ1, OQ13 and OQ14
  accounted for six, four and one frames. All 12 posts completed and
  the packet statistic reached `0x404013`. Both stops showed all 16
  OQs disabled, idle, drained and synchronized, PCI command `0x0002`.
* The second audit accepted all 11 frames. Both LO descriptor reads
  matched. The [fabric module](../../contrib/octep_tx2/octep_tx2_fabric.c)
  at `ea571bc1` took ownership with five receipts and retained flag
  bytes 10. The VLAN-capable driver verified the parked Port1 state.
  Port2 setup completed three SETs with three receipts and releases.
  Only Port1 was linked before the move.

### Port2 on the same target

The isolated peer went down and came up again at 1000 Mbit/s full
duplex. With no other jack connected, `.jack_sense=2` returned mask
2. Both sets of 24 GETs had exactly 24 receipts and releases, with
12-byte STATE and 20-byte KSETTINGS replies. The physical change did
not clear the old port's settings.

| Port | STATE before / after | Mbit/s before / after | Duplex before / after |
|---|---|---|---|
| Port1 | 1 / 0 | 1000 / 1000 | full / full |
| Port2 | 0 / 1 | 0 / 1000 | unknown / full |

The first validator stopped at AFTER with `ENOLINK`, before peer
confirmation, the TX SET or any new RPC. A temporary readout of the
pinned host records isolated the discrepancy to Port1. The
[corrected check](../../contrib/octep_tx2/tx2_jacks.h) accepts retained
1000/full on a previously acknowledged copper jack. A falling edge must
match the prior settings. The scan records STATE changes on mask 3 and
settings changes on mask 2. Only STATE contributes to the carrier mask.

This boot used a temporary, boot-specific companion outside the driver.
Its first preflight incorrectly required an empty DMA domain and stopped
before adopting anything. The corrected preflight checked all 35 existing
mappings, both complete scans, the three prior SET receipts, the previous
11 RX frames, the stopped queue image and the five LO receipts. It copied
the host record under the PF lock, retaining the original failure record.
Only the PEER and TX steps remained after fresh link verification. No
SET was replayed. On a fresh target use the corrected fabric module and
the regular `.jack_moved=1000` path. The temporary handoff is neither
required nor a general recovery procedure.

| LO call | Command | Slot | Reply bytes | Last two read bytes as a little-endian word |
|---|---|---|---|---|
| 6 | 37, read LIF 5 before setup | 5 | 14 | 10 |
| 7 | 3, add LIF | 6 | 0 | n/a |
| 8 | 37, read back | 7 | 14 | 10 |
| 9 | 5, associate port | 0 | 0 | n/a |

Each reply arrived on the first poll. All four showed completion,
bus mastering off, drain and CPU synchronization. Call 9 crossed the
eight-slot ring boundary. The counters reached 9 and the acknowledged
mask was 3. No packet binding was inferred from the LIF number.

The VLAN-capable net module from `87e79239` ran `.net_learn=2` after
a fresh `.net_check=2`. Of five spaced 60-byte ARP requests from the
peer, the first three completed the measurement on OQ14. All had tag
`0x8546`, a matching sender and length 134. The host posted no packet
and published measured mask 3 only after draining. A separate checked
`.net_run=2` then created `oxp1`. The untagged parent used MTU 1500.

* IPv4 DF echoes with 1472-byte payloads passed 4/4 in both directions.
  The peer's initial IPv6 test lacked a route. After configuring its
  lab address, two independent cold neighbor tests each observed three
  outgoing solicitations and no advertisement. The latter left the
  FreeBSD RX counter unchanged at 337. FreeBSD-initiated discovery
  succeeded, followed by 3/3 echoes from FreeBSD and 4/4 from the peer,
  both with 1452-byte IPv6 payloads.
* Both endpoints verified every byte of 256 KiB TCP exchanges over
  each IP version and of 1472-byte IPv4 and 1452-byte IPv6 UDP datagrams.
* A temporary local PF rule on `oxp1` blocked 6/6 IPv4 echo requests
  (504 bytes counted). IPv6 passed 4/4. Restoring the original disabled
  PF with no rules or states restored IPv4 to 6/6. This exercised local
  FreeBSD filtering. Forwarding through OPNsense still needs testing.
* Concurrent IPv4 DF pings returned 50/50 on the parent and 50/50 on
  VID 100, both with 1472-byte payloads. The child reported 51 input and
  52 output packets with no errors or drops.
* The stop accounted for 803 frames (4 ARP, 452 IPv4, 347 IPv6) and
  701 completed posts, no skips or drops. The packet statistic was
  `0x4042d0`. All 16 queues stopped, idle, drained and synchronized.
  PCI command was `0x0002`. Address removal and admin down preceded
  `.net_release=1`.

### Returning to a measured jack

On a parked PF with no pending jack, move the same isolated peer
between two already measured jacks. Verify the independent link
transition. Use `.jack_sense` with the destination number and require
exactly that link at the peer's full-duplex speed. Supply the observed
speed in Mbit/s to `.jack_reselect`. The [selection check](../../contrib/octep_tx2/tx2_lan_ports.h)
requires both bindings and the complete LIF bank from the same NPU
boot. It checks the original observation and a second 13-GET scan.
Only the selected jack changes. The next stopped memory audit retains
the previous packet source. No SET, RPC or queue start is involved.
The [portable tests](../../tools/test-tx2-jacks.c) exercise both
directions with simulated bindings. The [live Port8 to Port1 move](#eight-interfaces-and-one-live-cable)
later exercised reselection after parking.

## Experimental ring reuse and carrier polling

The [LAN companion](../../contrib/octep_tx2/octep_tx2_lan.c) ran on
the XGS 4500r1 at `f27646b9` on 2026-12-23. The VLAN results above
used the earlier single grant. This version permitted one active
jack and kept all other measured interfaces stopped. Each active
scan read 12 NetAgent STATE attributes and the selected KSETTINGS.
The mailbox request and receipt are writes. Each GET has a 50 ms
budget. A full scan is required after each new admin generation.

The [refill path](../../contrib/octep_tx2/tx2_refill.h) uses the
existing coherent amd64 arena. It requires stable copies, validated
ingress and cleared, synchronized slots before returning credits.
The first isolated test must use `.lan_check` after the independent
NCB checks, then `.lan_prove` for the same measured jack. Use the
current session number for `.lan_go` after admin-up. Wait for phase 4,
nonzero speed and at least one completed scan before sending any test
burst. A first batch of at least 32 spent buffers on one queue ends
the probe. Verify completions and all shutdown fields including BME
off. Repeat the global idle and drop checks, remove VLANs and addresses,
bring the interface down and supply that session number to `.lan_park`.
Require a successful audit and `proven=1` before attempting a longer
`.lan_run`. The total window is bounded to 240 seconds.

### Port2 filter and first credit return

The stopped check showed 14 multicast slots and 17 MAC slots. With
only the peer on Port2, `.lan_join=2` consumed a fresh `.lan_check=2`.
This issued SET 0x49 once for the solicited-node address of the lab
IPv6 endpoint. The eight-byte response carried marker 0x14 and rc 0.
There was one post, one receipt and one release. Bus mastering stayed
off. Neither promiscuous mode nor ALLMULTI was enabled. If testing
`.lan_leave`, use the same checked jack, group and session owner.
Do not also use the earlier Port1 filter companion on the same jack.

After repeating the target checks and `.lan_check=2`, the first
`.lan_prove=2` attached `oxp0` stopped and `oxp1` enabled. Only the
latter went administratively up. After `.lan_go=1`, NetAgent reported
1000 Mbit/s. A cold neighbor lookup from the peer captured one
solicitation and one advertisement. A burst of 32 IPv4 DF echoes with
1472 bytes returned 32 replies. The first grant returned exactly 32
buffers on OQ1. There were 37 inputs, 44 completed sends and 286
GETs across 22 scans. The stop reported 16 stopped, idle and drained,
IQ idle, BME off, synchronized, complete, no error. After the second
target observation, address removal and admin down, `.lan_park=1`
detached both interfaces. It reported `proven=1` with packet statistic
`0x4042fc`.

### Port2 ring wraps and carrier recovery

A fresh check, `.lan_run=2`, admin up and `.lan_go=2` restarted the
same queues. The direct peer used no default route or forwarding.

| Test | Result |
|---|---|
| 1472-byte IPv4 DF echo payloads, 5 ms spacing | 8320/8320 in 41.635 s, mean RTT 1.105 ms |
| Concurrent 1452-byte IPv6 echo payloads | 50/50 |
| FreeBSD admin down, then up | Published speed dropped to zero, 0/10 replies. A fresh scan restored 1000 Mbit/s and 10/10 replies. |
| TCP with byte comparison on both ends | 8 MiB each way for IPv4 and again for IPv6 |
| Disable the peer NIC without changing FreeBSD admin state | Carrier fell to zero while scans continued. It recovered at 1000/full. Both IP versions returned 50/50 full-MTU replies. |
| MTU 1501 | Rejected with EINVAL. MTU stayed at 1500. |
| Add a temporary IPv6 alias with a different solicited-node group | 4/4 replies with an empty neighbor cache. A third, unconfigured address produced no reply and three more input drops with no increase in packets delivered. |

The stopped report showed 2054 GETs, 158 scans, two revocations,
30370 copied frames and 30353 delivered, including 5 ARP, 19209 IPv4
and 11139 IPv6. The 17 skipped frames include the down and negative
control periods. Individual causes were not logged for all skips.
The inactive interface stayed at zero packets during the payload tests.
There were 945 credit grants for 30242 buffers and six full RX ring
wraps. OQ4, OQ13 and OQ15 completed 8321, 11021 and 10879 frames.
All 26035 posts completed, crossing the 2048-entry IQ twelve times.
No late frames or backend drops were reported. The repeated stop and
park checks passed, with `pkt=0x40a8af`, PCI command `0x0002` and both
interfaces detached. This run does not establish line rate or continuous
service across restarts.

## Ports 3 through 8 on 2026-12-23

The same isolated peer moved one jack at a time from Port2 to Port8.
Each link came up at 1000 Mbit/s full duplex. This boot retained the
[temporary Port2 companion](#port2-on-the-same-target). Its `r2_prepare`,
`r2_sense`, `r2_moved` and `r2_bind` steps correspond to the regular
`.jack_prepare`, `.jack_sense`, `.jack_moved` and `.jack_bind` controls.
Each new jack needed four low-priority RPCs to check the empty LIF,
add it, read it back and associate the port.

After a fresh `.net_check`, `.net_learn` saw three matching ARP
requests on OQ14 for each jack. Each RX length field was 134 for a
60-byte Ethernet frame. IQ0 stayed stopped during learning. The
table includes Port1 and Port2 from earlier on this boot. LO call 1
identified the platform. The measured mask records confirmed bindings,
with bit 0 for Port1. Only one jack had carrier at a time.

| Jack | Interface | Ingress tag | LIF | LO calls | Measured mask |
|---|---|---|---:|---|---|
| Port1 | `oxp0` | `0x8446` | 4 | 2–5 | `0x01` |
| Port2 | `oxp1` | `0x8546` | 5 | 6–9 | `0x03` |
| Port3 | `oxp2` | `0x8646` | 6 | 10–13 | `0x07` |
| Port4 | `oxp3` | `0x8746` | 7 | 14–17 | `0x0f` |
| Port5 | `oxp4` | `0x8846` | 8 | 18–21 | `0x1f` |
| Port6 | `oxp5` | `0x8946` | 9 | 22–25 | `0x3f` |
| Port7 | `oxp6` | `0x8a46` | 10 | 26–29 | `0x7f` |
| Port8 | `oxp7` | `0x8b46` | 11 | 30–33 | `0xff` |

On each of Ports 3 through 8, the driver required a fresh `.lan_check`
for `.lan_join` and another for `.lan_run`. The multicast request
returned `group=1 used=0x2 set=1/1/1 len=8 ack=0x14 rc=0` each time.
Only the new interface went up. The others attached administratively
down and their packet counters stayed at zero.

Starting with empty neighbor caches, the peer sent concurrent
1472-byte IPv4 DF and 1452-byte IPv6 echo payloads. Each jack
returned 64/64 replies for each IP version. Port3 passed a second
64/64 pair. Both endpoints compared the contents of 256 KiB TCP
transfers and UDP datagrams in both directions over both IP versions.
UDP payloads were 1472 bytes for IPv4 and 1452 bytes for IPv6.

| Jack | RX | TX | RX buffers returned | Credit grants | Link scans |
|---|---:|---:|---:|---:|---:|
| Port3 | 929 | 826 | 902 | 28 | 29 |
| Port4 | 773 | 697 | 710 | 22 | 39 |
| Port5 | 782 | 695 | 771 | 24 | 16 |
| Port6 | 786 | 695 | 772 | 24 | 16 |
| Port7 | 771 | 696 | 710 | 22 | 16 |
| Port8 | 795 | 697 | 774 | 24 | 16 |

The [poll loop](../../contrib/octep_tx2/tx2_lan.h) returns credits
once an OQ has at least 32 cleaned buffers. Smaller batches can stay
uncredited at stop, so the returned count can be lower than RX.
All six runs reported zero skipped frames. Each stop showed idle
queues, drain, synchronization and completion with bus mastering off
(PCI command `0x0002`). All six sessions parked successfully. After
Port8, all eight interfaces were detached and the PCI command was
still `0x0002`.

These untagged tests extend the measured mapping and payload checks.
The physical VLAN and local PF tests above cover Port1 and Port2.

## Eight interfaces and one live cable

On 2026-12-23 from 17:36 to 17:41 local time, the XGS 4500r1 ran
two sessions based on `5df9542e`. The matching OPNsense 26.7 KVM
guest built 22 modules. All 33 C tests passed under GCC and Clang
with sanitizers. Both ifnet guest modes passed. The measurements
below came from the appliance.

The older LAN module remained pinned. For this boot only, a copy of
the [LAN companion](../../contrib/octep_tx2/octep_tx2_lan.c) used a
different module name, `.mp_` controls and separate global native and
ifnet symbols. Both modules shared one PCI function. A fresh build
uses the regular `.lan_` controls, including `.lan_multi`. Never
repeat a multicast join through another pinned owner.

### Session 1 on Port8

After `.mp_check=8`, `.mp_prove=8`, admin up and `.mp_go=1`,
`ifconfig` read `1000baseT` full duplex through the driver's native
ifmedia support. The peer received 32/32 IPv4 DF replies with
1472-byte payloads. OQ7 reported 48 fetched,
32 completed, 32 cleaned and 32 returned in one grant. Four scans
used 52 GETs. The driver recorded 33 RX, 34 TX and `pkt=0x40b9a3`,
then stopped and parked.

### Session 2 from Port8 to Port1

After `.mp_check=8` and `.mp_multi=8`, all eight interfaces went
administratively up. Only one isolated peer was connected. The
argument 8 selects the starting jack. With `.mp_go=2` the driver reported
`selected=0xff admin=0xff carrier=0x80`. FreeBSD `ifconfig` showed
`1000baseT` full duplex on `oxp7` and no carrier on the other seven.

* Port8 repeated the cold neighbor test with 64/64 concurrent echoes
  per family, 1472 bytes with IPv4 DF and 1452 with IPv6. Both ends
  verified 256 KiB TCP transfers and full-size UDP payloads of 1472
  and 1452 bytes in both directions.
* Port8 and Port1 used distinct /30 documentation subnets. Assigning
  an address to `oxp0` without carrier produced one output error.
  The same test on the unplugged `oxp6` reproduced one output error
  with zero packets sent or received.
* Both ends saw the link fall and recover as the peer moved to Port1.
  The [carrier mask](../../contrib/octep_tx2/tx2_panel.h) became
  `0x01` with all eight interfaces up, without a new SET or restart.
  Port1 returned 64/64 full-MTU IPv4 DF echoes. Taking `oxp0` down
  changed admin to `0xfe` and carrier to zero. Bringing it up restored
  `0xff` and `0x01` respectively, followed by 48/48 replies.

FreeBSD PF started disabled with an empty ruleset. An inbound IPv4
echo block on `oxp7` counted zero packets and Port1 replied 6/6.
Moving the rule to `oxp0` produced 0/6 replies and counted six packets
and 9000 bytes. Removing it restored 12/12 replies. PF ended disabled
with an empty ruleset. This tested local filtering on the receiving
interface.

Both `oxp0` and `oxp7` had a VID 100 child. Concurrent tagged and
untagged full-MTU IPv4 DF echoes on Port1 passed 64/64 each. The
Port8 child stayed at zero packets. With `oxp0.100` down, untagged
traffic passed 10/10 and ten tagged attempts produced no replies.
The Linux peer reported send buffer errors during neighbor resolution.
FreeBSD counted three input drops. The number of tagged frames on the
wire is unknown. Bringing the child up restored 10/10 on each path.
Both VLANs were destroyed before `.mp_halt=2`.

| Stopped report | Observation |
|---|---|
| Carrier polling | 180 scans of 12 STATE and 8 KSETTINGS GETs, 3600 GETs total. Longest poll step 5193 µs. Five changes, two revocations. |
| Receive | 1110 frames copied, 1105 delivered, five skipped. The VLAN test accounts for three skips. Two remain unexplained. |
| RX / enqueued TX | `oxp0` 304 / 299, `oxp7` 801 / 697. All others zero. No native queue drops. |
| Rings | 1001 buffers returned in 31 grants, no late frames. All 996 sends completed, `pkt=0x40bd87`. |

All 16 queues stopped, idle and drained, with completion confirmed.
After a second independent NCB check, address removal and admin down,
`.mp_park=2` detached all eight interfaces. PCI command was `0x0002`.

The same boot's `.r2_sense=1` and `.r2_reselect=1000` verified Port1
with two scans. The report showed `sample=1 cable=1`, 33 RPCs as
before, `acked=0xff`, eight measured bindings and 18 windows. The
regular LAN owner had never joined the Port1 group on this boot.
The older filter companion had never loaded on this boot. A fresh `.lan_check=1`
and `.lan_join=1` produced one new receipt with `mc=14/17 used=0x2`
and `set=1/1/1 len=8 ack=0x14 rc=0`.

### Parked ring error acknowledgement

After session 2 on 2026-12-23 the next `mp` check returned
`Device busy`. The XGS 4500r1 was parked at window 18. Independent
[target NCB reads](#port1-after-a-fresh-start) agreed with the host
on all 16 rings. All were idle. Only rings 1 and 4 had `DBELL_EMPTY`
alongside `PORT_DIS`. A packet arriving while the queues were stopped
could explain this. The triggering event remains unknown.

The [Marvell ATF archive](../families/octeon-tx2.md#native-sdp-and-netagent-exchanges-on-2026-12-21)
in SDK 10.22.03 defines `SDP()_R()_ERR_TYPE` in `cavm-csrs-dpi.h`
(15803–15912). Bit 34 records a packet from NIX TX with no available
output buffers. Bit 35 records a transition to drop state on disable.
Both are write-one-to-clear (W1C). Marvell's FreeBSD driver at
`feff516abfa141766045a2d4d91a38d74e4ff445` uses 64-bit accesses and
writes back the observed error word in its output interrupt handler
([octep_cn9k_pf.c, lines 457–480](https://github.com/MarvellEmbeddedProcessors/pcie_ep_octeon_host/blob/feff516abfa141766045a2d4d91a38d74e4ff445/drivers/octeon_ep/octep_cn9k_pf.c#L457-L480)).
The register definition in
[octep_regs_cn9k_pf.h, lines 256–259](https://github.com/MarvellEmbeddedProcessors/pcie_ep_octeon_host/blob/feff516abfa141766045a2d4d91a38d74e4ff445/drivers/octeon_ep/octep_regs_cn9k_pf.h#L256-L259)
and the [ring stride on line 58](https://github.com/MarvellEmbeddedProcessors/pcie_ep_octeon_host/blob/feff516abfa141766045a2d4d91a38d74e4ff445/drivers/octeon_ep/octep_regs_cn9k_pf.h#L58)
give PF BAR0 offset `0x10400 + ring * 0x20000`.

The peer stopped transmitting before acknowledgement. A temporary
`ec` build used the same handlers as `.lan_empty_check=18` and
`.lan_empty_ack=18`. The argument is the ring bitmap `0x12` in decimal,
which happened to match the window number. The
[parked PF checks](../../contrib/octep_tx2/tx2_empty_io.h) verified
the same target, packet counter and window, bus mastering off,
drained DMA, disabled queues, zero credits and the exact error words.
The host repeated the checks before acknowledgement, rechecked each
selected ring at the store and verified all 16 after each write.

| Ring | Initial `R_ERR_TYPE` | PF BAR0 offset | 64-bit W1C value | Final `R_ERR_TYPE` |
|---|---|---|---|---|
| 1 | `0xc00000000` | `0x30400` | `0x400000000` | `0x800000000` |
| 4 | `0xc00000000` | `0x90400` | `0x400000000` | `0x800000000` |
| Other 14 | `0x800000000` | — | No write | `0x800000000` |

The host wrote bit 34 on ring 1 then ring 4. It reported
`attempted=0x12 cleared=0x12 failed=0`. Independent NCB reads
confirmed `0x800000000` on all 16 idle rings. PCI command remained
`0x0002`. The unchanged `mp` check then passed and session 3 ran.

The [one-shot guard](../../contrib/octep_tx2/tx2_empty.h) requires
each store within 60 seconds of the check. A new attempt requires a
new parked window. An ambiguous store or failed verification stops
the experiment. The ordinary ring checks still reject `DBELL_EMPTY`.
The [synthetic tests](../../tools/test-tx2-empty.c) cover all 65,535
nonzero ring masks, stale windows, partial failures and expiry.

### Session 3 routing on Port1

On 2026-12-23 the same `mp` module ran `.mp_check=1`, `.mp_multi=1`
and `.mp_go=3`. All eight measured ports were up. Only `oxp0` had
carrier, at 1000/full. The Linux peer had two independent network
namespaces, one per VLAN on its isolated Ethernet interface. Each
namespace had loopback and one 802.1Q interface, no forwarding, no
default route and only a host route to the other peer through FreeBSD.
Both VLANs inherited the one measured peer address. Pause peer egress
before parking and resume it only after phase 4.

| VLAN | FreeBSD parent | IPv4 prefix | IPv6 prefix |
|---|---|---|---|
| 101 | `oxp0` | `198.51.100.0/30` | `2001:db8:101::/64` |
| 102 | `oxp0` | `203.0.113.0/30` | `2001:db8:102::/64` |

Use the first host in each subnet on FreeBSD and the second in the
corresponding namespace. Flush peer neighbors before the gateway
tests. Use IPv4 DF with 1472 bytes or IPv6 with 1452 bytes per echo.
The transient live system had an unplugged management interface,
no default route, both forwarding switches off and PF disabled with
an empty ruleset. These conditions matter. Never replace a live
firewall policy to reproduce this test.

1. The gateways answered 6/6 in each of four cases with TTL or hop
   limit 64. No echo crossed between the VLANs. A ping deadline
   overrode the initial count on loss, so the four sends totaled
   185, 185, 185 and 186. The repeat below omitted the deadline.
2. Load the four rules below, enable PF, then enable both
   `net.inet.ip.forwarding` and `net.inet6.ip6.forwarding`.
   All four combinations of direction and address family returned
   48/48 with TTL or hop limit 63. TCP peers checked the payload
   and its reversed reply byte for byte, including 1 MiB from VID
   102 and 256 KiB from VID 101 in each family. UDP verified
   1472 bytes over IPv4 and 1452 bytes over IPv6 in both directions.
3. Append `block in quick on oxp0.101 inet proto icmp` and reload.
   From VID 101 IPv4 returned 0/6 and IPv6 returned 6/6. The block
   rule counted six packets and 9000 bytes. Remove that rule and
   reload. All four combinations returned 12/12. An extra byte above
   MTU with fragmentation disabled yielded no reply in either family
   from VID 101. This does not establish that the frames left the peer.
4. Disable both forwarding switches before restoring the original
   disabled, empty PF configuration. None of five echoes in each
   direction and family crossed. Pause the peer, remove the child
   addresses and VLANs, halt, confirm global idle/drop state, bring
   the eight interfaces down and park.

```pf
block all
pass on lo0 all no state
pass on oxp0.101 all no state
pass on oxp0.102 all no state
```

The final sample showed 192 scans, 3840 GETs, maximum 5214 µs,
11948 RX and 11196 TX on `oxp0`. The seven other interfaces each
recorded zero RX and TX. The driver counted 364 grants, 11667
returned slots, 11196 completions, no skipped, dropped, late or
rejected frames and `pkt=0x40e943`. All 16 rings stopped and both
directions were idle. Drain and sync completed with PCI command
`0x0002`. This verifies FreeBSD routing and stateless PF filtering
on one trunk. Separate physical links and OPNsense-generated rules
still need independent tests.

### Retaining the interfaces between windows

The [LAN companion](../../contrib/octep_tx2/octep_tx2_lan.c) now
provides an opt-in `.lan_keep` for one isolated peer. On 2026-12-23
the [guest tests](../../tools/tx2-ifnet-guest/README.md) verified
suspend and resume with the same FreeBSD interface indices,
generations, IPv4 addresses and VLAN children. The
[portable tests](../../tools/test-tx2-keep.c) exercised all 4096
port masks and simulated partial teardown. Neither test runs the
physical DMA path.

The final XGS 4500r1 test used a temporarily renamed `rk` build
alongside the pinned companions. Only the normal first credit test
ran. With `.rk_check=1`, `.rk_prove=1` and `.rk_go=1` the peer
received 32/32 full-MTU IPv4 DF echoes on Port1. OQ5 recorded
48 fetched, 32 completed, 32 cleaned and 32 returned. OQ14 recorded
16/1/1/0. Four scans used 52 GETs with a maximum of 3838 µs. The
driver counted 33 RX, 34 TX, 34 completions, one grant, no drops
and `pkt=0x40e965`. All 16 rings stopped and both directions were
idle. After independent target checks, address removal and admin
down, `.rk_park=1` reached phase 6 with `held=0`, `proven=1`,
drain and sync complete and PCI command `0x0002`. No `oxp`
interface remained. The review changes to check invalidation,
inventory preflight and fault reporting came after this run.

**Pending physical test.** Keep the original measured peer on the
starting jack. Require a proven credit return, at least two measured
jacks, no pending move and the same isolation and NCB checks as for
`.lan_multi`. Use the session numbers reported by this companion.

1. With peer egress paused, run a new `.lan_check` for the starting
   jack. Start `.lan_keep` with that jack in the background. Configure
   the intended interfaces and submit `.lan_go` for that session.
   Resume peer egress only in phase 4 after a fresh carrier report.
2. Record the interface indices, addresses, VLANs and counters.
   Pause peer egress, halt and verify idle, drain, sync and bus
   mastering off. Leave the configuration in place. Repeat the
   independent target checks before `.lan_park`. Require phase 6,
   the full reserved mask and no fault. Other companions must
   refuse the reserved PF.
3. Repeat step 1 with a fresh session number and no address or
   VLAN changes. Verify carrier, identity, per-session counter
   deltas and the routing tests above. A failed resume before
   hardware changes can leave the interfaces suspended. If held
   with no fault, repeat the stop checks and park that session.
4. To finish, pause peer egress, halt, check and park. Remove the
   VLAN children and addresses and bring all parents down. Submit
   `.lan_release` with the parked session number. The
   [release checks](../../contrib/octep_tx2/tx2_keep.h) inspect
   all remaining parents before detaching any of them. A partial
   release cannot resume traffic. Keep the peer silent throughout.
   Stop on a hardware error. The PF and its DMA arena remain pinned.

## Stop conditions

The claim consumes its opportunity before the store and blocks further
`.rescan` operations and PF detach. The lab PF refuses suspend. The
[companion](../../contrib/octep_tx2/tx2_companion.h) refuses unload after
an attempt. [`tx2_reply_once()`](../../contrib/octep_tx2/tx2_reply.h)
allows up to 40 polls roughly 100 ms apart. Only the outstanding request
can remain pending. A repeated offer, unexpected word, failed guard,
ambiguous write or timeout requires investigation. Never clear the
SDP packet statistic, replay a store or assume a host reboot reset the NPU.

The reply invalidates the prior snapshot. Only an acknowledged reply
allows the companion to refresh it. `.ready` describes the facility map.
Any unexpected mapping, descriptor, counter, reply or guard failure ends
the RPC sequence. Do not retry or unload. The pending-transaction check
cannot establish that every posted write has arrived. Keep all DMA pages
and mappings pinned even after bus mastering is off. No release after
device DMA has been validated.

Physical tests still need measured bindings on all four SFP+ ports,
2.5 and 10 Gbit/s links, repeatable setup of all copper ports on a
fresh target, simultaneous traffic and VLANs on two cabled jacks,
cross-port routing, isolation, OPNsense firewall enforcement, reboot persistence
and sustained traffic.
