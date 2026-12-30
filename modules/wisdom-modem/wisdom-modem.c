// SPDX-License-Identifier: GPL-2.0-only
/*
 * Start the SS310AP modem of the Exynos 7885/7904 and exchange its messages.
 *
 * The program wisdom-modem copies the firmware here, this driver has EL3 check
 * its signature and releases the modem, and the two then agree on the shared
 * memory. The sequence, registers and messages are those of
 * drivers/misc/modem_v1, mcu_ipc and cal-if of Samsung's kernel. Nothing here
 * touches a partition. wwan0 carries the packets of the first data connection,
 * which user space asks for on the message channel.
 *
 * Each open channel passes whole SIPC5 frames, one for each read or write. The
 * modem learns that someone answers it (INIT_END) when all of them are open.
 *
 * A modem that runs cannot be stopped safely, so the module then stays loaded
 * and only a reboot starts it again.
 */
#include <linux/arm-smccc.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/if_arp.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/kfifo.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/netdevice.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/poll.h>
#include <linux/regmap.h>
#include <linux/soc/samsung/exynos-pmu.h>
#include <linux/uaccess.h>
#include <linux/wait.h>
#include <linux/workqueue.h>

#include "layout.h"

/* Offsets in the memory of the modem */
#define BOOT_MAX	0x10000		/* the main image follows the loader */
#define VSS_OFFSET	0x6900000
#define VSS_MAGIC	(VSS_OFFSET + 0x500000)
#define IPC_OFFSET	0x7000000
#define MODEM_SIZE	(IPC_OFFSET + WM_IPC_SIZE)

/* Mailbox: INTxx0 are interrupts to the CPUs, INTxx1 those to the modem */
#define MBOX_INTCR0	0x0c
#define MBOX_INTSR0	0x14
#define MBOX_INTGR1	0x1c
#define MBOX_INTCR1	0x20
#define MBOX_VALUE(n)	(0x80 + 4 * (n))
#define MBOX_VALUES	64

#define AP2CP_MSG	0
#define CP2AP_MSG	1
#define AP2CP_STATUS	2
#define CP2AP_STATUS	3
#define INT_MSG		0

/* AP2CP_STATUS and CP2AP_STATUS */
#define AP_WAKEUP	BIT(0)
#define STATUS_MASK	GENMASK(4, 1)
#define AP_STATUS_ON	BIT(1)
#define AP_ACTIVE	BIT(5)
#define AP_HW_REV(n)	((n) << 6)

/* Messages */
#define MSG_VALID	0x80
#define MSG_CMD		0x40
#define MSG_CMD_MASK	0x3f
#define MSG_SEND	0x01
#define CMD_INIT_START	0x01
#define CMD_INIT_END	0x02
#define CMD_CRASH_RESET	0x07
#define CMD_PHONE_START	0x08
#define CMD_CRASH_EXIT	0x09
#define CMD_PIF_INIT_DONE 0x0d

#define MAGIC_BOOT	0x424f4f54
#define MAGIC_IPC	0xaa

/* A SIPC5 frame of the boot channel with one 32-bit word */
#define SIPC5_START	0xf8
#define SIPC5_FLAGS	0x07
#define SIPC5_PADDING	0x04
#define SIPC5_CH_BOOT	215
#define FRAME_LEN	8

/* PMU */
#define PMU_CP_STATUS	0x0504
#define PMU_CP_UP	5
#define PMU_SHARED	0x3648
#define PMU_SHARED_REQ	BIT(2)

/* EL3: check the firmware, or access CP_CTRL */
#define SMC_CP		0x82000700
#define SMC_CP_BOOT	0
#define SMC_CP_REINIT	2
#define SMC_CP_READ	3
#define SMC_CP_WRITE	4
#define SMC_CP_NOT_WORKING 11
#define SMC_SSS_CLK	0x82001011
#define SMC_CMD_REG	((unsigned long)-101)
#define SMC_REG_READ(a)	((0x3UL << 30) | ((a) >> 2))
#define ETDAC_FUSE	0x1000902c
#define ETDAC_MASK	0x1fff
#define ETDAC_MAGIC	0xedac
enum { CTRL_S, CTRL_NS };
#define CTRL_NS_PWRON		BIT(1)
#define CTRL_NS_ACTIVE_CLR	BIT(6)
#define CTRL_NS_RESET_REQ_CLR	BIT(8)
#define CTRL_S_START		BIT(3)

struct wm_start { __u32 boot_size, main_size; };
struct wm_xchg { __u32 request, response; };
#define WM_PREPARE	_IO('W', 0x40)
#define WM_START	_IOW('W', 0x41, struct wm_start)
#define WM_XCHG		_IOWR('W', 0x42, struct wm_xchg)
#define WM_WAIT		_IO('W', 0x43)

enum wm_state { OFFLINE, PREPARED, BOOTING, ONLINE, CRASHED };
static const char * const state_names[] = {
	"offline", "prepared", "booting", "online", "crashed"
};

/* The channels that user space can open, by link ID */
static const struct {
	const char *name;
	u8 id;
} wm_nodes[] = {
	{ "wisdom-modem-ipc0", 1 },
	{ "wisdom-modem-rfs0", 3 },
};

/* Rings with IP packets, by link ID, and the channel of the first connection */
#define DATA_HIPRIO	7
#define DATA_NORMAL	8
#define DATA_CH		10
#define DATA_QUEUE	64
#define IPC_ID		1	/* messages */

