// SPDX-License-Identifier: GPL-2.0
/*
 * Triductor / HiSilicon Hi5610 Ethernet MAC/DMA driver (Iskratel Innbox E70)
 */

#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/netdevice.h>
#include <linux/etherdevice.h>
#include <linux/interrupt.h>
#include <linux/dma-mapping.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/of_net.h>
#include <linux/delay.h>
#include <linux/skbuff.h>

#include "hi5610_phy_patch.h"
#define HI_DMA_BUS_OFFSET 0x0UL
#define DRV_NAME "hi5610-eth"

/* Register offsets from DMA base (0x10a70000) */
#define HI_ETH_GLB_CTRL 0x000
#define HI_ETH_INT_STAT 0x004
#define HI_ETH_INT_MASK_BASE 0x01c/* 16 registers: 0x1c .. 0x58 */

#define HI_ETH_RX_BASE(q)       (0x100 + (q) * 0x10)
#define HI_ETH_RX_LEN(q)        (0x104 + (q) * 0x10)
#define HI_ETH_RX_IDX(q)        (0x108 + (q) * 0x10)

#define HI_ETH_DMA_CTRL         0x180
#define HI_ETH_DMA_RX_EN        0x000fffff
#define HI_ETH_CFG_194          0x194

#define HI_ETH_TX_BASE(q)       ((q) == 0 ? 0x200 : (0x250 + ((q) - 1) * 0x10))
#define HI_ETH_TX_LEN(q)        ((q) == 0 ? 0x204 : (0x254 + ((q) - 1) * 0x10))
#define HI_ETH_TX_IDX(q)        ((q) == 0 ? 0x208 : (0x258 + ((q) - 1) * 0x10))

#define HI_NUM_QUEUES           8
#define HI_RX_RING_SIZE         256
#define HI_TX_RING_SIZE         256
#define HI_RX_BUF_SIZE          2260
#define HI_RX_HEADROOM          256

#define DESC_OWN_DMA            BIT(15)
#define DESC_TX_READY           (BIT(15) | BIT(14))
#define DESC_LEN_MASK           0x3fff

struct hi_hw_desc {
__le16 len_flags;
__le16 reserved;
__le32 buf_dma;
__le32 word2;
__le32 word3;
} __packed __aligned(16);

struct hi_rx_ring {
struct hi_hw_desc *desc;
dma_addr_t desc_dma;
struct sk_buff *skb[HI_RX_RING_SIZE];
dma_addr_t buf_dma[HI_RX_RING_SIZE];
unsigned int cur;
};

struct hi_tx_ring {
struct hi_hw_desc *desc;
dma_addr_t desc_dma;
struct sk_buff *skb[HI_TX_RING_SIZE];
dma_addr_t buf_dma[HI_TX_RING_SIZE];
unsigned int head;
unsigned int tail;
unsigned int kick_cnt;
spinlock_t lock;
};

struct hi5610_eth_priv {
struct net_device *ndev;
struct device *dev;
void __iomem *base;
int irq_120;
int irq_121;
struct napi_struct napi;
struct hi_rx_ring rx_ring[HI_NUM_QUEUES];
struct hi_tx_ring tx_ring[HI_NUM_QUEUES];
};

static void __iomem *hi_u0_base;

static void hi_uart_trace(const char *msg)
{
	void __iomem *u0 = hi_u0_base;
	if (!u0)
		return;
	while (*msg) {
		while (!(readl(u0 + 0x14) & 0x20))
			cpu_relax();
		writel(*msg++, u0 + 0x00);
	}
}

static void hi_eth_int_enable(struct hi5610_eth_priv *priv, bool enable)
{
int i;
u32 val;

	for (i = 0; i < 16; i++) {
		u32 reg = HI_ETH_INT_MASK_BASE + i * 4;
		if (enable && i < 8)
			writel(0, priv->base + reg);
		else
			writel(1, priv->base + reg);
	}
}

static void hi_eth_dma_enable(struct hi5610_eth_priv *priv, bool enable)
{
u32 val = readl(priv->base + HI_ETH_DMA_CTRL);

if (enable)
{
		writel(0, priv->base + HI_ETH_GLB_CTRL);
		val |= HI_ETH_DMA_RX_EN;
	}
else
val &= ~HI_ETH_DMA_RX_EN;
writel(val, priv->base + HI_ETH_DMA_CTRL);
}

static void hi_eth_phys_write(phys_addr_t addr, u32 val)
{
    void __iomem *p = ioremap(addr, 4);
    if (p) {
        writel(val, p);
        iounmap(p);
    }
}

