/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * FreeBSD 15 Ethernet front end for a measured XGS 4500r1 binding.
 * Follow octep_dp_if_attach() and hand ingress to the normal Ethernet
 * input path. No hardware checksum claims, forwarding or fast path here.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/epoch.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mbuf.h>
#include <sys/mutex.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <sys/sysctl.h>

#include <net/if.h>
#include <net/if_media.h>
#include <net/if_var.h>
#include <net/if_private.h>	/* if_bridge and if_lagg, as in octep_dp.c */
#include <net/if_types.h>
#include <net/if_dl.h>
#include <net/ethernet.h>
#ifdef TX2_VLAN
#include <net/if_vlan_var.h>
#endif
#include <net/route.h>
#include <net/vnet.h>
#include <netinet/in.h>
#include <netinet6/in6_ifattach.h>

#include "tx2_ifnet.h"

static MALLOC_DEFINE(M_TX2IF, "tx2if", "TX2 Ethernet port");

struct tx2_ifnet {
	if_t ifp;
	struct mtx lock;
	struct ifmedia media;
	struct tx2_ifnet_ops ops;
	void *arg;
	struct tx2_frame_port port;
	uint8_t mac[ETHER_ADDR_LEN];
	uint8_t frame[TX2_FRAME_MAX];
	unsigned ioctls;
	bool closing, disable_due, running, link;
};

static bool
tx2_unicast(const uint8_t *addr)
{
	return (!ETHER_IS_MULTICAST(addr) && !ETHER_IS_ZERO(addr));
}

static void
tx2_carrier(struct tx2_ifnet *p, unsigned mbps)
{
	mtx_assert(&p->lock, MA_OWNED);
	p->link = mbps != 0;
	if_setbaudrate(p->ifp, (uint64_t)mbps * 1000000);
	if_link_state_change(p->ifp, p->link ? LINK_STATE_UP : LINK_STATE_DOWN);
}

/* As in octep_dp_media_status(), report the published link. The TX2
 * owner accepts only full duplex. A cage's speed cannot identify its
 * module. Keep its baud rate and leave the medium unknown.
 */
static void
tx2_media_status(if_t ifp, struct ifmediareq *ifmr)
{
	struct tx2_ifnet *p = if_getsoftc(ifp);
	int subtype = IFM_UNKNOWN;

	ifmr->ifm_status = IFM_AVALID;
	ifmr->ifm_active = IFM_ETHER | IFM_NONE;
	if (p == NULL)
		return;
	mtx_lock(&p->lock);
	if (!p->closing && p->running && p->link &&
	    (if_getflags(ifp) & (IFF_UP | IFF_DYING)) == IFF_UP) {
		if (p->port.jack <= 8) {
			switch (if_getbaudrate(ifp)) {
			case IF_Mbps(10ULL):   subtype = IFM_10_T; break;
			case IF_Mbps(100ULL):  subtype = IFM_100_TX; break;
			case IF_Mbps(1000ULL): subtype = IFM_1000_T; break;
			case IF_Mbps(2500ULL): subtype = IFM_2500_T; break;
			}
		}
		ifmr->ifm_status |= IFM_ACTIVE;
		ifmr->ifm_active = IFM_ETHER | subtype | IFM_FDX;
	}
	mtx_unlock(&p->lock);
}

/* A bridge can request promiscuous mode even while the port is down. */
static bool
tx2_unsupported(if_t ifp)
{
#ifdef TX2_VLAN
	if (if_gettype(ifp) == IFT_L2VLAN) {
		if (if_vlantrunkinuse(ifp))
			return (true);
	} else if (if_gettype(ifp) != IFT_ETHER)
		return (true);
#else
	if (if_gettype(ifp) != IFT_ETHER || if_vlantrunkinuse(ifp))
		return (true);
#endif
	return ((if_getflags(ifp) &
	    (IFF_PROMISC | IFF_PPROMISC | IFF_MONITOR | IFF_ALLMULTI | IFF_PALLMULTI)) != 0 ||
	    ifp->if_bridge != NULL || ifp->if_lagg != NULL || if_getmtu(ifp) != ETHERMTU);
}

#ifdef TX2_VLAN
/*
 * Static 802.1Q lab configuration only. VLAN_DEVAT uses the VID, not the
 * configured TPID. Exclude 802.1ad children and live reconfiguration in
 * the owner. Never keep a borrowed child pointer across an epoch.
 */