struct wm;
struct wm_node {
	struct wm *wm;
	struct miscdevice misc;
	u8 id;
	bool open;
	struct mutex rx, tx;
};

struct wm {
	struct device *dev;
	void __iomem *mbox;
	void *mem, *ipc;
	struct regmap *pmu;
	struct gpio_descs *hw_rev;
	struct miscdevice misc;
	int irq_active, irq_wdt;
	struct mutex lock;	/* one request from user space at a time */
	struct mutex link;	/* mailbox status word and shared regulators */
	wait_queue_head_t wait;
	enum wm_state state;
	DECLARE_KFIFO(msgs, u32, 16);
	struct wm_node node[ARRAY_SIZE(wm_nodes)];
	bool init_end;
	struct net_device *ndev;
	struct sk_buff_head tx;
	struct delayed_work tx_work;
};

static u32 mbox_read(struct wm *wm, int n)
{
	return readl(wm->mbox + MBOX_VALUE(n));
}

static void mbox_write(struct wm *wm, int n, u32 v)
{
	writel(v, wm->mbox + MBOX_VALUE(n));
}

static void mbox_update(struct wm *wm, int n, u32 mask, u32 v)
{
	mbox_write(wm, n, (mbox_read(wm, n) & ~mask) | v);
}

static u32 *ipc32(struct wm *wm, u32 offset)
{
	return wm->ipc + offset;
}

static void set_state(struct wm *wm, enum wm_state state)
{
	WRITE_ONCE(wm->state, state);
	wake_up_all(&wm->wait);
}

static unsigned long smc_cp(unsigned long cmd, unsigned long a, unsigned long b)
{
	struct arm_smccc_res res;

	arm_smccc_smc(SMC_CP, cmd, a, b, 0, 0, 0, 0, &res);
	return res.a0;
}

/* CP_CTRL comes in two halves, each above a 16-bit error code. */
static int ctrl_set(struct wm *wm, int reg, u32 bits)
{
	u32 lo = smc_cp(SMC_CP_READ, 0, reg), hi = smc_cp(SMC_CP_READ, 1, reg);
	u32 v = (hi & 0xffff0000) | lo >> 16;
	u32 err;

	if ((lo | hi) & 0xffff) {
		dev_err(wm->dev, "CP_CTRL %d: read error %#x %#x\n", reg, lo, hi);
		return -EIO;
	}
	err = smc_cp(SMC_CP_WRITE, v | bits, reg);
	dev_info(wm->dev, "CP_CTRL %d: %#010x -> %#010x (%u)\n", reg, v, v | bits, err);
	return err ? -EIO : 0;
}

/* Keep the regulators that both sides use on. Returns whether to wait. */
static bool shared_get(struct wm *wm)
{
	mbox_update(wm, AP2CP_STATUS, AP_WAKEUP, AP_WAKEUP);
	regmap_update_bits(wm->pmu, PMU_SHARED, PMU_SHARED_REQ, PMU_SHARED_REQ);
	return !(mbox_read(wm, CP2AP_STATUS) & STATUS_MASK);
}

static void shared_put(struct wm *wm)
{
	regmap_update_bits(wm->pmu, PMU_SHARED, PMU_SHARED_REQ, 0);
	mbox_update(wm, AP2CP_STATUS, AP_WAKEUP, 0);
}

static void send_msg(struct wm *wm, u32 msg)
{
	bool wait;

	guard(mutex)(&wm->link);
	mb();	/* shared memory before the interrupt */
	mbox_write(wm, AP2CP_MSG, msg | MSG_VALID);
	wait = shared_get(wm);
	writel(BIT(INT_MSG), wm->mbox + MBOX_INTGR1);
	if (wait)
		usleep_range(3000, 3500);
	shared_put(wm);
}

static irqreturn_t mbox_irq(int irq, void *data)
{
	struct wm *wm = data;
	u32 stat = readl(wm->mbox + MBOX_INTSR0) & 0xffff0000;

	if (!stat)
		return IRQ_NONE;
	writel(stat, wm->mbox + MBOX_INTCR0);
	if (!(stat & BIT(16 + INT_MSG)))
		return IRQ_HANDLED;	/* clock and wakelock requests */
	kfifo_put(&wm->msgs, mbox_read(wm, CP2AP_MSG));
	return IRQ_WAKE_THREAD;
}

/* Ring indexes: all UL read, UL write, DL read, then all DL write */
static u16 *ring_index(struct wm *wm, int id, int dir, bool write)
{
	return (u16 *)(wm->ipc + WM_RBPS) + WM_NUM_CHANNELS * (2 * dir + write) + id;
}

static int ring_get(struct wm *wm, int id, int dir, u32 *rp, u32 *wp)
{
	*rp = READ_ONCE(*ring_index(wm, id, dir, false));
	*wp = READ_ONCE(*ring_index(wm, id, dir, true));
	return max(*rp, *wp) < wm_channels[id].len[dir] ? 0 : -EPROTO;
}