static u32 hi_eth_phys_read(phys_addr_t addr)
{
    u32 val = 0;
    void __iomem *p = ioremap(addr, 4);
    if (p) {
        val = readl(p);
        iounmap(p);
    }
    return val;
}

static void hi_cfe_tbl_read(u32 tbl_id, u32 idx, u32 out[4])
{
	u32 cmd = 0;
	cmd |= (idx & 0x1fff);
	cmd |= (tbl_id & 0x7f) << 20;
	cmd |= BIT(31);
	hi_eth_phys_write(0x1120004c, cmd);
	udelay(5);
	out[0] = hi_eth_phys_read(0x11200060);
	out[1] = hi_eth_phys_read(0x11200064);
	out[2] = hi_eth_phys_read(0x11200068);
	out[3] = hi_eth_phys_read(0x1120006c);
}

static void hi_cfe_tbl_write(u32 tbl_id, u32 idx, const u32 in[4])
{
	u32 cmd = 0;
	cmd |= (idx & 0x1fff);
	cmd |= (tbl_id & 0x7f) << 20;
	cmd |= (BIT(31) | BIT(30));
	hi_eth_phys_write(0x11200060, in[0]);
	hi_eth_phys_write(0x11200064, in[1]);
	hi_eth_phys_write(0x11200068, in[2]);
	hi_eth_phys_write(0x1120006c, in[3]);
	hi_eth_phys_write(0x1120004c, cmd);
	udelay(5);
}