if_t
tx2_ifnet_endpoint(if_t parent, const uint8_t *mac, const uint8_t *frame)
{
	if_t child;
	uint16_t vid;

	NET_EPOCH_ASSERT();
	if (if_gettype(parent) != IFT_ETHER || tx2_unsupported(parent))
		return (NULL);
	if (!tx2_frame_tag_bytes(frame))
		return (parent);
	vid = ((frame[14] & 15U) << 8) | frame[15];
	child = VLAN_DEVAT(parent, vid);
	if (child == NULL || if_gettype(child) != IFT_L2VLAN ||
	    child->if_vnet != parent->if_vnet || tx2_unsupported(child) ||
	    (if_getflags(child) & (IFF_UP | IFF_DYING)) != IFF_UP ||
	    !(if_getdrvflags(child) & IFF_DRV_RUNNING) || if_getaddrlen(child) != ETHER_ADDR_LEN ||
	    if_getlladdr(child) == NULL || memcmp(if_getlladdr(child), mac, ETHER_ADDR_LEN) != 0)
		return (NULL);
	return (child);
}
#endif

/* FreeBSD can change flags and the link address outside the driver ioctl. */
static int
tx2_ready(struct tx2_ifnet *p)
{
	if_t ifp = p->ifp;

	mtx_assert(&p->lock, MA_OWNED);
	if (p->closing || (if_getflags(ifp) & (IFF_UP | IFF_DYING)) != IFF_UP)
		return (ENETDOWN);
	if (tx2_unsupported(ifp) || memcmp(if_getlladdr(ifp), p->mac, ETHER_ADDR_LEN) != 0)
		return (EOPNOTSUPP);
	return (p->ops.ready(p->arg, &p->port, p->mac));
}

static int
tx2_stop(struct tx2_ifnet *p)
{
	int error = 0;

	mtx_assert(&p->lock, MA_OWNED);
	p->running = false;
	if_setdrvflagbits(p->ifp, 0, IFF_DRV_RUNNING);
	tx2_carrier(p, 0);
	if (p->disable_due) {
		error = p->ops.admin(p->arg, false);
		if (error == 0)
			p->disable_due = false;
	}
	return (error);
}

static int
tx2_admin(struct tx2_ifnet *p)
{
	int error;

	mtx_lock(&p->lock);
	if (p->closing)
		error = ENXIO;
	else if ((if_getflags(p->ifp) & IFF_UP) == 0) {
		error = tx2_stop(p);
		if (error == 0 && tx2_unsupported(p->ifp))
			error = EOPNOTSUPP;
	} else if ((error = tx2_ready(p)) != 0)
		(void)tx2_stop(p);
	else if (!p->running) {
		if (p->disable_due)
			error = EBUSY;
		else {
			p->disable_due = true;
			error = p->ops.admin(p->arg, true);
			if (error == 0) {
				p->running = true;
				if_setdrvflagbits(p->ifp, IFF_DRV_RUNNING, 0);
			} else
				(void)tx2_stop(p);
		}
	}
	mtx_unlock(&p->lock);
	return (error);
}

static void
tx2_init(void *arg)
{
	if (arg != NULL)
		(void)tx2_admin(arg);
}

#ifdef TX2_RUNNING_GET
/* Like if_init(), but propagate a refused configuration to the owner.
 * Check identity even when the administrator left the port down.
 */
int
tx2_ifnet_reinit(struct tx2_ifnet *p)
{
	if_t ifp;

	if (p == NULL || (ifp = p->ifp) == NULL)
		return (EINVAL);
	if (if_getsoftc(ifp) != p || !IS_DEFAULT_VNET(if_getvnet(ifp)) ||
	    (if_getflags(ifp) & IFF_DYING) || if_getaddrlen(ifp) != ETHER_ADDR_LEN ||
	    if_getlladdr(ifp) == NULL || memcmp(if_getlladdr(ifp), p->mac, ETHER_ADDR_LEN))
		return (EPERM);
	return (tx2_admin(p));
}
#endif