/* The buffer and the size word of a slot */
static void *ring_slot(struct wm *wm, int id, int dir, u32 n, u32 **size)
{
	struct wm_global_desc *g = wm->ipc + WM_DESC;
	u32 *addr = wm->ipc + (dir == WM_UL ? g->ch[id].ul_sbdv : g->ch[id].dl_sbdv);
	u32 buff = WM_BUFFERS;
	int i;

	*size = addr + wm_channels[id].len[dir] + n;
	/* computed, not read back from memory that the modem can write */
	for (i = 0; i < id; i++)
		buff += (wm_channels[i].len[WM_UL] + wm_channels[i].len[WM_DL]) *
			wm_channels[i].size;
	if (dir == WM_DL)
		buff += wm_channels[id].len[WM_UL] * wm_channels[id].size;
	return wm->ipc + buff + n * wm_channels[id].size;
}

/* Hand the packets of a data ring to the network stack. */
static void data_receive(struct wm *wm, int id)
{
	struct net_device *ndev = wm->ndev;
	u32 rp, wp, info, len, *size;
	struct sk_buff *skb;
	void *data;

	if (ring_get(wm, id, WM_DL, &rp, &wp))
		return;
	rmb();	/* the index before the data */
	for (; rp != wp; rp = (rp + 1) % wm_channels[id].len[WM_DL]) {
		data = ring_slot(wm, id, WM_DL, rp, &size);
		info = READ_ONCE(*size);
		len = info & 0xffff;
		skb = NULL;
		if (info >> 16 == DATA_CH && len && len <= wm_channels[id].size)
			skb = netdev_alloc_skb(ndev, len);
		if (!skb) {
			ndev->stats.rx_dropped++;
			continue;
		}
		skb_put_data(skb, data, len);
		skb->protocol = htons(skb->data[0] >> 4 == 6 ? ETH_P_IPV6 : ETH_P_IP);
		skb_reset_mac_header(skb);
		skb_reset_network_header(skb);
		ndev->stats.rx_packets++;
		ndev->stats.rx_bytes += len;
		netif_rx(skb);
	}
	mb();
	WRITE_ONCE(*ring_index(wm, id, WM_DL, false), wp);
}

/*
 * Drop what arrives on channels that nobody reads, as the modem would stall.
 * File requests stay, the modem waits for their answer.
 */
static void drain_unused(struct wm *wm)
{
	u32 rp, wp;
	int id, i;

	for (id = 0; id < WM_NUM_CHANNELS; id++) {
		for (i = 0; i < ARRAY_SIZE(wm->node); i++)
			if (wm->node[i].id == id && (id != IPC_ID || !wm->init_end ||
						     READ_ONCE(wm->node[i].open)))
				break;
		if (id != DATA_HIPRIO && id != DATA_NORMAL &&
		    i == ARRAY_SIZE(wm->node) && !ring_get(wm, id, WM_DL, &rp, &wp))
			WRITE_ONCE(*ring_index(wm, id, WM_DL, false), wp);
	}
}

static void handle_cmd(struct wm *wm, u32 cmd)
{
	enum wm_state state = READ_ONCE(wm->state);

	switch (cmd) {
	case CMD_INIT_START:
		if (state != BOOTING)
			break;
		if (!wm_layout_init(wm->ipc)) {
			dev_err(wm->dev, "the rings do not fit\n");
			break;
		}
		send_msg(wm, MSG_CMD | CMD_PIF_INIT_DONE);
		dev_info(wm->dev, "INIT_START, answered PIF_INIT_DONE\n");
		break;
	case CMD_PHONE_START:
		/* Comes again and again until INIT_END. */
		if (state == ONLINE && READ_ONCE(wm->init_end))
			send_msg(wm, MSG_CMD | CMD_INIT_END);
		if (state != BOOTING)
			break;
		*ipc32(wm, WM_ACCESS) = 0;
		*ipc32(wm, WM_MAGIC) = 0;
		memset(wm->ipc + WM_HEADS, 0, WM_HEADS_SIZE);
		*ipc32(wm, WM_MAGIC) = MAGIC_IPC;
		*ipc32(wm, WM_ACCESS) = 1;
		mb();
		disable_irq(wm->irq_active);
		enable_irq(wm->irq_wdt);
		dev_info(wm->dev, "CP_START, the modem runs\n");
		set_state(wm, ONLINE);
		break;
	case CMD_CRASH_RESET:
	case CMD_CRASH_EXIT:
		dev_err(wm->dev, "the modem crashed (command %#x)\n", cmd);
		set_state(wm, CRASHED);
		break;
	default:
		dev_info_ratelimited(wm->dev, "command %#x ignored\n", cmd);
	}
}

static irqreturn_t mbox_thread(int irq, void *data)
{
	struct wm *wm = data;
	u32 msg;

	while (kfifo_get(&wm->msgs, &msg))
		if ((msg & (MSG_VALID | MSG_CMD)) == (MSG_VALID | MSG_CMD))
			handle_cmd(wm, msg & MSG_CMD_MASK);
	if (READ_ONCE(wm->state) == ONLINE) {
		data_receive(wm, DATA_HIPRIO);
		data_receive(wm, DATA_NORMAL);
		drain_unused(wm);
	}
	wake_up_all(&wm->wait);
	return IRQ_HANDLED;
}

/* The modem died while booting (active) or later (watchdog). */
static irqreturn_t crash_irq(int irq, void *data)
{
	disable_irq_nosync(irq);
	return IRQ_WAKE_THREAD;
}

