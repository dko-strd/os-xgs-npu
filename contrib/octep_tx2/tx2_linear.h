/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1 linear TX images in caller-owned RAM. No device access.
 * The owner supplies a measured port, the independent local MAC and a
 * stable, padded stack frame with all checksums completed in software.
 * It must verify a separate pinned device-read-only 4 KiB page for each
 * outstanding frame, including separation from RPC, RX and other TX pages.
 */
#ifndef XGS_TX2_LINEAR_H
#define XGS_TX2_LINEAR_H

#include "tx2_send.h"
#ifdef _KERNEL
#include <sys/systm.h>
#else
#include <string.h>
#endif

struct tx2_linear {
	uint8_t instruction[64];
	uint8_t payload[TX2_FRAME_PRIVATE + TX2_FRAME_MAX];
};

_Static_assert(TX2_FRAME_PRIVATE + TX2_FRAME_MAX <= TX2_OQ_PAGE_BYTES &&
    TX2_FRAME_TX_FSZ == 24 && TX2_FRAME_TX_PKIND == 59, "TX2 linear TX layout");

/* Preserve an independent reference for the comparison after staging. */
static inline bool
tx2_linear_overlap(const struct tx2_linear *out, const void *input, size_t n)
{
	uintptr_t a = (uintptr_t)out, b = (uintptr_t)input;

	return (a <= b ? b - a < sizeof(*out) : a - b < n);
}

static inline int
tx2_linear_check(const struct tx2_linear *out, const struct tx2_ring_iovas *map,
    uint64_t iova, const struct tx2_frame_port *port, const uint8_t mac[6],
    const uint8_t *frame, size_t len)
{
	static const uint8_t zero[6] = { 0 }, broadcast[6] = { 255, 255, 255, 255, 255, 255 };

	if (out == NULL || map == NULL || port == NULL || mac == NULL || frame == NULL)
		return (EINVAL);
	if (len < TX2_FRAME_MIN || len > TX2_FRAME_MAX)
		return (EMSGSIZE);
	if (tx2_linear_overlap(out, map, sizeof(*map)) ||
	    tx2_linear_overlap(out, port, sizeof(*port)) ||
	    tx2_linear_overlap(out, mac, 6) || tx2_linear_overlap(out, frame, len))
		return (EINVAL);
	if (!tx2_rings_valid_iovas(map) || !tx2_send_page(map, iova) ||
	    !tx2_frame_ports_valid(port, 1) || port->tag != tx2_ports_hypothesis[port->jack - 1])
		return (EPERM);
	if (!tx2_frame_data(frame, len) || (mac[0] & 1) || tx2_send_equal(mac, zero, 6) ||
	    !tx2_send_equal(frame + 6, mac, 6) || tx2_send_equal(frame, zero, 6))
		return (EACCES);
	if (!(frame[0] & 1) || tx2_send_equal(frame, broadcast, 6))
		return (0);
	/* Match tx2_ifnet.c's IPv6 multicast mapping. TX needs no RX membership. */
	if (frame[0] == 0x33 && frame[1] == 0x33 && frame[12] == 0x86 && frame[13] == 0xdd &&
	    (frame[14] >> 4) == 6 && frame[38] == 0xff && tx2_send_equal(frame + 2, frame + 50, 4))
		return (0);
	return (EACCES);
}

/* A rejected preparation clears the entire image, including a previous DPTR. */
static inline int
tx2_linear_prepare(struct tx2_linear *out, const struct tx2_ring_iovas *map,
    uint64_t iova, const struct tx2_frame_port *port, const uint8_t mac[6],
    const uint8_t *frame, size_t len)
{
	struct tx2_frame_tx tx;
	int error;

	if (out == NULL)
		return (EINVAL);
	error = tx2_linear_check(out, map, iova, port, mac, frame, len);
	if (error == 0 && !tx2_frame_prepare_tx(frame, len, port->jack, port, 1, &tx))
		error = EPROTO;
	if (error != 0) {
		memset(out, 0, sizeof(*out));
		return (error);
	}
	for (unsigned i = 0; i < 8; i++)
		out->instruction[i] = (uint8_t)(iova >> (8 * i));
	memcpy(out->instruction + 8, tx.instruction + 8, sizeof(tx.instruction) - 8);
	memcpy(out->payload, tx.prefix, sizeof(tx.prefix));
	memcpy(out->payload + TX2_FRAME_PRIVATE, frame, len);
	memset(out->payload + TX2_FRAME_PRIVATE + len, 0, TX2_FRAME_MAX - len);
	return (0);
}

/*
 * Check every staged byte without regenerating the image. SFOS Build 576
 * octnic.ko octnet_prepare_pci_cmd 0x3376-0x347f and 0x3504-0x3542.
 * LE IH3 length includes FSZ 24 and 66 private bytes. BE IRH 0x1220
 * requests no checksum offset, segmentation, completion or response.
 */
static inline int
tx2_linear_verify(const struct tx2_linear *out, const struct tx2_ring_iovas *map,
    uint64_t iova, const struct tx2_frame_port *port, const uint8_t mac[6],
    const uint8_t *frame, size_t len)
{
	static const uint8_t fixed[64] = { [12] = 0xb0, [13] = 0x63, [24] = 0x12, [25] = 0x20 };
	static const uint8_t metadata[64] = { 1 };
	size_t total;
	int error;

	error = tx2_linear_check(out, map, iova, port, mac, frame, len);
	if (error != 0)
		return (error);
	for (unsigned i = 0; i < 8; i++)
		if (out->instruction[i] != (uint8_t)(iova >> (8 * i)))
			return (EPROTO);
	total = len + 66 + 24;
	if (out->instruction[8] != (uint8_t)total || out->instruction[9] != total >> 8 ||
	    !tx2_send_equal(out->instruction + 10, fixed + 10, sizeof(fixed) - 10) ||
	    out->payload[0] != port->tag >> 8 || out->payload[1] != (uint8_t)port->tag ||
	    !tx2_send_equal(out->payload + 2, metadata, sizeof(metadata)) ||
	    !tx2_send_equal(out->payload + TX2_FRAME_PRIVATE, frame, len))
		return (EPROTO);
	for (size_t i = TX2_FRAME_PRIVATE + len; i < sizeof(out->payload); i++)
		if (out->payload[i] != 0)
			return (EPROTO);
	return (0);
}

#endif