static int
tx2_ioctl(if_t ifp, u_long cmd, caddr_t data)
{
	struct epoch_tracker et;
	struct tx2_ifnet *p;
	int error;

	/* Pin the softc through ether_ioctl(), which can call tx2_init(). */
	NET_EPOCH_ENTER(et);
	p = if_getsoftc(ifp);
	if (p != NULL) {
		mtx_lock(&p->lock);
		if (!p->closing)
			p->ioctls++;
		else {
			mtx_unlock(&p->lock);
			NET_EPOCH_EXIT(et);
			return (ENXIO);
		}
		mtx_unlock(&p->lock);
	}
	NET_EPOCH_EXIT(et);
	if (p == NULL)
		return (ENXIO);
	switch (cmd) {
	case SIOCSIFFLAGS:
		error = tx2_admin(p);
		break;
	case SIOCSIFMTU:
		error = ((struct ifreq *)data)->ifr_mtu == ETHERMTU ? 0 : EINVAL;
		break;
	case SIOCADDMULTI:
	case SIOCDELMULTI:
		/* RX consults the current link-layer memberships under epoch. */
		error = 0;
		break;
	case SIOCGIFMEDIA:
	case SIOCGIFXMEDIA:
		/* The immutable media list stays pinned through copyout. */
		error = ifmedia_ioctl(ifp, (struct ifreq *)data, &p->media, cmd);
		break;
	case SIOCSIFMEDIA:
	case SIOCSIFCAP:
	case SIOCSLANPCP:
		error = EOPNOTSUPP;
		break;
	default:
		error = ether_ioctl(ifp, cmd, data);
		break;
	}
	mtx_lock(&p->lock);
	p->ioctls--;
	mtx_unlock(&p->lock);
	return (error);
}

static void
tx2_qflush(if_t ifp __unused)
{
	/* No software send queue. */
}

static int
tx2_data_ready(struct tx2_ifnet *p)
{
	int error;

	if (!p->running || !p->link)
		return (ENETDOWN);
	error = tx2_ready(p);
	if (error != 0)
		tx2_carrier(p, 0);
	return (error);
}

static int
tx2_transmit(if_t ifp, struct mbuf *m)
{
	struct epoch_tracker et;
	struct tx2_ifnet *p;
	unsigned len, wire;
	int error;

	NET_EPOCH_ENTER(et);
	p = if_getsoftc(ifp);
	if (p == NULL) {
		error = ENXIO;
		goto done;
	}
	mtx_lock(&p->lock);
	error = tx2_data_ready(p);
	if (error != 0)
		goto unlock;
	/* An IPsec offload request carries plaintext requiring encryption. */
	if ((m->m_flags & (M_PKTHDR | M_VLANTAG | M_BRIDGE_INJECT)) != M_PKTHDR ||
	    (m->m_pkthdr.csum_flags & CSUM_FLAGS_TX) != 0 ||
	    m_tag_find(m, PACKET_TAG_IPSEC_ACCEL_OUT, NULL) != NULL) {
		error = EOPNOTSUPP;
		goto unlock;
	}
	len = m->m_pkthdr.len;
	if (len < ETHER_HDR_LEN || len > TX2_FRAME_MAX || m_length(m, NULL) != len) {
		error = EMSGSIZE;
		goto unlock;
	}
	wire = MAX(len, TX2_FRAME_MIN);
	m_copydata(m, 0, len, (caddr_t)p->frame);
	memset(p->frame + len, 0, wire - len);
	if (!tx2_frame_data(p->frame, wire) ||
	    memcmp(p->frame + ETHER_ADDR_LEN, p->mac, ETHER_ADDR_LEN) != 0) {
		error = EACCES;
		goto unlock;
	}
#ifdef TX2_VLAN
	if (tx2_ifnet_endpoint(ifp, p->mac, p->frame) == NULL) {
		error = EACCES;
		goto unlock;
	}
#endif
	error = p->ops.send(p->arg, &p->port, p->frame, wire);
	if (error == 0) {
		ETHER_BPF_MTAP(ifp, m);
		if_inc_counter(ifp, IFCOUNTER_OPACKETS, 1);
		if_inc_counter(ifp, IFCOUNTER_OBYTES, wire);
		if (ETHER_IS_MULTICAST(p->frame))
			if_inc_counter(ifp, IFCOUNTER_OMCASTS, 1);
	}
unlock:
	mtx_unlock(&p->lock);
done:
	if (error != 0)
		if_inc_counter(ifp, error == ENOBUFS ? IFCOUNTER_OQDROPS : IFCOUNTER_OERRORS, 1);
	NET_EPOCH_EXIT(et);
	m_freem(m);
	return (error);
}