static irqreturn_t crash_thread(int irq, void *data)
{
	struct wm *wm = data;
	bool wdt = irq == wm->irq_wdt;

	ctrl_set(wm, CTRL_NS, wdt ? CTRL_NS_RESET_REQ_CLR : CTRL_NS_ACTIVE_CLR);
	dev_err(wm->dev, "the modem %s\n", wdt ? "hit its watchdog" : "failed to boot");
	set_state(wm, CRASHED);
	return IRQ_HANDLED;
}

static int modem_powered(struct wm *wm)
{
	u32 v;
	int ret = regmap_read(wm->pmu, PMU_CP_STATUS, &v);

	return ret ?: (v & 7) == PMU_CP_UP;
}

/* Take the memory back, so that the firmware can be written. */
static int wm_prepare(struct wm *wm)
{
	unsigned long err;
	int ret;

	if (wm->state != OFFLINE && wm->state != PREPARED)
		return -EBUSY;
	ret = modem_powered(wm);
	if (ret) {
		dev_err(wm->dev, "the modem is on already, reboot first\n");
		return ret < 0 ? ret : -EBUSY;
	}
	err = smc_cp(SMC_CP_REINIT, 0, 0);
	if (err && err != SMC_CP_NOT_WORKING) {
		dev_err(wm->dev, "EL3 keeps the memory: %lu\n", err);
		return -EACCES;
	}
	*(u32 *)(wm->mem + VSS_MAGIC) = 0;
	set_state(wm, PREPARED);
	return 0;
}

static int wm_start(struct wm *wm, const struct wm_start *s)
{
	struct arm_smccc_res res;
	unsigned long err;
	u32 v, rev = 0;
	int i, ret;

	if (wm->state != PREPARED)
		return -EINVAL;
	if (!s->boot_size || s->boot_size > BOOT_MAX || !s->main_size ||
	    s->main_size > VSS_OFFSET - BOOT_MAX)
		return -EINVAL;

	set_state(wm, OFFLINE);		/* no writes from here on */
	mb();
	arm_smccc_smc(SMC_SSS_CLK, 0, 0, 0, 0, 0, 0, 0, &res);
	err = smc_cp(SMC_CP_BOOT, s->boot_size, s->main_size);
	arm_smccc_smc(SMC_SSS_CLK, 1, 0, 0, 0, 0, 0, 0, &res);
	if (err) {
		dev_err(wm->dev, "EL3 refused the firmware: %lu\n", err);
		return -EKEYREJECTED;
	}

	for (i = 0; i < wm->hw_rev->ndescs; i++) {
		ret = gpiod_get_value_cansleep(wm->hw_rev->desc[i]);
		if (ret < 0)
			return ret;
		rev |= ret << i;
	}
	kfifo_reset(&wm->msgs);

	scoped_guard(mutex, &wm->link) {
		for (i = 0; i < MBOX_VALUES; i++)
			mbox_write(wm, i, 0);
		mbox_write(wm, AP2CP_STATUS, AP_HW_REV(rev) | AP_ACTIVE);
		__module_get(THIS_MODULE);	/* never dropped */
		set_state(wm, BOOTING);
		shared_get(wm);
		ret = ctrl_set(wm, CTRL_NS, CTRL_NS_PWRON);
		if (!ret)
			ret = ctrl_set(wm, CTRL_S, CTRL_S_START);
		if (!ret)
			ret = regmap_read_poll_timeout(wm->pmu, PMU_CP_STATUS, v,
						       (v & 7) == PMU_CP_UP, 100, 50000);
		shared_put(wm);
	}
	if (ret) {
		dev_err(wm->dev, "the modem did not power up: %d\n", ret);
		goto fail;
	}
	msleep(300);

	enable_irq(wm->irq_active);
	ret = read_poll_timeout(mbox_read, v, v & STATUS_MASK, 10000, 2000000,
				false, wm, CP2AP_STATUS);
	if (ret) {
		dev_err(wm->dev, "no sign of life from the loader\n");
		disable_irq(wm->irq_active);
		goto fail;
	}

	memset(wm->ipc + WM_HEADS, 0, WM_HEADS_SIZE);
	*ipc32(wm, WM_MAGIC) = MAGIC_BOOT;
	mb();
	scoped_guard(mutex, &wm->link)
		mbox_update(wm, AP2CP_STATUS, STATUS_MASK, AP_STATUS_ON);
	dev_info(wm->dev, "board revision %u, loader status %#x\n", rev, v);
	return 0;
fail:
	set_state(wm, CRASHED);
	return ret;
}

static void ring_copy(void *buf, u32 size, u32 pos, u8 *data, u32 len, bool write)
{
	u8 *ring = buf;

	for (; len--; pos = (pos + 1) % size, data++) {
		if (write)
			ring[pos] = *data;
		else
			*data = ring[pos];
	}
}

