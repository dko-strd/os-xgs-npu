# Multi-frame Ethernet test in a disposable KVM guest

Boot an offline snapshot of the OPNsense 26.7 amd64 serial image in
single-user mode. Use KVM, two virtual CPUs, 3 GiB RAM, `-nic none` and
no device passthrough. Follow the [lab build notes](../../../../docs/octeontx/tx2-lab.md)
to verify and extract the matching kernel sources. Use a fresh writable
copy of the fork. Set `DST` to the absolute source directory. At the root
of the copy run

    SYSDIR="$DST/sys" sh contrib/octep_tx2/tests/native/tests.sh

The script checks the kernel version and digest, imports and CTF.
The module requires the lab kernel, KVM, single-user boot and no other
Ethernet interfaces. All hardware identities and packets in this test
are synthetic. FreeBSD may print the synthetic MACs at attach.

* Two independent interfaces use the same production frame codec and
  FreeBSD Ethernet front end. The test rejects duplicate names and MACs,
  a mismatched tag and traffic without a fresh link report.
* On the second port, submit real mbufs, verify FIFO order and wrap,
  fill all 32 entries and check that overflow rejects the new frame.
  Both admin-down and carrier loss must discard queued traffic.
* On the first port, inject fixed ARP, ICMP, TCP, UDP, IPv6 neighbor
  solicitation and ICMPv6 requests from a simulated peer. Check the
  actual FreeBSD responses in the FIFO. The TCP SYN expects RST+ACK and
  the UDP datagram expects ICMP port unreachable from closed ports.
  These checks do not establish TCP sessions or UDP application delivery.
* Stop both ports and verify the stopped backend refuses reactivation.
  Exercise a renamed, closed instance with a fresh attachment, expire
  the new window, detach the interfaces, reattach and unload.

Discard the VM even on failure. Never force unload. The real one-shot ARP
backend is permanently pinned. This test uses a stopped native instance
to model name reuse and never transfers ownership of an old softc.
The guest exercises no MMIO or DMA and provides no evidence about physical
jacks, wire traffic, firewall policy, forwarding or offload.