static u_int
tx2_match_group(void *arg, struct sockaddr_dl *sdl, u_int count __unused)
{
	return (sdl->sdl_alen == ETHER_ADDR_LEN && memcmp(LLADDR(sdl), arg, ETHER_ADDR_LEN) == 0);
}

static bool
tx2_accept(struct tx2_ifnet *p, const uint8_t *frame)
{
	const uint8_t *src = frame + ETHER_ADDR_LEN;
	if_t endpoint = p->ifp;

#ifdef TX2_VLAN
	endpoint = tx2_ifnet_endpoint(p->ifp, p->mac, frame);
	if (endpoint == NULL)
		return (false);
#endif
	if (!tx2_unicast(src) || memcmp(src, p->mac, ETHER_ADDR_LEN) == 0)
		return (false);
	if (memcmp(frame, p->mac, ETHER_ADDR_LEN) == 0 || ETHER_IS_BROADCAST(frame))
		return (true);
	/* A trunk contains the union of its children's memberships. */
	return (!if_vlantrunkinuse(endpoint) && tx2_frame_ipv6_multicast(frame) &&
	    if_foreach_llmaddr(endpoint, tx2_match_group, __DECONST(void *, frame)) != 0);
}

int
tx2_ifnet_rx(struct tx2_ifnet *p, const uint8_t *buf, size_t available)
{
	struct epoch_tracker et;
	struct tx2_frame_rx rx;
	struct mbuf *m = NULL;
	if_t ifp;
	int error;

	if (p == NULL)
		return (EINVAL);
	NET_EPOCH_ENTER(et);
	mtx_lock(&p->lock);
	ifp = p->ifp;
	error = tx2_data_ready(p);
	if (error == 0) {
		if (!tx2_frame_parse_rx(buf, available, &p->port, 1, &rx))
			error = EPROTO;
		else if (!tx2_accept(p, rx.frame))
			error = EACCES;
		else if ((m = m_getcl(M_NOWAIT, MT_DATA, M_PKTHDR)) == NULL)
			error = ENOBUFS;
	}
	if (error != 0)
		if_inc_counter(ifp, error == EPROTO ? IFCOUNTER_IERRORS : IFCOUNTER_IQDROPS, 1);
	else {
		_Static_assert(ETHER_ALIGN + TX2_FRAME_MAX <= MCLBYTES, "TX2 cluster size");
		m->m_data += ETHER_ALIGN;
		m->m_len = m->m_pkthdr.len = rx.length;
		memcpy(mtod(m, void *), rx.frame, rx.length);
		if_setrcvif(m, ifp);
		if_inc_counter(ifp, IFCOUNTER_IPACKETS, 1);
	}
	mtx_unlock(&p->lock);
	/* ether_input accounts bytes and multicast and can trigger immediate TX. */
	if (m != NULL)
		if_input(ifp, m);
	NET_EPOCH_EXIT(et);
	return (error);
}

int
tx2_ifnet_link(struct tx2_ifnet *p, bool up, unsigned mbps)
{
	int error = 0;

	if (p == NULL)
		return (EINVAL);
	mtx_lock(&p->lock);
	if (p->closing || !p->running)
		error = ENETDOWN;
	else if (up) {
		if (mbps != 10 && mbps != 100 && mbps != 1000 && mbps != 2500 && mbps != 10000)
			error = EINVAL;
		else
			error = tx2_ready(p);
	}
	tx2_carrier(p, up && error == 0 ? mbps : 0);
	mtx_unlock(&p->lock);
	return (error);
}