/* Take one frame out of the boot ring. 0: none yet. */
static int recv_word(struct wm *wm, u32 *word)
{
	u32 in = READ_ONCE(*ipc32(wm, WM_RX_HEAD));
	u32 out = READ_ONCE(*ipc32(wm, WM_RX_TAIL));
	u32 used, len, total;
	u8 f[FRAME_LEN];

	if (in >= WM_RX_SIZE || out >= WM_RX_SIZE)
		return -EPROTO;
	used = (in + WM_RX_SIZE - out) % WM_RX_SIZE;
	if (!used)
		return 0;
	rmb();	/* the index before the data */
	if (used < FRAME_LEN)
		return -EPROTO;
	ring_copy(wm->ipc + WM_RX_BUF, WM_RX_SIZE, out, f, FRAME_LEN, false);
	len = f[2] | f[3] << 8;
	total = f[0] & SIPC5_PADDING ? ALIGN(len, 8) : len;
	if ((f[0] & ~SIPC5_FLAGS) != SIPC5_START || f[0] & 3 ||
	    f[1] != SIPC5_CH_BOOT || len < FRAME_LEN || total > used) {
		dev_err(wm->dev, "bad frame %*ph, %u bytes\n", FRAME_LEN, f, used);
		return -EPROTO;
	}
	memcpy(word, f + 4, 4);
	mb();
	WRITE_ONCE(*ipc32(wm, WM_RX_TAIL), (out + total) % WM_RX_SIZE);
	return 1;
}

static int wm_xchg(struct wm *wm, struct wm_xchg *x)
{
	u8 f[FRAME_LEN] = { SIPC5_START | SIPC5_PADDING, SIPC5_CH_BOOT, FRAME_LEN };
	u32 in = READ_ONCE(*ipc32(wm, WM_TX_HEAD));
	u32 out = READ_ONCE(*ipc32(wm, WM_TX_TAIL));
	long left;
	int ret = 0;

	if (wm->state != BOOTING)
		return -EINVAL;
	if (in != out || in >= WM_TX_SIZE)
		return -EPROTO;		/* the last one was not taken */
	memcpy(f + 4, &x->request, 4);
	ring_copy(wm->ipc + WM_TX_BUF, WM_TX_SIZE, in, f, FRAME_LEN, true);
	mb();
	WRITE_ONCE(*ipc32(wm, WM_TX_HEAD), (in + FRAME_LEN) % WM_TX_SIZE);
	send_msg(wm, MSG_SEND);

	left = wait_event_interruptible_timeout(wm->wait,
			READ_ONCE(wm->state) != BOOTING ||
			(ret = recv_word(wm, &x->response)), 5 * HZ);
	if (left < 0)
		return left;
	if (ret)
		return ret < 0 ? ret : 0;
	return left ? -EIO : -ETIMEDOUT;
}

static int wm_wait(struct wm *wm)
{
	long left = wait_event_interruptible_timeout(wm->wait,
			READ_ONCE(wm->state) != BOOTING, 15 * HZ);

	if (left < 0)
		return left;
	return READ_ONCE(wm->state) == ONLINE ? 0 : left ? -EIO : -ETIMEDOUT;
}

static struct wm *to_wm(struct file *file)
{
	return container_of(file->private_data, struct wm, misc);
}

/* The position in the file is the offset in the memory of the modem. */
static ssize_t wm_write(struct file *file, const char __user *buf, size_t len, loff_t *pos)
{
	struct wm *wm = to_wm(file);

	guard(mutex)(&wm->lock);
	if (wm->state != PREPARED)
		return -EINVAL;
	if (*pos < 0 || *pos >= IPC_OFFSET || len > IPC_OFFSET - *pos)
		return -EFBIG;
	if (copy_from_user(wm->mem + *pos, buf, len))
		return -EFAULT;
	*pos += len;
	return len;
}

static long wm_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct wm *wm = to_wm(file);
	struct wm_start s;
	struct wm_xchg x;
	int ret;

	guard(mutex)(&wm->lock);
	switch (cmd) {
	case WM_PREPARE:
		return wm_prepare(wm);
	case WM_START:
		if (copy_from_user(&s, (void __user *)arg, sizeof(s)))
			return -EFAULT;
		return wm_start(wm, &s);
	case WM_XCHG:
		if (copy_from_user(&x, (void __user *)arg, sizeof(x)))
			return -EFAULT;
		ret = wm_xchg(wm, &x);
		if (!ret && copy_to_user((void __user *)arg, &x, sizeof(x)))
			ret = -EFAULT;
		return ret;
	case WM_WAIT:
		return wm_wait(wm);
	}
	return -ENOTTY;
}

static const struct file_operations wm_fops = {
	.owner = THIS_MODULE,
	.write = wm_write,
	.unlocked_ioctl = wm_ioctl,
	.llseek = default_llseek,
};

/*
 * What the modem may ask for by index, in kHz: the clocks of the two CPU
 * clusters, the memory and the bus. As the stock kernel sent them; the
 * requests themselves are not served.
 */
static const u32 clocks_cl0[] = {
	208000, 312000, 520000, 728000, 936000, 1144000, 1352000, 1560000, 1664000,
	1768000, 1872000, 1976000, 2080000, 2184000, 2288000, 2392000, 2496000,
};
static const u32 clocks_cl1[] = {
	208000, 343000, 449000, 546000, 676000, 757000, 839000, 902000, 1014000,
	1144000, 1248000, 1352000, 1482000, 1586000, 1690000, 1794000, 1898000,
	2002000,
};
static const u32 clocks_mif[] = {
	420000, 546000, 676000, 845000, 1014000, 1352000, 1539000, 1794000, 2002000,
	2093000,
};
static const u32 clocks_int[] = { 107000, 133000, 267000, 333000, 533000 };

