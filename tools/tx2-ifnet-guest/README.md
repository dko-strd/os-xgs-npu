# Two synthetic TX2 interfaces in a FreeBSD guest

Use a fresh OPNsense 26.7 amd64 snapshot in KVM with `-nic none`, no
device passthrough and a single-user boot. Follow the [lab build
procedure](../../docs/octeontx/tx2-lab.md) to verify and extract the
matching kernel sources offline. Set `DST` to the absolute path of the
source tree ending in `-12334a596709`. From the root of a disposable,
writable copy of the fork run

    SYSDIR="$DST/sys" sh tools/tx2-ifnet-guest/tests.sh

The script checks the lab kernel version, digest, source directory,
CTF and imports. It builds `tx2_guest_pair.ko` from the test, the native
FIFO and the Ethernet front end with `TX2_RUNNING_GET` and `TX2_VLAN`.
The module refuses to attach outside a single-user KVM guest on the
matching kernel, with any existing Ethernet interface, or with another
non-loopback interface up. FreeBSD may print synthetic MACs at attach.

Two simulated measurement records authorize distinct test interfaces.
The guest immediately stops `oxp1` and enables only `oxp0` for up to
60 seconds per window. Each numbered phase checks the following behavior.

1. With both interfaces requested up, only the first can accept a fresh
   carrier report. A real mbuf remains queued there for the next step.
2. Admin-down discards that frame and changes the admin generation.
   Release preflight refuses a still-enabled parent. Suspend it without
   VLAN children and verify that preflight succeeds and resume still works.
3. Admin-up rejects a stale report, accepts a current one and handles
   carrier loss and recovery within the same generation.
4. An ARP request on VLAN 100 elicits a tagged reply from the FreeBSD
   stack. A foreign jack tag and an unknown VID are rejected. Suspend
   with a queued marker and verify that the FIFO empties, carrier
   falls and the driver stops while the parent remains administratively up.
   The suspended interface rejects ordinary enable, traffic and detach.
5. Bring the parent down and change its MAC. A resume with the original
   binding must fail and leave the interface suspended.
6. Restore the MAC. The VLAN child must block release even with its
   parent down. Check that the wrong jack, wrong MAC and an expired
   deadline are refused. Resume with the parent administratively down.
   Counters, interface indices and index generations must survive the
   pause on the same parent and VLAN child. The shell checks both static
   IPv4 addresses before and after the pause.
7. Bring the first parent up. Repeat suspend and resume with the parent
   administratively up. Require a new carrier report before traffic.
   Repeat the VLAN ARP exchange and check that no queued marker crossed
   the pause. Stop the parent permanently. Its child prevents detach.
8. After removing the child, another admin-up leaves the stopped parent
   unable to exchange frames. Neither suspend nor resume can reopen it.
9. Check both stopped parents for release, detach the second port and
   repeat the check on the remaining parent before detaching it. Unload
   the test module and check that all test interfaces are gone.

Steps 1 through 8 exercise the stopped second port before and after the
first port's checks. The module checks driver flags, carrier, counters,
RX, TX and FIFO access independently of the administrative `IFF_UP` bit.
On failure discard the guest. The module can remain pinned to protect
live callbacks after a partial attach.

## Two active ports

Both nine-step runs passed on 2026-12-23 on the same isolated 26.7 guest
at kernel revision `12334a596709`. Use a fresh guest or run this test
after a successful unload of the default test.

    SYSDIR="$DST/sys" sh tools/tx2-ifnet-guest/tests.sh dual

This rebuilds the same guest module with `TX2_GUEST_DUAL`. Both parents
receive separate 60-second deadlines. The first three steps exercise
independent queues with synthetic 1000 and 2500 Mbit/s carriers. Loss
of carrier on `oxp1` must preserve the frame waiting on `oxp0`. Taking
`oxp0` administratively down must preserve the queued frame, carrier
and admin generation on `oxp1`. An old link report must fail on restart.

Step 4 configures VID 100 on both parents with separate TEST-NET-1 /30
subnets. The test injects both ARP requests before collecting either
FreeBSD reply. It checks the jack, tag, VLAN and both Ethernet and ARP
addresses. Each port must reject the other port's tag, unicast destination
and transmit source. The second reply must remain available after the
first port suspends. Step 6 resumes the second parent with `IFF_UP` still
set while the first remains down. Step 7 repeats the independent replies,
including the second reply after the first port stops. It also checks
terminal stop directly from suspend on the second port. Both parents
must refuse detach while their VLAN children exist.

Both runs use synthetic input. They exercise the FreeBSD Ethernet front
end and native backend without physical ports, firmware, DMA or firewall
rules.