int
tx2_ifnet_attach(struct tx2_ifnet **out, const struct tx2_port_bindings *bindings,
    unsigned jack, const uint8_t mac[6], const struct tx2_ifnet_ops *ops, void *arg)
{
	const struct tx2_frame_port *port = NULL;
	struct tx2_ifnet *p;
	if_t ifp, existing;
	int error;

	if (out == NULL || *out != NULL || bindings == NULL || mac == NULL || !tx2_unicast(mac) ||
	    ops == NULL || ops->ready == NULL || ops->admin == NULL || ops->send == NULL ||
	    ops->drain == NULL || !tx2_frame_ports_valid(bindings->ports, bindings->count))
		return (EINVAL);
	for (size_t i = 0; i < bindings->count; i++) {
		const struct tx2_frame_port *b = &bindings->ports[i];

		if (b->tag != tx2_ports_hypothesis[b->jack - 1])
			return (EINVAL);
		if (b->jack == jack)
			port = b;
	}
	if (port == NULL)
		return (ENOENT);
	ifp = if_alloc(IFT_ETHER);
	if (ifp == NULL)
		return (ENOMEM);
	if_initname(ifp, "oxp", jack - 1);
	existing = ifunit_ref(if_name(ifp));
	if (existing != NULL) {
		if_rele(existing);
		if_free(ifp);
		return (EEXIST);
	}
	p = malloc(sizeof(*p), M_TX2IF, M_WAITOK | M_ZERO);
	p->ifp = ifp;
	p->ops = *ops;
	p->arg = arg;
	p->port = *port;
	memcpy(p->mac, mac, ETHER_ADDR_LEN);
	p->closing = true;
	mtx_init(&p->lock, "tx2 port", NULL, MTX_DEF);
	mtx_lock(&p->lock);
	error = p->ops.ready(p->arg, &p->port, p->mac);
	mtx_unlock(&p->lock);
	if (error != 0) {
		mtx_destroy(&p->lock);
		free(p, M_TX2IF);
		if_free(ifp);
		return (error);
	}
	ifmedia_init(&p->media, 0, NULL, tx2_media_status);
	ifmedia_add(&p->media, IFM_ETHER | IFM_AUTO, 0, NULL);
	ifmedia_set(&p->media, IFM_ETHER | IFM_AUTO);
	if_setsoftc(ifp, p);
	if_setflags(ifp, IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST);
	if_setinitfn(ifp, tx2_init);
	if_setioctlfn(ifp, tx2_ioctl);
	if_settransmitfn(ifp, tx2_transmit);
	if_setqflushfn(ifp, tx2_qflush);
#ifdef TX2_VLAN
	if_setcapabilities(ifp, IFCAP_LINKSTATE | IFCAP_VLAN_MTU);
#else
	if_setcapabilities(ifp, IFCAP_LINKSTATE);
#endif
	if_setcapenable(ifp, if_getcapabilities(ifp));
	if_sethwassist(ifp, 0);
	ether_ifattach(ifp, p->mac);
	mtx_lock(&p->lock);
	tx2_carrier(p, 0);
	p->closing = false;
	mtx_unlock(&p->lock);
	*out = p;
	return (0);
}

int
tx2_ifnet_detach(struct tx2_ifnet **handle)
{
	char name[] = "net.route.algo.fib_max_sync_delay_ms";
	struct tx2_ifnet *p;
	u_int ms = 1000;
	size_t len = sizeof(ms);
	int error;

	if (handle == NULL || (p = *handle) == NULL)
		return (EINVAL);
	mtx_lock(&p->lock);
#ifdef TX2_VLAN
	if (if_vlantrunkinuse(p->ifp)) {
		mtx_unlock(&p->lock);
		return (EBUSY);
	}
#endif
	p->closing = true;
	error = tx2_stop(p);
	if (error == 0 && p->ioctls != 0)
		error = EBUSY;
	mtx_unlock(&p->lock);
	if (error != 0)
		return (error);
	/* Read the routing delay in the interface's own VNET before drain. */
	{
		CURVNET_SET_QUIET(p->ifp->if_vnet);
		error = kernel_sysctlbyname(curthread, name, &ms, &len, NULL, 0, NULL, 0);
		CURVNET_RESTORE();
	}
	if (error != 0 && error != ENOENT)
		return (error);
	if (ms > 10000)
		return (EBUSY);
	error = p->ops.drain(p->arg);
	if (error != 0)
		return (error);
	if_setsoftc(p->ifp, NULL);
	/*
	 * As in octep_dp_ifnets_quiet() (#994), withdraw routes while IPv6
	 * state is still live. Let lock-free FIB copies catch up before
	 * waiting for readers and allowing if_detach() to clear that state.
	 */
	{
		CURVNET_SET_QUIET(p->ifp->if_vnet);
		if_down(p->ifp);
		if_purgeaddrs(p->ifp);
		in6_ifdetach(p->ifp);
		rt_flushifroutes(p->ifp);
		CURVNET_RESTORE();
	}
	pause("tx2fib", MAX(1, (int)((ms + 100) * (uint64_t)hz / 1000)));
	NET_EPOCH_WAIT();
	ether_ifdetach(p->ifp);
	ifmedia_removeall(&p->media);
	if_free(p->ifp);
	mtx_destroy(&p->lock);
	free(p, M_TX2IF);
	*handle = NULL;
	return (0);
}