static void hi_eth_hiboot_switch_init(struct device *dev)
{
	{
		u32 tid, idx, row[4];
		dev_info(dev, "=== HI-BOOT LIVE STATE BEFORE RESET ===\n");
		dev_info(dev, "MACs: 1408=%08x 1410=%08x 1418=%08x 1420=%08x 1428=%08x 1430=%08x\n",
			 hi_eth_phys_read(0x14080000), hi_eth_phys_read(0x14100000),
			 hi_eth_phys_read(0x14180000), hi_eth_phys_read(0x14200000),
			 hi_eth_phys_read(0x14280000), hi_eth_phys_read(0x14300000));
		dev_info(dev, "10a6: %08x %08x %08x %08x | 1100: %08x %08x\n",
			 hi_eth_phys_read(0x10a60000), hi_eth_phys_read(0x10a60004),
			 hi_eth_phys_read(0x10a60034), hi_eth_phys_read(0x10a60038),
			 hi_eth_phys_read(0x11000000), hi_eth_phys_read(0x11000010));
		dev_info(dev, "1218_100: %08x %08x %08x %08x %08x %08x\n",
			 hi_eth_phys_read(0x12180100), hi_eth_phys_read(0x12180104),
			 hi_eth_phys_read(0x12180108), hi_eth_phys_read(0x1218010c),
			 hi_eth_phys_read(0x12180110), hi_eth_phys_read(0x1218012c));
		for (tid = 0; tid <= 40; tid++) {
			for (idx = 0; idx < 16; idx++) {
				hi_cfe_tbl_read(tid, idx, row);
				if (row[0] || row[1] || row[2] || row[3])
					dev_info(dev, "HIBOOT TBL[%u][%u] = %08x %08x %08x %08x\n",
						 tid, idx, row[0], row[1], row[2], row[3]);
			}
		}
		dev_info(dev, "=== END HI-BOOT LIVE STATE ===\n");
	}
	u32 port, q, r;
	u32 w17[4], w32[4], w34[4], w35[4], w16[4];
	static const u8 pmap[6] = { 0x40, 0x48, 0x50, 0x58, 0x60, 0x68 };

	/* 1. Reset CFE & Switch blocks in CRG (dev 32, 34 -> 0x14880030 bits 0, 2) */
	hi_eth_phys_write(0x14880030, hi_eth_phys_read(0x14880030) & ~(BIT(0) | BIT(2)));
	mdelay(10);
	hi_eth_phys_write(0x14880030, hi_eth_phys_read(0x14880030) | (BIT(0) | BIT(2)));
	mdelay(10);

	/* 2. Init CFE global control (0x11000010 = 0x00010202 for chip_id != 0) */
	hi_eth_phys_write(0x11000010, 0x00010202);

	/* 3. Program CFE port & queue tables for ports 7..13 (exact Hi-Boot 0x15d40 sequence) */
	for (port = 7; port < 14; port++) {
		hi_cfe_tbl_read(17, 0, w17);
		w17[0] = (w17[0] & ~(0x7ffU << 16)) | (0x20U << 16);
		w17[2] = (w17[2] & ~0xfffU) | 0x08U;
		w17[3] = (w17[3] & ~0xfffU) | 0x14U;
		w17[3] = (w17[3] & ~(0x1ffU << 20)) | (0x08U << 20);
		hi_cfe_tbl_write(17, 0, w17);

		hi_cfe_tbl_read(32, port, w32);
		r = (port >= 8 && port <= 13) ? pmap[port - 8] : 0x20;
		w32[0] = (w32[0] & ~0x7f) | (r & 0x7f);
		hi_cfe_tbl_write(32, port, w32);

		for (q = 0; q < 8; q++) {
			u32 idx = 0xc0 + port;
			u32 pq_idx = port * 8 + q;
			u32 reg_q = 0x12440000 + pq_idx * 4;
			u32 val_q;

			hi_cfe_tbl_read(34, idx, w34);
			w34[0] |= 0x1f;
			w34[0] &= ~BIT(13);
			w34[0] &= ~BIT(18);
			hi_cfe_tbl_write(34, idx, w34);

			hi_cfe_tbl_read(34, pq_idx, w34);
			w34[0] = (w34[0] & ~0x1f) | (port & 0x1f);
			w34[0] = (w34[0] & ~(0xf << 14)) | ((q & 0xf) << 14);
			w34[0] |= BIT(13) | BIT(18);
			hi_cfe_tbl_write(34, pq_idx, w34);

			hi_cfe_tbl_read(35, pq_idx, w35);
			w35[0] &= ~0x3ffff;
			w35[0] &= ~BIT(18);
			w35[0] = (w35[0] & ~(0x7f << 19)) | (0x3f << 19);
			hi_cfe_tbl_write(35, pq_idx, w35);

			hi_cfe_tbl_read(16, pq_idx >> 2, w16);
			w16[0] &= ~(0x1fU << ((pq_idx & 3) * 8));
			hi_cfe_tbl_write(16, pq_idx >> 2, w16);

			val_q = hi_eth_phys_read(reg_q);
			val_q = (val_q & ~0xff) | (pq_idx & 0xff) | 0x100;
			hi_eth_phys_write(reg_q, val_q);
		}
	}

	/* 4. Final CFE & Switch enable registers (Hi-Boot 0x16098..0x160f0) */
	hi_eth_phys_write(0x1248011c, 0x00010001);
	hi_eth_phys_write(0x12480120, 0x00010001);
	hi_eth_phys_write(0x12480124, 0x00010001);
	hi_eth_phys_write(0x12480128, 0x00010001);
	hi_eth_phys_write(0x1248012c, 0x00010001);
	hi_eth_phys_write(0x12480130, 0x00010001);
	hi_eth_phys_write(0x12480134, 0x00010001);

	hi_eth_phys_write(0x124c0004, 0x00000080);
	hi_eth_phys_write(0x124c4000, 0x00003f80);
	hi_eth_phys_write(0x124c4004, 0x00000001);
	hi_eth_phys_write(0x124c4008, 0x00000000);
	hi_eth_phys_write(0x124c400c, 0x00000000);
	hi_eth_phys_write(0x12180180, 0x80000003);

	/* 5. Enable port 4 MAC at 0x1428001c (Hi-Boot 0x16604) */
	hi_eth_phys_write(0x1428001c, hi_eth_phys_read(0x1428001c) | 0x1);

	dev_info(dev, "Hi-Boot CFE switch tables applied (11000010=%08x 12180180=%08x 1428001c=%08x)\n",
		 hi_eth_phys_read(0x11000010), hi_eth_phys_read(0x12180180), hi_eth_phys_read(0x1428001c));
}

static void hi_eth_apply_phy_patch(struct device *dev);

