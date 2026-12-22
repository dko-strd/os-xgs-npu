/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * One serialized LO RPC. A failed enable may have set PCI bus mastering.
 * Always request disable on that path, even if the MMIO guard failed.
 * No failure can republish a counter or return a page to the allocator.
 */
#ifndef XGS_TX2_FLIGHT_H
#define XGS_TX2_FLIGHT_H

#include "tx2_rpc.h"

struct tx2_flight {
	unsigned attempted, synchronized, staged, enable_attempted, enabled;
	unsigned published, notified, done, disabled, drained, returned, complete;
	int error;
};

struct tx2_flight_ops {
	int (*sync)(void *, int before);
	int (*stage)(void *, const struct tx2_rpc_post *);
	int (*master)(void *, int enable);
	int (*publish)(void *, uint64_t);
	int (*notify)(void *);
	int (*wait)(void *, uint64_t);
	int (*drain)(void *);
};

/*
 * State is the caller's snapshot, updated by wait() and drain(). All
 * accessors are guarded. The caller verifies the exact single-page
 * mapping, empty slot, cold boot identity and stopped queues beforehand.
 */
static inline int
tx2_fly(struct tx2_flight *f, struct tx2_rpc *rpc, const uint8_t *state,
    const struct tx2_rpc_page *page, unsigned cmd, unsigned iface,
    const struct tx2_lif_evidence *proof, const struct tx2_flight_ops *ops, void *arg)
{
	struct tx2_rpc_post post;
	int error, stop;

	if (f == NULL || rpc == NULL || ops == NULL || !ops->sync || !ops->stage ||
	    !ops->master || !ops->publish || !ops->notify || !ops->wait || !ops->drain)
		return (EINVAL);
	if (f->attempted)
		return (EALREADY);
	f->attempted = 1;
	error = tx2_rpc_prepare(rpc, state, TX2_RPC_STATE_BYTES, page, cmd, iface, proof, &post);
	if (error)
		goto out;
	error = ops->sync(arg, 1);
	if (error)
		goto out;
	f->synchronized = 1;
	error = ops->stage(arg, &post);
	if (error)
		goto out;
	f->staged = f->enable_attempted = 1;
	error = ops->master(arg, 1);
	if (!error) {
		f->enabled = 1;
		error = ops->publish(arg, post.posted);
	}
	if (!error) {
		f->published = 1;
		error = ops->notify(arg);
	}
	if (!error) {
		f->notified = 1;
		error = ops->wait(arg, post.posted);
		if (!error)
			f->done = 1;
	}
	stop = ops->master(arg, 0);
	if (!stop) {
		f->disabled = 1;
		stop = ops->drain(arg);
		if (!stop)
			f->drained = 1;
	}
	if (stop)
		error = stop;
	if (error)
		goto out;
	if (!tx2_rpc_matches(state, TX2_RPC_STATE_BYTES, 1, post.posted, post.posted)) {
		error = EPROTO;
		goto out;
	}
	error = ops->sync(arg, 0);
	if (error)
		goto out;
	f->returned = 1;
	error = tx2_rpc_complete(rpc, state, TX2_RPC_STATE_BYTES, page);
	if (!error)
		f->complete = 1;
out:
	if (error)
		tx2_rpc_stop(rpc);
	f->error = error;
	return (error);
}
#endif