static int wm_init_end(struct wm *wm)
{
	static const struct {
		char name[4];
		const u32 *khz;
		u32 count;
	} tables[] = {
		{ "CL0", clocks_cl0, ARRAY_SIZE(clocks_cl0) },
		{ "CL1", clocks_cl1, ARRAY_SIZE(clocks_cl1) },
		{ "MIF", clocks_mif, ARRAY_SIZE(clocks_mif) },
		{ "INT", clocks_int, ARRAY_SIZE(clocks_int) },
	};
	u32 *info = ipc32(wm, WM_CLOCKS + 8), *khz = info + 2 * ARRAY_SIZE(tables);
	struct arm_smccc_res res;
	int i;

	/* The calibration of the envelope tracker, for the power amplifier */
	arm_smccc_smc(SMC_CMD_REG, SMC_REG_READ(ETDAC_FUSE), 0, 0, 0, 0, 0, 0, &res);
	if (res.a0 || !(res.a2 & ETDAC_MASK)) {
		dev_err(wm->dev, "cannot read the ETDAC fuse: %ld\n", (long)res.a0);
		return -EIO;
	}
	*ipc32(wm, WM_ETDAC) = ETDAC_MAGIC;
	*ipc32(wm, WM_ETDAC + 4) = res.a2 & ETDAC_MASK;

	memcpy(wm->ipc + WM_CLOCKS, "CT0", 4);
	*ipc32(wm, WM_CLOCKS + 4) = ARRAY_SIZE(tables);
	for (i = 0; i < ARRAY_SIZE(tables); i++) {
		memcpy(info + 2 * i, tables[i].name, 4);
		info[2 * i + 1] = tables[i].count;
		memcpy(khz, tables[i].khz, tables[i].count * sizeof(*khz));
		khz += tables[i].count;
	}
	WRITE_ONCE(wm->init_end, true);
	send_msg(wm, MSG_CMD | CMD_INIT_END);
	dev_info(wm->dev, "INIT_END, ETDAC %#lx\n", res.a2 & ETDAC_MASK);
	return 0;
}

static struct wm_node *node_of(struct file *file)
{
	return container_of(file->private_data, struct wm_node, misc);
}

static int node_open(struct inode *inode, struct file *file)
{
	struct wm_node *node = node_of(file);
	struct wm *wm = node->wm;
	int i, ret = 0;

	guard(mutex)(&wm->lock);
	if (READ_ONCE(wm->state) != ONLINE)
		return -ENODEV;
	if (node->open)
		return -EBUSY;
	node->open = true;
	for (i = 0; i < ARRAY_SIZE(wm->node); i++)
		if (!wm->node[i].open)
			return 0;
	if (!wm->init_end)
		ret = wm_init_end(wm);
	if (ret)
		node->open = false;
	return ret;
}

static int node_release(struct inode *inode, struct file *file)
{
	struct wm_node *node = node_of(file);

	guard(mutex)(&node->wm->lock);
	node->open = false;
	return 0;
}

/* Whether a read has something to return, an error included */
static bool node_readable(struct wm_node *node)
{
	u32 rp, wp;

	return READ_ONCE(node->wm->state) != ONLINE ||
	       ring_get(node->wm, node->id, WM_DL, &rp, &wp) || rp != wp;
}

static ssize_t node_read(struct file *file, char __user *buf, size_t count, loff_t *pos)
{
	struct wm_node *node = node_of(file);
	struct wm *wm = node->wm;
	u32 rp, wp, len, *size;
	void *data;
	int ret;

	if (!(file->f_flags & O_NONBLOCK)) {
		ret = wait_event_interruptible(wm->wait, node_readable(node));
		if (ret)
			return ret;
	}
	guard(mutex)(&node->rx);
	if (READ_ONCE(wm->state) != ONLINE)
		return -EIO;
	ret = ring_get(wm, node->id, WM_DL, &rp, &wp);
	if (ret)
		return ret;
	if (rp == wp)
		return -EAGAIN;
	rmb();	/* the index before the data */
	data = ring_slot(wm, node->id, WM_DL, rp, &size);
	len = READ_ONCE(*size) & 0xffff;
	if (len > wm_channels[node->id].size)
		return -EPROTO;
	if (len > count)
		return -EMSGSIZE;
	if (copy_to_user(buf, data, len))
		return -EFAULT;
	mb();
	WRITE_ONCE(*ring_index(wm, node->id, WM_DL, false),
		   (rp + 1) % wm_channels[node->id].len[WM_DL]);
	return len;
}

static ssize_t node_write(struct file *file, const char __user *buf, size_t count, loff_t *pos)
{
	struct wm_node *node = node_of(file);
	const struct wm_channel *c = &wm_channels[node->id];
	struct wm *wm = node->wm;
	u32 rp, wp, *size;
	void *data;
	u8 *frame;
	int ret;

	if (count < 4 || count > c->size)
		return -EMSGSIZE;
	frame = memdup_user(buf, count);
	if (IS_ERR(frame))
		return PTR_ERR(frame);
	ret = -EINVAL;
	if ((frame[0] & ~SIPC5_FLAGS) != SIPC5_START || frame[1] != c->ch ||
	    (frame[2] | frame[3] << 8) != count)
		goto out;

	scoped_guard(mutex, &node->tx) {
		ret = -EIO;
		if (READ_ONCE(wm->state) != ONLINE || !wm->init_end)
			break;
		ret = ring_get(wm, node->id, WM_UL, &rp, &wp);
		if (ret)
			break;
		ret = -EAGAIN;
		if ((wp + 1) % c->len[WM_UL] == rp)
			break;
		data = ring_slot(wm, node->id, WM_UL, wp, &size);
		memcpy(data, frame, count);
		*size = count;
		mb();
		WRITE_ONCE(*ring_index(wm, node->id, WM_UL, true), (wp + 1) % c->len[WM_UL]);
		send_msg(wm, MSG_SEND);
		ret = count;
	}
out:
	kfree(frame);
	return ret;
}