static void hi_eth_switch_init(struct hi5610_eth_priv *priv)
{
    u32 v;

    /* 1. hi_kernel_port_clk_set(2) from hi_kport.ko */
    v = hi_eth_phys_read(0x14880034);
    hi_eth_phys_write(0x14880034, v | 0x1);
    mdelay(10);
    v = hi_eth_phys_read(0x14880044);
    v = (v & ~0x2) | 0x8;
    hi_eth_phys_write(0x14880044, v);

    /* 2. Exact switch / iomux / sysctrl writes from S03config.sh */
    hi_eth_phys_write(0x10100178, 0x201);

    /* 3. CFE CPU-port & VLAN 0x8100 init from hi_kernel_sd56xx_init */
    hi_eth_phys_write(0x1128009c, 0x1);
    hi_eth_phys_write(0x112800b4, 0x8100);

    /* 4. hi_kernel_mac_init + hi_kernel_mac_enable across all 6 switch MAC ports */
    {
        static const phys_addr_t mac_bases[6] = {
            0x14080000, 0x14100000, 0x14180000,
            0x14200000, 0x14280000, 0x14300000
        };
        int m;
        for (m = 0; m < 6; m++) {
            phys_addr_t b = mac_bases[m];
            /* GMAC mode (type 0) */
            hi_eth_phys_write(b + 0x08, (hi_eth_phys_read(b + 0x08) & ~0x3) | 0x1);
            hi_eth_phys_write(b + 0x00, hi_eth_phys_read(b + 0x00) | 0x2);
            hi_eth_phys_write(b + 0x14, (hi_eth_phys_read(b + 0x14) & ~0x3fff) | 0x7d0);
            /* XGMAC/SGMAC mode (type 1) */
            hi_eth_phys_write(b + 0x20, (hi_eth_phys_read(b + 0x20) & ~0x3) | 0x1);
            hi_eth_phys_write(b + 0x1c, hi_eth_phys_read(b + 0x1c) | 0x1);
            hi_eth_phys_write(b + 0x100, (hi_eth_phys_read(b + 0x100) & ~0x3fff) | 0x7d0);
        }
        hi_eth_apply_phy_patch(priv->dev);
	dev_info(priv->dev, "Switch MACs enabled: 14080000=%08x 14100000=%08x 14180000=%08x 14200000=%08x 14280000=%08x 14300000=%08x\n",
                 hi_eth_phys_read(0x14080000), hi_eth_phys_read(0x14100000),
                 hi_eth_phys_read(0x14180000), hi_eth_phys_read(0x14200000),
                 hi_eth_phys_read(0x14280000), hi_eth_phys_read(0x14300000));
    }
    dev_info(priv->dev, "Switch/CFE regs: 10a60000=%08x 10a60004=%08x 10a60034=%08x 10a60038=%08x 1128009c=%08x 112800b4=%08x 12080008=%08x 1208000c=%08x\n",
             hi_eth_phys_read(0x10a60000),
             hi_eth_phys_read(0x10a60004),
             hi_eth_phys_read(0x10a60034),
             hi_eth_phys_read(0x10a60038),
             hi_eth_phys_read(0x1128009c),
             hi_eth_phys_read(0x112800b4),
             hi_eth_phys_read(0x12080008),
             hi_eth_phys_read(0x1208000c));
}

static int hi_mdio_wait_ready(void)
{
	int i;
	for (i = 0; i < 2000; i++) {
		u32 st = hi_eth_phys_read(0x14380010);
		if ((st & 0x7) == 0)
			return 0;
		udelay(5);
	}
	return -ETIMEDOUT;
}

static void hi_mdio_write(u32 phy_addr, u32 reg, u16 val)
{
	u32 cmd, st;
	int i;

	hi_mdio_wait_ready();
	cmd = 0x3 | ((phy_addr & 0x1f) << 2) | ((reg & 0x1f) << 7) | ((u32)val << 12);
	hi_eth_phys_write(0x14380004, cmd);

	for (i = 0; i < 2000; i++) {
		st = hi_eth_phys_read(0x14380010);
		if ((st & 0x7) == 0 && (st & 0x18) != 0) {
			hi_eth_phys_write(0x14380010, st);
			return;
		}
		udelay(5);
	}
}

static void hi_mdio_write_exreg(u32 phy_addr, u16 exreg, u16 val)
{
	hi_mdio_write(phy_addr, 30, exreg);
	hi_mdio_write(phy_addr, 29, val);
}

