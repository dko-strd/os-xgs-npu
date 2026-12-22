# Port1 ARP backend in a disposable KVM guest

Use the OPNsense 26.7 serial amd64 image in a fresh KVM snapshot with
two vCPUs, 3 GiB RAM, `-nic none`, no passthrough and single-user boot.
Use a writable copy of the fork and the matching source tree from the
[lab build notes](../../../../docs/octeontx/tx2-lab.md). From the root
of the copy, with `DST` set to the absolute source directory, run

    SYSDIR="$DST/sys" sh contrib/octep_tx2/tests/backend/tests.sh reply

Discard that VM. In a **fresh** guest run

    SYSDIR="$DST/sys" sh contrib/octep_tx2/tests/backend/tests.sh abort

The script checks the kernel version, digest, symbols and module CTF.
The KLD requires an isolated KVM guest with no Ethernet controller.
Three simulated ingress observations establish the test binding. The
shell then configures the synthetic interface with `192.0.2.1/30` while
the simulated owner holds its own lock. The peer uses `192.0.2.2`.
FreeBSD may print the synthetic Ethernet address locally at attach.

The reply case checks delivery to the real Ethernet input path and
compares the stack's ARP reply including all 18 zero padding bytes.
It then submits the frame to the in-memory duplex validator. The abort
case stops after carrier comes up, before delivering any request.
Both cases require carrier down, zero baud rate, RUNNING cleared and
a refused second enable. The shell can request UP but the pinned backend
cannot restart. Discard the VM even on failure. Never force unload.

The module accesses no hardware and performs no DMA. The test verifies
FreeBSD stack integration only. It establishes no physical port identity,
wire delivery, firewall policy or hardware shutdown behavior.
