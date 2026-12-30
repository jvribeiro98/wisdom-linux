// SPDX-License-Identifier: GPL-2.0-only
/*
 * Compare the ring descriptors of modules/wisdom-modem with those that the
 * stock kernel of the SM-P205 logged when its modem started.
 * usage: cc -o t tests/modem_layout.c && ./t
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
#define __packed __attribute__((packed))
#include "../modules/wisdom-modem/layout.h"

/* RB_DESC lines: offset, channel, direction, sbdv_offset, rb_len, buff_size */
static const u32 stock[][6] = {
	{ 2572,  35, 0,  3924,   16, 2048 }, { 2592,  35, 1,  4052,   16, 2048 },
	{ 2612, 235, 0,  4180,   16, 4096 }, { 2632, 235, 1,  4308,   32, 4096 },
	{ 2652, 236, 0,  4564,   16, 4096 }, { 2672, 236, 1,  4692,   32, 4096 },
	{ 2692, 245, 0,  4948,   16, 2048 }, { 2712, 245, 1,  5076,  512, 2048 },
	{ 2732,   1, 0,  9172,   32, 2048 }, { 2752,   1, 1,  9428,   64, 2048 },
	{ 2772,  25, 0,  9940,   16, 2048 }, { 2792,  25, 1, 10068,   16, 2048 },
	{ 2812,  28, 0, 10196,   16, 2048 }, { 2832,  28, 1, 10324,  128, 2048 },
	{ 2852,  10, 0, 11348,  256, 2048 }, { 2872,  10, 1, 13396,  256, 2048 },
	{ 2892,  11, 0, 15444,  512, 2048 }, { 2912,  11, 1, 19540, 1024, 2048 },
};

static int bad;
static void check(const char *what, u32 i, u32 got, u32 want)
{
	if (got != want) {
		printf("%s %u: %u, stock %u\n", what, i, got, want);
		bad = 1;
	}
}

int main(void)
{
	u8 *ipc = malloc(WM_IPC_SIZE);
	struct wm_global_desc *g = (void *)(ipc + WM_DESC);
	u32 i, j, end, next = WM_BUFFERS, n = sizeof(stock) / sizeof(stock[0]);

	if (!ipc)
		return 1;
	memset(ipc, 0xa5, WM_IPC_SIZE);
	end = wm_layout_init(ipc);
	check("version", 0, g->version, 1);
	check("num_channels", 0, g->num_channels, 9);
	check("rbps_offset", 0, g->rbps_offset, 3852);
	check("entries", 0, WM_NUM_CHANNELS * 2, n);
	for (i = 0; i < n; i++) {
		const u32 *s = stock[i];
		struct wm_ring_desc *rb = &g->rb[i / 2][i % 2];
		u32 *addr = (void *)(ipc + s[3]);

		check("offset", i, (u8 *)rb - ipc, s[0]);
		check("rbd", i, i % 2 ? g->ch[i / 2].dl_rbd : g->ch[i / 2].ul_rbd, s[0]);
		check("channel", i, rb->ch, s[1]);
		check("direction", i, rb->direction, s[2]);
		check("sbdv", i, i % 2 ? g->ch[i / 2].dl_sbdv : g->ch[i / 2].ul_sbdv, s[3]);
		check("length", i, rb->length, s[4]);
		check("buff_size", i, rb->buff_size, s[5]);
		check("id", i, rb->id, i / 2);
		for (j = 0; j < s[4]; j++, next += s[5]) {
			check("buffer", i, addr[j], next);
			check("size", i, addr[s[4] + j], 0);
		}
	}
	check("end", 0, end, next);
	check("fits", 0, end && end <= WM_IPC_SIZE, 1);
	check("boot rings", 0, WM_TX_BUF + WM_TX_SIZE, WM_RX_BUF);
	/* the first 2 KiB belong to the boot rings and the modem */
	for (i = 0; i < WM_DESC; i++)
		check("control area", i, ipc[i], 0xa5);
	puts(bad ? "FAIL modem layout" : "PASS modem layout, same as the stock kernel");
	return bad;
}
