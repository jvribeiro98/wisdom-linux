/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * The IPC region that the modem shares with the CPUs: the boot rings, and the
 * ring descriptors that the modem reads after INIT_START. From
 * drivers/misc/modem_v1 (link_device_memory.h, include/sbd.h) of Samsung's
 * kernel. No kernel calls here: tests/modem_layout.c builds this on a PC and
 * compares it with what the stock kernel logged.
 */
#ifndef WISDOM_MODEM_LAYOUT_H
#define WISDOM_MODEM_LAYOUT_H

#define WM_IPC_SIZE	0x800000

/* Boot rings: 32-bit indexes at the start of the region, then the buffers */
#define WM_MAGIC	0
#define WM_ACCESS	4
#define WM_HEADS	8	/* head and tail of FMT and RAW, both ways */
#define WM_HEADS_SIZE	32
#define WM_TX_HEAD	24
#define WM_TX_TAIL	28
#define WM_RX_HEAD	32
#define WM_RX_TAIL	36
#define WM_CLOCKS	40	/* clock table, after the indexes */
#define WM_ETDAC	0x7f8	/* the last 8 bytes before the descriptors */
#define WM_TX_BUF	0x3000
#define WM_TX_SIZE	2084864
#define WM_RX_BUF	0x200000
#define WM_RX_SIZE	0x200000

#define WM_DESC		0x800
#define WM_RBPS		(WM_DESC + sizeof(struct wm_global_desc))
#define WM_BUFFERS	0x10000
#define WM_MAX_CHANNELS	32
#define WM_SIGNAL	0x81	/* interrupt valid, data sent */

enum { WM_UL, WM_DL };

struct wm_ring_desc {
	u16 ch, reserved;
	u16 direction, signaling;
	u32 sig_mask;
	u16 length, id;
	u16 buff_size, payload_offset;
} __packed;

struct wm_global_desc {
	u32 version, num_channels, rbps_offset;
	struct {
		u32 ul_rbd, ul_sbdv, dl_rbd, dl_sbdv;
	} __packed ch[WM_MAX_CHANNELS];
	struct wm_ring_desc rb[WM_MAX_CHANNELS][2];
} __packed;

/* In the order of the stock device tree; the index is the link ID. */
static const struct wm_channel {
	u16 ch;
	u16 len[2];
	u16 size;
} wm_channels[] = {
	{  35, {  16,   16 }, 2048 },	/* umts_cass */
	{ 235, {  16,   32 }, 4096 },	/* umts_ipc0 */
	{ 236, {  16,   32 }, 4096 },	/* umts_ipc1 */
	{ 245, {  16,  512 }, 2048 },	/* umts_rfs0 */
	{   1, {  32,   64 }, 2048 },	/* umts_csd */
	{  25, {  16,   16 }, 2048 },	/* umts_router */
	{  28, {  16,  128 }, 2048 },	/* umts_dm0 */
	{  10, { 256,  256 }, 2048 },	/* packet data, high priority */
	{  11, { 512, 1024 }, 2048 },	/* packet data */
};
#define WM_NUM_CHANNELS	(sizeof(wm_channels) / sizeof(wm_channels[0]))

/* Write the descriptors. Returns the end of the last buffer, 0 if too large. */
static u32 wm_layout_init(void *ipc)
{
	struct wm_global_desc *g = (void *)((u8 *)ipc + WM_DESC);
	u32 desc = WM_DESC + sizeof(*g), buff = WM_BUFFERS;
	u32 i, j, dir;

	memset(g, 0, WM_BUFFERS - WM_DESC);
	g->version = 1;
	g->num_channels = WM_NUM_CHANNELS;
	g->rbps_offset = desc;
	desc += WM_NUM_CHANNELS * 4 * sizeof(u16);

	for (i = 0; i < WM_NUM_CHANNELS; i++) {
		const struct wm_channel *c = &wm_channels[i];

		for (dir = WM_UL; dir <= WM_DL; dir++) {
			struct wm_ring_desc *rb = &g->rb[i][dir];
			u32 rbd = (u32)((u8 *)rb - (u8 *)ipc);
			u32 *addr = (void *)((u8 *)ipc + desc);

			/* an array of offsets, then an array of sizes */
			if (desc + c->len[dir] * 8 > WM_BUFFERS ||
			    buff + c->len[dir] * c->size > WM_IPC_SIZE)
				return 0;
			rb->ch = c->ch;
			rb->direction = dir;
			rb->signaling = 1;
			rb->sig_mask = WM_SIGNAL;
			rb->length = c->len[dir];
			rb->id = i;
			rb->buff_size = c->size;
			if (dir == WM_UL) {
				g->ch[i].ul_rbd = rbd;
				g->ch[i].ul_sbdv = desc;
			} else {
				g->ch[i].dl_rbd = rbd;
				g->ch[i].dl_sbdv = desc;
			}
			for (j = 0; j < c->len[dir]; j++, buff += c->size)
				addr[j] = buff;
			desc += c->len[dir] * 8;
		}
	}
	return buff;
}

#endif