static void hi_eth_apply_phy_patch(struct device *dev)
{
	int i, phy;

	hi_eth_phys_write(0x14380000, 0x1);

	/* Reset PHY blocks (dev 26 & 27 -> 0x1488002c bits 26, 27: 0=reset, 1=run) */
	hi_eth_phys_write(0x1488002c, hi_eth_phys_read(0x1488002c) & ~0x0c000000);
	mdelay(10);
	hi_eth_phys_write(0x1488002c, hi_eth_phys_read(0x1488002c) | 0x0c000000);
	mdelay(10);

	/* Power down internal PHYs 1..5 before patching */
	for (phy = 1; phy <= 5; phy++) {
		hi_mdio_write_exreg(phy, 0, 0x19);
		hi_mdio_write_exreg(phy, 1, 0x40);
	}
	mdelay(10);

	/* Load 9980 PHY microcode entries for chip_id=1 (0x56102110) */
	for (i = 0; i < ARRAY_SIZE(hi5610_phy_patch_v2); i++)
		hi_mdio_write_exreg(1, hi5610_phy_patch_v2[i].reg, hi5610_phy_patch_v2[i].val);

	/* Post-patch init & power up all PHYs 1..5 */
	hi_mdio_write_exreg(0x1, 0x3183, 0x1);
	for (phy = 1; phy <= 5; phy++) {
		hi_mdio_write_exreg(phy, 0, 0x11);
		hi_mdio_write_exreg(phy, 1, 0x40);
		hi_mdio_write_exreg(phy, 0x1e50, 0x41);
	}

	/* RGMII 1000M full-duplex clock & reset release */
	hi_eth_phys_write(0x14000000, 0x0000000d);
	hi_eth_phys_write(0x14880048, hi_eth_phys_read(0x14880048) & ~0x3f0003);
	hi_eth_phys_write(0x14880034, hi_eth_phys_read(0x14880034) & ~0x30);

	dev_info(dev, "PHY patch (%zu words) & RGMII 1000M applied (14380010=%08x)\n",
		 ARRAY_SIZE(hi5610_phy_patch_v2), hi_eth_phys_read(0x14380010));
}

static void hi_eth_hw_init(struct hi5610_eth_priv *priv)
{
	u32 val;
	int i;

	/* Reset ONLY Ethernet DMA (0x14880030 BIT(1)) to zero internal HW ring pointers */
	hi_eth_phys_write(0x14880030, hi_eth_phys_read(0x14880030) & ~BIT(1));
	mdelay(5);
	hi_eth_phys_write(0x14880030, hi_eth_phys_read(0x14880030) | BIT(1));
	mdelay(10);

	hi_eth_dma_enable(priv, false);
	hi_eth_int_enable(priv, false);

	val = readl(priv->base + HI_ETH_GLB_CTRL);
	writel(val & ~BIT(0), priv->base + HI_ETH_GLB_CTRL);
	writel(0x00000000, priv->base + HI_ETH_DMA_CTRL);

	for (i = 0; i < 1000; i++) {
		if (readl(priv->base + 0x14) & BIT(0))
			break;
		udelay(10);
	}

	writel(0x0000ff00, priv->base + 0x10);
	writel(0x00100037, priv->base + 0x240);
	writel(0x00000001, priv->base + 0x14);
	writel(0x0000007d, priv->base + 0x70);
	writel(0x00010001, priv->base + 0x80);
	writel(0x00010001, priv->base + 0x84);
	writel(0x00010001, priv->base + 0x88);
	writel(0x00010001, priv->base + 0x8c);
	writel(0x00005500, priv->base + HI_ETH_CFG_194);
	writel(0x00000077, priv->base + 0x19c);
	writel(0xffffffff, priv->base + 0x08);
	writel(0xffffffff, priv->base + HI_ETH_INT_STAT);
}

static int hi_eth_alloc_rings(struct hi5610_eth_priv *priv)
{
int q, i;

for (q = 0; q < HI_NUM_QUEUES; q++) {
struct hi_rx_ring *ring = &priv->rx_ring[q];

ring->desc = dma_alloc_coherent(priv->dev,
HI_RX_RING_SIZE * sizeof(struct hi_hw_desc),
&ring->desc_dma, GFP_KERNEL);
if (!ring->desc)
return -ENOMEM;

ring->cur = 0;
for (i = 0; i < HI_RX_RING_SIZE; i++) {
struct sk_buff *skb = netdev_alloc_skb(priv->ndev, HI_RX_BUF_SIZE);
dma_addr_t dma;

if (!skb)
return -ENOMEM;

skb_reserve(skb, HI_RX_HEADROOM);
dma = dma_map_single(priv->dev, skb->data,
     HI_RX_BUF_SIZE - HI_RX_HEADROOM,
     DMA_FROM_DEVICE);
if (dma_mapping_error(priv->dev, dma)) {
dev_kfree_skb(skb);
return -ENOMEM;
}

ring->skb[i] = skb;
ring->buf_dma[i] = dma;
ring->desc[i].buf_dma = cpu_to_le32(dma + HI_DMA_BUS_OFFSET);
ring->desc[i].reserved = 0;
ring->desc[i].word2 = 0;
ring->desc[i].word3 = 0;
ring->desc[i].len_flags = cpu_to_le16(DESC_OWN_DMA);
}

writel(ring->desc_dma + HI_DMA_BUS_OFFSET, priv->base + HI_ETH_RX_BASE(q));
writel(8, priv->base + HI_ETH_RX_LEN(q));
writel(HI_RX_RING_SIZE - 1, priv->base + HI_ETH_RX_IDX(q));
}

for (q = 0; q < HI_NUM_QUEUES; q++) {
struct hi_tx_ring *ring = &priv->tx_ring[q];

ring->desc = dma_alloc_coherent(priv->dev,
HI_TX_RING_SIZE * sizeof(struct hi_hw_desc),
&ring->desc_dma, GFP_KERNEL);
if (!ring->desc)
return -ENOMEM;

ring->head = 0;
ring->tail = 0;
ring->kick_cnt = 0;
spin_lock_init(&ring->lock);

writel(ring->desc_dma + HI_DMA_BUS_OFFSET, priv->base + HI_ETH_TX_BASE(q));
writel(8, priv->base + HI_ETH_TX_LEN(q));
writel(0, priv->base + HI_ETH_TX_IDX(q));
}

wmb();
for (q = 0; q < HI_NUM_QUEUES; q++)
writel(HI_RX_RING_SIZE - 1, priv->base + HI_ETH_RX_IDX(q));

return 0;
}

