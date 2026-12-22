# TX2 Ethernet test in a disposable guest

Run only in an offline amd64 KVM guest booted into single-user mode from
the OPNsense 26.7 serial image. Use a disposable disk, `-nic none` and no
device passthrough. Keep all other network drivers unloaded. The KLD checks
the VM type, single-user boot flag, kernel version and interface inventory
before attaching. The test backend contains no PCI, MMIO or DMA code.

Follow the [lab build notes](../../../../docs/octeontx/tx2-lab.md) to
verify the source archive and extract the matching `sys` tree. Use a
fresh writable copy of the fork in the guest. From its root, with `DST`
set to that absolute extraction directory, run

    SYSDIR="$DST/sys" sh contrib/octep_tx2/tests/ifnet/tests.sh

The script builds and loads `tx2_guest.ko` locally. It uses synthetic MAC
addresses and the IPv4 documentation block TEST-NET-1. FreeBSD may log
the synthetic address at attach. The backend checks both ARP replies
from the real guest stack, including Ethernet padding. It checks rejection
of IPsec and checksum offload requests, VLANs, bridge injection and a
foreign source MAC. It also checks invalid bindings, multicast membership,
carrier changes, admin state and refusal to detach after simulated stop
and drain failures.
Successful unload must remove `oxp0`.

Discard the guest after the run. On failure keep the failing test step
and line number. Never force unload or install this module. Passing the
test establishes no physical port identity, DMA behavior or firewall policy.
