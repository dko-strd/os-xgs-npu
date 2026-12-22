/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic SFOS 22 payloads. No transport, device access or live MACs.
 */
#include <assert.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_lif.h"

static const struct tx2_lif_evidence observed = {
	.target_epoch = 19, .jack = 1, .tag = 0x8446, .up_after = 1,
	.mac = { 2, 0, 0, 0, 0, 0x31 },
	.fresh_target = 1, .exclusive_first_writer = 1, .isolated_link = 1, .unique_mac = 1
};
static const uint8_t empty[14] = { 0 };
static const uint8_t profile[14] = {
	2, 0, 0, 0, 0, 0x31, 0xdc, 5, 10, 0, 0, 0, 0x55, 0xaa
};
static const struct tx2_lif_request none = { 0 };

static struct tx2_lif_platform
platform_test(void)
{
	struct tx2_lif_request req;
	struct tx2_lif_platform platform;
	uint8_t buf[234] = { 0 }, *p = buf + 1;
	const unsigned required[] = { 0, 7, 64, 79, 128, 141, 192, 193, 194, 195, 228 };

	memset(&req, 0x5a, sizeof(req));
	assert(tx2_lif_platform_request(&req));
	assert(req.cmd == 36 && req.len == 0 && !memcmp(req.data, none.data, sizeof(req.data)));
	assert(!tx2_lif_platform_request(NULL));
	memcpy(p, "XGS_1UL", 8);
	memcpy(p + 64, "UNKNOWN_VERSION", 16);
	memcpy(p + 128, "AMDA0203-0002", 14);
	p[192] = 3;
	p[193] = 18;
	p[194] = 128;
	p[195] = 1;
	p[228] = 1;
	p[229] = 16;
	p[230] = 12;
	for (size_t n = 0; n <= 233; n++)
		assert(tx2_lif_platform_decode(0, p, n, &platform) == (n == 232));
	assert(!tx2_lif_platform_decode(1, p, 232, &platform));
	assert(!tx2_lif_platform_decode(0, NULL, 232, &platform));
	assert(!tx2_lif_platform_decode(0, p, 232, NULL));
	for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); i++) {
		p[required[i]] ^= 1;
		assert(!tx2_lif_platform_decode(0, p, 232, &platform));
		assert(platform.max_ifaces == 0);
		assert(!tx2_lif_read_request(&platform, 0, &req));
		assert(!memcmp(&req, &none, sizeof(req)));
		p[required[i]] ^= 1;
	}
	p[229] = 129;
	assert(!tx2_lif_platform_decode(0, p, 232, &platform));
	p[229] = 16;
	p[230] = 0;
	assert(!tx2_lif_platform_decode(0, p, 232, &platform));
	p[230] = 19;
	assert(!tx2_lif_platform_decode(0, p, 232, &platform));
	p[230] = 12;
	assert(tx2_lif_platform_decode(0, p, 232, &platform));
	assert(platform.num_vfs == 16 && platform.num_workers == 12);
	assert(!tx2_lif_read_request(NULL, 0, &req));
	assert(!tx2_lif_read_request(&platform, 4, NULL));
	for (unsigned i = 0; i < 128; i++) {
		assert(tx2_lif_read_request(&platform, i, &req));
		assert(req.cmd == 37 && req.len == 12);
		assert(tx2_nwa_le32(req.data) == i * 4096);
		assert(tx2_nwa_le32(req.data + 4) == 1 && tx2_nwa_le32(req.data + 8) == 0);
	}
	assert(!tx2_lif_read_request(&platform, 128, &req));
	assert(!tx2_lif_read_request(&platform, ~0U, &req));
	assert(!memcmp(&req, &none, sizeof(req)));
	return (platform);
}

static void
jack_test(const struct tx2_lif_platform *platform)
{
	static const uint16_t tags[12] = {
		0x8446, 0x8546, 0x8646, 0x8746, 0x8846, 0x8946, 0x8a46, 0x8b46, 3, 2, 5, 4
	};
	static const uint8_t ids[12] = { 4, 5, 6, 7, 8, 9, 10, 11, 1, 0, 3, 2 };
	struct tx2_lif_evidence e = observed;

	for (unsigned j = 0; j < 12; j++) {
		struct tx2_lif_plan plan = { 0 };
		struct tx2_lif_request req;
		uint8_t read[12] = { 0, (uint8_t)(ids[j] * 16), 0, 0, 1 };
		uint8_t add[18] = {
			0, read[1], 0, 0, 2, 0, 0, 0, 0, 0x31, 0xdc, 5, 10, 0, 1, 0, 255, 0
		};
		uint8_t bind[4] = { ids[j], 0, (uint8_t)tags[j], (uint8_t)(tags[j] >> 8) };

		e.jack = j + 1;
		e.tag = tags[j];
		e.up_after = (uint16_t)(1U << j);
		assert(tx2_lif_begin(&plan, platform, &e, &req));
		assert(req.cmd == 37 && req.len == 12 && !memcmp(req.data, read, 12));
		assert(tx2_lif_step(&plan, &e, 37, 0, empty, 14, &req));
		assert(req.cmd == 3 && req.len == 18 && !memcmp(req.data, add, 18));
		assert(tx2_lif_step(&plan, &e, 3, 0, NULL, 0, &req));
		assert(req.cmd == 37 && req.len == 12 && !memcmp(req.data, read, 12));
		assert(tx2_lif_step(&plan, &e, 37, 0, profile, 14, &req));
		assert(req.cmd == 5 && req.len == 4 && !memcmp(req.data, bind, 4));
		assert(tx2_lif_step(&plan, &e, 5, 0, NULL, 0, &req));
		assert(plan.phase == TX2_LIF_ACKED && !memcmp(&req, &none, sizeof(req)));
		assert(!tx2_lif_begin(&plan, platform, &e, &req));
		assert(!tx2_lif_step(&plan, &e, 5, 0, NULL, 0, &req));
	}
}

