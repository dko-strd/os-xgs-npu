# Single-tag Ethernet test in a disposable KVM guest

Use the [native guest setup](../native/README.md) with a fresh single-user
OPNsense 26.7 snapshot, no virtual NICs and no passthrough. Keep the whole
test tree available. The script reuses the native guest Makefile, checks the
kernel digest, CTF and imports, and builds a separate module. From the root
of the writable guest copy run

    SYSDIR="$DST/sys" sh contrib/octep_tx2/tests/vlan/tests.sh

Discard the guest after the run. Never force unload. The only Ethernet
parent is synthetic. The test uses FreeBSD vlan(4) children and exercises
the following paths.

* Submit an ARP request on VID 100 through the TX2 prefix parser and
  normal Ethernet input. Verify the stack reply, including the software
  tag, in the parent's FIFO. Send a 1514-byte mbuf through the child
  and check all 1518 bytes fit, excluding the FCS.
* Join an IPv6 multicast group on VID 100. Reject the same destination
  on VID 101 and the untagged parent, a mismatched IPv6 mapping, and
  the group after leaving it.
* Reject an unknown VID, a child with a changed MAC, and promiscuous
  mode. Discard queued output when the child goes down or is replaced
  with a new interface using the same VID. Require removal of both
  children before detaching the stopped parent.

The portable test in `tools/test-tx2-vlan.c` checks the TCI and inner
EtherType spaces, RX boundaries and the linear TX image. It has no
interface registry. The kernel checks the VID on the actual parent.

## Scope of the optional build

Define `TX2_VLAN` consistently for every translation unit in a clean,
separate native build. It changes FIFO frame and linear image sizes.
The parent advertises VLAN MTU only. FreeBSD inserts and removes one
802.1Q header in software. Keep MTU 1500 and the parent MAC on each child.

Use static 802.1Q children exclusively. FreeBSD 15.1's VLAN_DEVAT lookup
uses the parent and VID and does not expose the configured TPID. Exclude
802.1ad children and do not reconfigure interfaces while processing
packets. The deliberate invalidations above are serialized between test
steps. Untagged multicast RX is disabled on a trunk because the parent's
membership list combines child memberships. Test untagged IPv6 with
no children present.

The guest performs no device I/O. It cannot verify firmware acceptance
of 1518-byte frames, wire tags, port isolation or firewall enforcement.
