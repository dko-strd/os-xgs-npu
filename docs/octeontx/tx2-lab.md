<!-- reviewed: 2026-12-21 -->
# XGS 4500r1 lab run through the SDP acknowledgement

On 2026-12-21 the XGS 4500r1, board revision 06, acknowledged a FreeBSD
host request for 16 VF0 rings and 16 additional VFs with one ring each.
The NPU subsequently exposed the negotiated counts and a NetAgent cookie.
The host PF stayed at zero enabled VFs out of 128, with bus mastering off.
No host DMA, queue start, packet transfer or firewall test took place.
See the [TX2 family notes](../families/octeon-tx2.md) for the earlier
observations and the origin of the register definitions.

**Keep every front port disconnected.** The reply can start services on
the NPU even while the host queues are stopped. This record covers one
isolated run. Each hardware action needs its own review and approval.
The commands below stop at offline tests, boot settings and inspection.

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

Start at the repository root with only the recorded source archive there
and a fresh extraction directory. The [source helper](../../contrib/npuep/fetch-sources.sh)
reuses an existing `sys` directory without checking its contents.

    set -eu
    sha256 -c 19d3ada82cc0088c71e0dd5a55477e465ecd01396f9122d361b67cc889626626 src-12334a596709.tar.gz
    DST="$PWD/src-26.7-12334a596709"
    test ! -e "$DST"
    NONET=1 SRCPOOL="$PWD" DST="$DST" sh contrib/npuep/fetch-sources.sh
    for name in sdp offer reply; do
        cc -std=c11 -O2 -Wall -Wextra -Werror "tools/test-tx2-$name.c" -o "test-$name"
        "./test-$name"
    done
    SYSDIR="$DST/sys" sh contrib/octep_tx2/build.sh offer
    SYSDIR="$DST/sys" sh contrib/octep_tx2/build.sh reply
    cd contrib/octep_tx2
    nm -D /boot/kernel/kernel > exports
    for m in octep_tx2_offer.ko octep_tx2_reply.ko; do
        uname -v | cmp - "$m.kernel"
        readelf -S "$m" | grep '\.SUNW_ctf'
        nm -u "$m" > imports
        awk 'NR == FNR { if (NF == 3) exports[$3] = 1; next }
            $1 == "U" && !($2 in exports) { print "missing", $2; exit 1 }' exports imports
        sha256 "$m" "$m.kernel"
    done

The C tests use simulated samples. [build.sh](../../contrib/octep_tx2/build.sh)
pins the lab kernel, checks the headers and rejects unresolved internal
symbols. The guest checks above also found CTF and resolved strong
imports against kernel exports. In a guest without a matching PF the
offer driver loaded and unloaded, and the reply module alone refused to
load. Neither check exercises device access.

Build both modules together from one revision. They share the private
[PF layout](../../contrib/octep_tx2/tx2_pf.h), including its lock and BAR
mappings. Keep the revision, digests and `.ko.kernel` stamps with the
build off the appliance. Compare every transferred file to that build
and every stamp to the running host's `uname -v` before use.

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

## What guarded this run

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

## Two separately reviewed stores and the observed result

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

## Stop conditions

The claim consumes its opportunity before the store and blocks further
`.rescan` operations and PF detach. The lab PF refuses suspend. The
[companion](../../contrib/octep_tx2/tx2_companion.h) refuses unload after
an attempt. [`tx2_reply_once()`](../../contrib/octep_tx2/tx2_reply.h)
allows up to 40 polls roughly 100 ms apart. Only the outstanding request
can remain pending. A repeated offer, unexpected word, failed guard,
ambiguous write or timeout requires investigation. Never clear the
counter, replay a store or assume a host reboot reset the NPU.

The reply invalidates the prior snapshot. Only an acknowledged reply
allows the companion to refresh it. `.ready` describes the facility map.
Queue ownership, link state, traffic isolation and a safe release of the
claimed ring remain outside this experiment.
