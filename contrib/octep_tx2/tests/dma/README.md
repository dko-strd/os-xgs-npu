# TX2 busdma test in a disposable KVM guest

Use a fresh offline amd64 guest with the OPNsense 26.7 serial image as a
snapshot, 4 GiB of RAM and two vCPUs. The test needs one unbound QEMU
`pci-testdev` (1b36:0005), an emulated AMD IOMMU with interrupt remapping
and no network controller. Exclude passthrough, hotplug and other drivers
for the test device. The tested QEMU options were

    -accel kvm -cpu host -machine q35,kernel-irqchip=split -m 4096 -smp 2 \
    -device amd-iommu,intremap=on -device pci-testdev -nic none \
    -display none -serial stdio -monitor none -no-reboot

At the loader prompt **in this guest only**, use

    set hw.amdiommu.enable=1
    set hw.iommu.dma=1
    set hw.pci.honor_msi_blacklist=0
    boot -sv

Follow the [lab build notes](../../../../docs/octeontx/tx2-lab.md) to
verify and extract the matching source archive. In the single-user shell,
use a writable copy of the fork and set `DST` to the absolute extraction
path ending in `-12334a596709`. From the repository root run once

    SYSDIR="$DST/sys" sh contrib/octep_tx2/tests/dma/tests.sh

The script checks the kernel digest and version, remapping, CTF and
imports before loading `tx2_guest_dma.ko`. The module requires bus
mastering to remain disabled. It creates private host mappings for one RPC
page, then grows the same allocation to 35 regions and 33,058 pages.
It checks all 65,536 output queue descriptors and verifies rejection of
incorrect TX permissions and an incorrect RPC address by changing only
private expectations. It restores both and revalidates the mappings.

No address is published to a device. Only these private buffers may be
freed here. The immediate empty-domain check must return `EBUSY` in this
guest profile. The fresh-domain check must reject the transfer history
with `ENXIO`. Neither check attempts another mapping. The two intentional
mismatches and the used context produce expected DMA guard diagnostics.
Require the final message after successful module unload

    Guest AMD translation, buffer and used-domain rejection checks passed

For an independent negative test, add a second `-device pci-testdev` in
a fresh guest. This time the script must fail at `kldload`. Expect
`MOD_LOAD` error 6 (`ENXIO`) for `tx2_guest_dma` in `dmesg` and no
such module in `kldstat -m tx2_guest_dma`. The identity check runs before
the first mapping.

Discard the guest after every run. If a device check changes with buffers
held, the test fails and keeps the module resident. Never force unload or
retry in that guest. This test exercises host allocation and translation.
It performs no BAR access, queue activation or device DMA and establishes
no safe release procedure after device access.