static __poll_t node_poll(struct file *file, poll_table *table)
{
	struct wm_node *node = node_of(file);

	poll_wait(file, &node->wm->wait, table);
	if (READ_ONCE(node->wm->state) != ONLINE)
		return EPOLLERR | EPOLLHUP;
	return EPOLLOUT | EPOLLWRNORM |
	       (node_readable(node) ? EPOLLIN | EPOLLRDNORM : 0);
}

static const struct file_operations node_fops = {
	.owner = THIS_MODULE,
	.open = node_open,
	.release = node_release,
	.read = node_read,
	.write = node_write,
	.poll = node_poll,
};

/* Sending to the modem sleeps, so packets go through a queue. */
static netdev_tx_t data_xmit(struct sk_buff *skb, struct net_device *ndev)
{
	struct wm *wm = *(struct wm **)netdev_priv(ndev);

	if (READ_ONCE(wm->state) != ONLINE || skb->len > wm_channels[DATA_NORMAL].size) {
		ndev->stats.tx_dropped++;
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}
	skb_queue_tail(&wm->tx, skb);
	if (skb_queue_len(&wm->tx) >= DATA_QUEUE)
		netif_stop_queue(ndev);
	mod_delayed_work(system_wq, &wm->tx_work, 0);
	return NETDEV_TX_OK;
}

static void data_tx_work(struct work_struct *work)
{
	struct wm *wm = container_of(work, struct wm, tx_work.work);
	u32 qlen = wm_channels[DATA_NORMAL].len[WM_UL], rp, wp, *size;
	struct net_device *ndev = wm->ndev;
	struct sk_buff *skb;
	bool sent = false;
	void *data;

	if (READ_ONCE(wm->state) != ONLINE ||
	    ring_get(wm, DATA_NORMAL, WM_UL, &rp, &wp)) {
		skb_queue_purge(&wm->tx);
		return;
	}
	while ((wp + 1) % qlen != rp && (skb = skb_dequeue(&wm->tx))) {
		data = ring_slot(wm, DATA_NORMAL, WM_UL, wp, &size);
		skb_copy_bits(skb, 0, data, skb->len);
		*size = skb->len | DATA_CH << 16;
		wp = (wp + 1) % qlen;
		ndev->stats.tx_packets++;
		ndev->stats.tx_bytes += skb->len;
		dev_consume_skb_any(skb);
		sent = true;
	}
	if (sent) {
		mb();
		WRITE_ONCE(*ring_index(wm, DATA_NORMAL, WM_UL, true), wp);
		send_msg(wm, MSG_SEND);
	}
	if (!skb_queue_empty(&wm->tx))
		mod_delayed_work(system_wq, &wm->tx_work, msecs_to_jiffies(2));
	if (netif_queue_stopped(ndev) && skb_queue_len(&wm->tx) < DATA_QUEUE / 2)
		netif_wake_queue(ndev);
}

static int data_open(struct net_device *ndev)
{
	struct wm *wm = *(struct wm **)netdev_priv(ndev);

	if (READ_ONCE(wm->state) != ONLINE)
		return -ENODEV;
	netif_start_queue(ndev);
	return 0;
}

static int data_stop(struct net_device *ndev)
{
	struct wm *wm = *(struct wm **)netdev_priv(ndev);

	netif_stop_queue(ndev);
	cancel_delayed_work_sync(&wm->tx_work);
	skb_queue_purge(&wm->tx);
	return 0;
}

static const struct net_device_ops data_ops = {
	.ndo_open = data_open,
	.ndo_stop = data_stop,
	.ndo_start_xmit = data_xmit,
};

static void data_setup(struct net_device *ndev)
{
	ndev->netdev_ops = &data_ops;
	ndev->type = ARPHRD_RAWIP;
	ndev->flags = IFF_POINTOPOINT | IFF_NOARP;
	ndev->mtu = ETH_DATA_LEN;
	ndev->min_mtu = ETH_MIN_MTU;
	ndev->max_mtu = ETH_DATA_LEN;
	ndev->tx_queue_len = 100;
}

static int data_register(struct wm *wm)
{
	int ret;

	skb_queue_head_init(&wm->tx);
	INIT_DELAYED_WORK(&wm->tx_work, data_tx_work);
	wm->ndev = alloc_netdev(sizeof(struct wm *), "wwan%d", NET_NAME_ENUM, data_setup);
	if (!wm->ndev)
		return -ENOMEM;
	*(struct wm **)netdev_priv(wm->ndev) = wm;
	SET_NETDEV_DEV(wm->ndev, wm->dev);
	ret = register_netdev(wm->ndev);
	if (ret)
		free_netdev(wm->ndev);
	return ret;
}