static void hi_eth_tx_reclaim(struct hi5610_eth_priv *priv)
{
struct hi_tx_ring *ring = &priv->tx_ring[0];
unsigned long flags;

spin_lock_irqsave(&ring->lock, flags);
while (ring->tail != ring->head) {
struct hi_hw_desc *d = &ring->desc[ring->tail];
u16 flags_val = le16_to_cpu(d->len_flags);

if (flags_val & DESC_OWN_DMA)
break;

if (ring->skb[ring->tail]) {
dma_unmap_single(priv->dev, ring->buf_dma[ring->tail],
 ring->skb[ring->tail]->len, DMA_TO_DEVICE);
dev_kfree_skb_any(ring->skb[ring->tail]);
ring->skb[ring->tail] = NULL;
}
ring->tail = (ring->tail + 1) % HI_TX_RING_SIZE;
}
spin_unlock_irqrestore(&ring->lock, flags);
}

static netdev_tx_t hi5610_eth_start_xmit(struct sk_buff *skb, struct net_device *ndev)
{
struct hi5610_eth_priv *priv = netdev_priv(ndev);
struct hi_tx_ring *ring = &priv->tx_ring[0];
struct hi_hw_desc *d;
unsigned long flags;
unsigned int next_head;
dma_addr_t dma;
u32 len;

hi_eth_tx_reclaim(priv);

	if (skb_put_padto(skb, ETH_ZLEN))
		return NETDEV_TX_OK;

	len = skb->len;
	dma = dma_map_single(priv->dev, skb->data, len, DMA_TO_DEVICE);
if (dma_mapping_error(priv->dev, dma)) {
dev_kfree_skb_any(skb);
ndev->stats.tx_dropped++;
return NETDEV_TX_OK;
}

spin_lock_irqsave(&ring->lock, flags);
next_head = (ring->head + 1) % HI_TX_RING_SIZE;
if (next_head == ring->tail) {
spin_unlock_irqrestore(&ring->lock, flags);
dma_unmap_single(priv->dev, dma, len, DMA_TO_DEVICE);
return NETDEV_TX_BUSY;
}

d = &ring->desc[ring->head];
ring->skb[ring->head] = skb;
ring->buf_dma[ring->head] = dma;
d->reserved = 0;
d->word2 = 0;
d->word3 = 0;
d->buf_dma = cpu_to_le32(dma + HI_DMA_BUS_OFFSET);
d->len_flags = cpu_to_le16((len & DESC_LEN_MASK) | DESC_TX_READY);

wmb();
ring->head = next_head;
ring->kick_cnt = (ring->kick_cnt + 1) & 0xff;
writel(ring->head, priv->base + HI_ETH_TX_IDX(0));

ndev->stats.tx_packets++;
ndev->stats.tx_bytes += len;
spin_unlock_irqrestore(&ring->lock, flags);

return NETDEV_TX_OK;
}

static void hi_eth_strip_switch_tag(struct sk_buff *skb)
{
/* Stock hi_eth_dev_recv strips 802.1Q 0x8100 switch port tags */
while (skb->len >= 18 &&
       skb->data[12] == 0x81 && skb->data[13] == 0x00) {
memmove(skb->data + 4, skb->data, 12);
skb_pull(skb, 4);
}
}