static void
evidence_test(const struct tx2_lif_platform *platform)
{
	struct tx2_lif_evidence bad[14];
	struct tx2_lif_request req;

	for (unsigned i = 0; i < 14; i++)
		bad[i] = observed;
	bad[0].target_epoch = 0;
	bad[1].fresh_target = 0;
	bad[2].exclusive_first_writer = 0;
	bad[3].isolated_link = 0;
	bad[4].unique_mac = 0;
	bad[5].jack = 0;
	bad[6].jack = 13;
	bad[7].tag = 0x8546;
	bad[8].tag = 0xfe;
	bad[9].up_before = 1;
	bad[10].up_after = 3;
	bad[11].up_after = 2;
	bad[12].mac[0] = 1;
	memset(bad[13].mac, 0, 6);
	for (unsigned i = 0; i < 14; i++) {
		struct tx2_lif_plan plan = { 0 };

		memset(&req, 0x5a, sizeof(req));
		assert(!tx2_lif_begin(&plan, platform, &bad[i], &req));
		assert(plan.phase == TX2_LIF_STOPPED && !memcmp(&req, &none, sizeof(req)));
		assert(!tx2_lif_begin(&plan, platform, &observed, &req));
	}
	assert(!tx2_lif_evidence_valid(NULL));
	assert(!tx2_lif_begin(NULL, platform, &observed, &req));
}

static void
reject(struct tx2_lif_plan plan, const struct tx2_lif_evidence *e, unsigned cmd, unsigned rc,
    const uint8_t *p, size_t n)
{
	struct tx2_lif_request req;

	memset(&req, 0x5a, sizeof(req));
	assert(!tx2_lif_step(&plan, e, cmd, rc, p, n, &req));
	assert(plan.phase == TX2_LIF_STOPPED && !memcmp(&req, &none, sizeof(req)));
	assert(!tx2_lif_step(&plan, &observed, 37, 0, empty, 14, &req));
}

static void
fault_test(const struct tx2_lif_platform *platform)
{
	static const unsigned cmds[] = { 37, 3, 37, 5 };
	static const uint8_t *const replies[] = { empty, NULL, profile, NULL };
	static const unsigned errors[] = { 1, 9, 17, 18, 31, 65535 };
	struct tx2_lif_plan plan = { 0 };
	struct tx2_lif_request req;
	struct tx2_lif_entry entry;

	reject(plan, &observed, 37, 0, empty, 14);
	assert(!tx2_lif_read_decode(0, profile, 14, NULL));
	assert(!tx2_lif_read_decode(1, profile, 14, &entry));
	assert(tx2_lif_begin(&plan, platform, &observed, &req));
	for (unsigned i = 0; i < 4; i++) {
		struct tx2_lif_evidence changed = observed;
		const uint8_t *p = replies[i];
		unsigned cmd = cmds[i], len = p == NULL ? 0 : 14;

		for (size_t j = 0; j < sizeof(errors) / sizeof(errors[0]); j++)
			reject(plan, &observed, cmd, errors[j], p, len);
		reject(plan, &observed, cmds[(i + 1) % 4], 0, p, len);
		reject(plan, &observed, cmd, 0, p, len + 1);
		reject(plan, NULL, cmd, 0, p, len);
		changed.target_epoch++;
		reject(plan, &changed, cmd, 0, p, len);
		changed = observed;
		changed.mac[5]++;
		reject(plan, &changed, cmd, 0, p, len);
		changed = observed;
		changed.exclusive_first_writer = 0;
		reject(plan, &changed, cmd, 0, p, len);
		if (p != NULL) {
			uint8_t copy[14];

			reject(plan, &observed, cmd, 0, NULL, len);
			for (unsigned n = 0; n < len; n++)
				reject(plan, &observed, cmd, 0, p, n);
			/* Every defined field is significant, including offload_disabled. */
			for (unsigned bit = 0; bit < 12 * 8; bit++) {
				memcpy(copy, p, sizeof(copy));
				copy[bit / 8] ^= (uint8_t)(1U << (bit % 8));
				reject(plan, &observed, cmd, 0, copy, len);
			}
		}
		assert(tx2_lif_step(&plan, &observed, cmd, 0, p, len, &req));
	}
}

int
main(void)
{
	struct tx2_lif_platform platform = platform_test();

	jack_test(&platform);
	evidence_test(&platform);
	fault_test(&platform);
	return (0);
}