static ssize_t state_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct wm *wm = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%s powered=%d cp_status=%#x\n",
			  state_names[READ_ONCE(wm->state)], modem_powered(wm),
			  mbox_read(wm, CP2AP_STATUS));
}
static DEVICE_ATTR_RO(state);
static struct attribute *wm_attrs[] = { &dev_attr_state.attr, NULL };
ATTRIBUTE_GROUPS(wm);

static int wm_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct resource *res;
	struct wm *wm;
	int irq, ret, i;

	wm = devm_kzalloc(dev, sizeof(*wm), GFP_KERNEL);
	if (!wm)
		return -ENOMEM;
	wm->dev = dev;
	mutex_init(&wm->lock);
	mutex_init(&wm->link);
	init_waitqueue_head(&wm->wait);
	INIT_KFIFO(wm->msgs);
	platform_set_drvdata(pdev, wm);

	wm->mbox = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(wm->mbox))
		return PTR_ERR(wm->mbox);
	res = platform_get_resource(pdev, IORESOURCE_MEM, 1);
	if (!res || resource_size(res) != MODEM_SIZE)
		return dev_err_probe(dev, -EINVAL, "unexpected modem memory\n");
	wm->mem = devm_memremap(dev, res->start, MODEM_SIZE, MEMREMAP_WC);
	if (IS_ERR(wm->mem))
		return PTR_ERR(wm->mem);
	wm->ipc = wm->mem + IPC_OFFSET;
	wm->pmu = exynos_get_pmu_regmap_by_phandle(dev->of_node, "samsung,syscon-phandle");
	if (IS_ERR(wm->pmu))
		return dev_err_probe(dev, PTR_ERR(wm->pmu), "no PMU\n");
	wm->hw_rev = devm_gpiod_get_array(dev, "hw-rev", GPIOD_IN);
	if (IS_ERR(wm->hw_rev))
		return dev_err_probe(dev, PTR_ERR(wm->hw_rev), "no board revision\n");

	wm->irq_active = platform_get_irq_byname(pdev, "active");
	if (wm->irq_active < 0)
		return wm->irq_active;
	wm->irq_wdt = platform_get_irq_byname(pdev, "wdog");
	if (wm->irq_wdt < 0)
		return wm->irq_wdt;
	irq = platform_get_irq_byname(pdev, "mbox");
	if (irq < 0)
		return irq;
	ret = devm_request_threaded_irq(dev, wm->irq_active, crash_irq, crash_thread,
					IRQF_NO_AUTOEN, "modem-active", wm);
	if (!ret)
		ret = devm_request_threaded_irq(dev, wm->irq_wdt, crash_irq, crash_thread,
						IRQF_NO_AUTOEN, "modem-wdog", wm);
	if (ret)
		return ret;
	writel(0xffff, wm->mbox + MBOX_INTCR1);
	ret = devm_request_threaded_irq(dev, irq, mbox_irq, mbox_thread, 0, "modem-mbox", wm);
	if (ret)
		return ret;

	ret = data_register(wm);
	if (ret)
		return ret;
	wm->misc.minor = MISC_DYNAMIC_MINOR;
	wm->misc.name = "wisdom-modem";
	wm->misc.fops = &wm_fops;
	wm->misc.mode = 0600;
	wm->misc.parent = dev;
	ret = misc_register(&wm->misc);
	if (ret)
		goto net;
	for (i = 0; i < ARRAY_SIZE(wm->node); i++) {
		struct wm_node *node = &wm->node[i];

		node->wm = wm;
		node->id = wm_nodes[i].id;
		mutex_init(&node->rx);
		mutex_init(&node->tx);
		node->misc.minor = MISC_DYNAMIC_MINOR;
		node->misc.name = wm_nodes[i].name;
		node->misc.fops = &node_fops;
		node->misc.mode = 0600;
		node->misc.parent = dev;
		ret = misc_register(&node->misc);
		if (ret)
			goto unregister;
	}
	return 0;
unregister:
	while (i--)
		misc_deregister(&wm->node[i].misc);
	misc_deregister(&wm->misc);
net:
	unregister_netdev(wm->ndev);
	free_netdev(wm->ndev);
	return ret;
}

static void wm_remove(struct platform_device *pdev)
{
	struct wm *wm = platform_get_drvdata(pdev);
	int i;

	for (i = 0; i < ARRAY_SIZE(wm->node); i++)
		misc_deregister(&wm->node[i].misc);
	misc_deregister(&wm->misc);
	unregister_netdev(wm->ndev);
	free_netdev(wm->ndev);
}

/* As Samsung's reboot notifier does */
static void wm_shutdown(struct platform_device *pdev)
{
	struct wm *wm = platform_get_drvdata(pdev);

	if (READ_ONCE(wm->state) >= BOOTING)
		*(u32 *)(wm->mem + VSS_MAGIC) = 0;
}

static const struct of_device_id wm_of_match[] = {
	{ .compatible = "wisdom,ss310ap" },
	{ }
};
MODULE_DEVICE_TABLE(of, wm_of_match);

static struct platform_driver wm_driver = {
	.probe = wm_probe,
	.remove = wm_remove,
	.shutdown = wm_shutdown,
	.driver = {
		.name = "wisdom-modem",
		.of_match_table = wm_of_match,
		.dev_groups = wm_groups,
		.suppress_bind_attrs = true,
	},
};
module_platform_driver(wm_driver);

MODULE_DESCRIPTION("SM-P205: start the SS310AP modem");
MODULE_LICENSE("GPL");