static int hi5610_eth_poll(struct napi_struct *napi, int budget)
{
	struct hi5610_eth_priv *priv = container_of(napi, struct hi5610_eth_priv, napi);
	struct net_device *ndev = priv->ndev;
	int work_done = 0;
	int q;
	static int poll_guard = 0;

	if (++poll_guard > 30) {
		hi_eth_int_enable(priv, false);
		napi_complete_done(napi, 0);
		dev_warn(priv->dev, "poll guard triggered! INT_STAT=0x%08x\n",
			 readl(priv->base + HI_ETH_INT_STAT));
		return 0;
	}

hi_eth_tx_reclaim(priv);

for (q = 0; q < HI_NUM_QUEUES && work_done < budget; q++) {
struct hi_rx_ring *ring = &priv->rx_ring[q];
int q_done = 0;

while (work_done < budget) {
struct hi_hw_desc *d = &ring->desc[ring->cur];
u16 len_flags = le16_to_cpu(d->len_flags);
struct sk_buff *skb, *new_skb;
dma_addr_t new_dma;
u32 pkt_len;

if (len_flags & DESC_OWN_DMA)
				break;
			if (poll_guard <= 5)
				dev_info(priv->dev, "RX desc q=%d cur=%d len_flags=0x%04x\n",
					 q, ring->cur, len_flags);

pkt_len = len_flags & DESC_LEN_MASK;
skb = ring->skb[ring->cur];

new_skb = netdev_alloc_skb(ndev, HI_RX_BUF_SIZE);
if (!new_skb) {
ndev->stats.rx_dropped++;
break;
}
skb_reserve(new_skb, HI_RX_HEADROOM);
new_dma = dma_map_single(priv->dev, new_skb->data,
 HI_RX_BUF_SIZE - HI_RX_HEADROOM,
 DMA_FROM_DEVICE);
if (dma_mapping_error(priv->dev, new_dma)) {
dev_kfree_skb(new_skb);
ndev->stats.rx_dropped++;
break;
}

dma_unmap_single(priv->dev, ring->buf_dma[ring->cur],
 HI_RX_BUF_SIZE - HI_RX_HEADROOM,
 DMA_FROM_DEVICE);

if (pkt_len == 0)
				break;
			if (pkt_len >= ETH_HLEN && pkt_len <= 2000) {
skb_put(skb, pkt_len);
hi_eth_strip_switch_tag(skb);
skb->protocol = eth_type_trans(skb, ndev);
hi_uart_trace("[P2]");
			napi_gro_receive(napi, skb);
ndev->stats.rx_packets++;
ndev->stats.rx_bytes += pkt_len;
} else {
dev_kfree_skb(skb);
ndev->stats.rx_errors++;
}

ring->skb[ring->cur] = new_skb;
ring->buf_dma[ring->cur] = new_dma;
d->buf_dma = cpu_to_le32(new_dma + HI_DMA_BUS_OFFSET);
d->reserved = 0;
d->word2 = 0;
d->word3 = 0;
d->len_flags = cpu_to_le16(DESC_OWN_DMA);

ring->cur = (ring->cur + 1) % HI_RX_RING_SIZE;
work_done++;
q_done++;
}

		if (q_done > 0) {
			wmb();
			writel((ring->cur + HI_RX_RING_SIZE - 1) % HI_RX_RING_SIZE,
			       priv->base + HI_ETH_RX_IDX(q));
		}
	}

	if (work_done < budget) {
		u32 st = readl(priv->base + HI_ETH_INT_STAT);
		if (st) {
			writel(st, priv->base + HI_ETH_INT_STAT);
			writel(0, priv->base + HI_ETH_INT_STAT);
		}
		napi_complete_done(napi, work_done);
		hi_eth_int_enable(priv, true);
	}

return work_done;
}

static irqreturn_t hi5610_eth_irq(int irq, void *dev_id)
{
	struct hi5610_eth_priv *priv = dev_id;
	u32 stat = readl(priv->base + HI_ETH_INT_STAT);
	static int total_irq = 0;

	if (!stat)
		return IRQ_NONE;

	++total_irq;
	if (total_irq <= 10) {
		char buf[32];
		snprintf(buf, sizeof(buf), "[IRQ:%x]", stat);
		hi_uart_trace(buf);
	}
	if (total_irq > 50) {
		hi_eth_int_enable(priv, false);
		disable_irq_nosync(irq);
		hi_uart_trace("[IRQ_OFF]");
		return IRQ_HANDLED;
	}

	writel(stat, priv->base + HI_ETH_INT_STAT);
	writel(0, priv->base + HI_ETH_INT_STAT);

	if (!(stat & 0xff))
		return IRQ_HANDLED;

	hi_eth_int_enable(priv, false);
	if (napi_schedule_prep(&priv->napi))
		__napi_schedule(&priv->napi);
	return IRQ_HANDLED;
}

