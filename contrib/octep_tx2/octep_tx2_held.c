/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Diagnose an unacknowledged Port1 MTU response on the live mailbox.
 * Read the known command and two output words twice. No receipt or retry.
 */
#include "tx2_transport.h"
#include "tx2_link_state.h"
#include "tx2_mailbox.h"
#include <sys/sbuf.h>

struct tx2_held_record {
	uint32_t turn, request, status, reply;
	uint32_t command[8], response[2];
};

static struct tx2_held_record held;
static bool stable, passive;

static int
tx2_held_read(struct tx2_softc *sc, struct tx2_held_record *r)
{
	if (tx2_mb_check(sc) ||
	    tx2_mb_read(sc, TX2_MB_TURN, &r->turn) ||
	    tx2_mb_read(sc, TX2_MB_REQ_LEN, &r->request) ||
	    tx2_mb_read(sc, TX2_MB_STATUS, &r->status) ||
	    tx2_mb_read(sc, TX2_MB_REPLY_LEN, &r->reply))
		return (EIO);
	for (unsigned i = 0; i < nitems(r->command); i++)
		if (tx2_mb_read(sc, TX2_MB_BODY + 4 * i, &r->command[i]))
			return (EIO);
	for (unsigned i = 0; i < nitems(r->response); i++)
		if (tx2_mb_read(sc, TX2_GET_REPLY + 4 * i, &r->response[i]))
			return (EIO);
	return (tx2_mb_check(sc));
}

static int
tx2_held_step(SYSCTL_HANDLER_ARGS)
{
	struct tx2_held_record next;
	const struct tx2_link_state *s;
	struct tx2_softc *sc = arg1;
	int error, value = 0;

	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (value != 1)
		return (EINVAL);
	sx_xlock(&sc->lock);
	s = sc->lab.link;
	stable = false;
	if (s == NULL || s->last != TX2_P1_MTU || s->next != TX2_P1_FAILED ||
	    s->open.phase != TX2_OPEN_WAIT_MTU || s->posted != 1 || s->receipts ||
	    s->released || s->set_length != 8 || tx2_p1_guard(sc, 2))
		error = EBUSY;
	else if (tx2_held_read(sc, &held) || tx2_held_read(sc, &next) ||
	    memcmp(&held, &next, sizeof(held)) != 0 || tx2_p1_guard(sc, 2))
		error = EIO;
	else
		stable = true;
	sx_xunlock(&sc->lock);
	return (error);
}

static int
tx2_sysctl_held(SYSCTL_HANDLER_ARGS)
{
	static const uint32_t mtu[] = { 3, 2, 0x8446, 0, 1500, 0, 0, 0 };
	struct tx2_softc *sc = arg1;
	struct sbuf *sb;
	unsigned changed = 0, zero = 0;
	int error;

	sb = sbuf_new_for_sysctl(NULL, NULL, 196, req);
	if (sb == NULL)
		return (ENOMEM);
	sx_slock(&sc->lock);
	for (unsigned i = 0; i < nitems(mtu); i++) {
		if (held.command[i] != mtu[i])
			changed |= 1U << i;
		if (held.command[i] == 0)
			zero |= 1U << i;
	}
	sbuf_printf(sb, "stable=%d turn=%u request=%u status=%u reply=%u changed=%#x "
	    "zero=%#x ack=%#x rc=%#x", stable, held.turn, held.request, held.status,
	    held.reply, changed, zero, held.response[0], held.response[1]);
	if (stable && held.command[2] <= 31 && held.command[3] <= 7)
		sbuf_printf(sb, " port=%u dev_id=%u", held.command[2], held.command[3]);
	sx_sunlock(&sc->lock);
	error = sbuf_finish(sb);
	sbuf_delete(sb);
	return (error);
}

static int
tx2_held_register(struct tx2_softc *sc)
{
	struct sysctl_oid_list *top = SYSCTL_CHILDREN(device_get_sysctl_tree(sc->dev));

	sysctl_ctx_init(&ctx);
	if (SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "held",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0, tx2_sysctl_held,
	    "A", "Last MTU mailbox inspection") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "peek",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, 0,
	    tx2_held_step, "I", "Write 1 to inspect the unacknowledged MTU response") == NULL)
		return (ENOMEM);
	return (0);
}

static int
tx2_held_event(module_t mod __unused, int event, void *arg __unused)
{
	return (tx2_companion_event(event, tx2_held_register, &passive));
}

static moduledata_t tx2_held_module = { "octep_tx2_held", tx2_held_event, NULL };
DECLARE_MODULE(octep_tx2_held, tx2_held_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(octep_tx2_held, 1);
MODULE_DEPEND(octep_tx2_held, pci, 1, 1, 1);