static int hi5610_eth_open(struct net_device *ndev)
{
struct hi5610_eth_priv *priv = netdev_priv(ndev);

napi_enable(&priv->napi);
hi_eth_int_enable(priv, true);
hi_eth_dma_enable(priv, true);
netif_start_queue(ndev);
netif_carrier_on(ndev);
dev_info(priv->dev, "eth0 opened: DMA_CTRL=0x%08x INT_STAT=0x%08x\n",
readl(priv->base + HI_ETH_DMA_CTRL),
readl(priv->base + HI_ETH_INT_STAT));
return 0;
}
static int hi5610_eth_stop(struct net_device *ndev)
{
struct hi5610_eth_priv *priv = netdev_priv(ndev);
netif_carrier_off(ndev);
netif_stop_queue(ndev);
hi_eth_dma_enable(priv, false);
hi_eth_int_enable(priv, false);
napi_disable(&priv->napi);
return 0;
}
static const struct net_device_ops hi5610_eth_netdev_ops = {
.ndo_open= hi5610_eth_open,
.ndo_stop= hi5610_eth_stop,
.ndo_start_xmit= hi5610_eth_start_xmit,
.ndo_set_mac_address= eth_mac_addr,
.ndo_validate_addr= eth_validate_addr,
};
static int hi5610_eth_probe(struct platform_device *pdev)
{
	struct hi5610_eth_priv *priv;
	struct net_device *ndev;
	int ret;

	ndev = alloc_etherdev(sizeof(*priv));
	if (!ndev)
		return -ENOMEM;

	SET_NETDEV_DEV(ndev, &pdev->dev);
	priv = netdev_priv(ndev);
	priv->ndev = ndev;
	priv->dev = &pdev->dev;
	platform_set_drvdata(pdev, ndev);

	priv->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(priv->base)) {
		ret = PTR_ERR(priv->base);
		goto err_free_netdev;
	}

	priv->irq_120 = platform_get_irq(pdev, 0);
	priv->irq_121 = platform_get_irq(pdev, 1);
	if (priv->irq_120 < 0 || priv->irq_121 < 0) {
		ret = -ENODEV;
		goto err_free_netdev;
	}

	ret = dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(32));
	if (ret)
		goto err_free_netdev;

	of_get_ethdev_address(pdev->dev.of_node, ndev);
	if (!is_valid_ether_addr(ndev->dev_addr)) {
		u8 hiboot_mac[6] = { 0x00, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e };
		eth_hw_addr_set(ndev, hiboot_mac);
	}

	ndev->netdev_ops = &hi5610_eth_netdev_ops;
	netif_napi_add(ndev, &priv->napi, hi5610_eth_poll);

	/* Preserve working Hi-Boot PHY & CFE switch setup! */
	hi_eth_hw_init(priv);

	ret = hi_eth_alloc_rings(priv);
	if (ret)
		goto err_free_netdev;

	ret = devm_request_irq(&pdev->dev, priv->irq_120, hi5610_eth_irq,
			       IRQF_SHARED, "hi5610-eth-rx0", priv);
	if (ret)
		goto err_free_netdev;

	ret = devm_request_irq(&pdev->dev, priv->irq_121, hi5610_eth_irq,
			       IRQF_SHARED, "hi5610-eth-rx1", priv);
	if (ret)
		goto err_free_netdev;

	ret = register_netdev(ndev);
	if (ret)
		goto err_free_netdev;

	hi_u0_base = ioremap(0x1010f000, 0x20);
	dev_info(&pdev->dev, "Hi5610 Ethernet initialized (MAC %pM)\n", ndev->dev_addr);
	return 0;

err_free_netdev:
	free_netdev(ndev);
	return ret;
}
static void hi5610_eth_remove(struct platform_device *pdev)
{
struct net_device *ndev = platform_get_drvdata(pdev);
unregister_netdev(ndev);
free_netdev(ndev);
}
static const struct of_device_id hi5610_eth_of_match[] = {
{ .compatible = "hisilicon,hi5610-eth" },
{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, hi5610_eth_of_match);
static struct platform_driver hi5610_eth_driver = {
.probe= hi5610_eth_probe,
.remove_new = hi5610_eth_remove,
.driver= {
.name = DRV_NAME,
.of_match_table = hi5610_eth_of_match,
},
};
module_platform_driver(hi5610_eth_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("HiSilicon Hi5610 Ethernet driver");
