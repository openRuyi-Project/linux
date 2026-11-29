// SPDX-License-Identifier: GPL-2.0-only
/*
 * SpacemiT K3 Innosilicon DisplayPort PHY driver.
 *
 * Copyright (C) 2025-2026 SpacemiT Co., Ltd.
 */

#include <linux/bitfield.h>
#include <linux/bitops.h>
#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/iopoll.h>
#include <linux/math.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/phy/phy.h>
#include <linux/phy/phy-dp.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/units.h>

/* Offsets are into the parent controller's MMIO window */
#define DPTX_PHY_CTRL			0x0100
#define DPTX_PHY_CTRL_XMIT_EN		GENMASK(20, 17)
#define DPTX_PHY_CTRL_NUM_LANES		GENMASK(6, 5)
#define DPTX_PHY_CTRL_RATE		GENMASK(1, 0)

/* One 6-bit slot per lane; only the low 4 bits of each slot are used. */
#define DPTX_PHY_LANE_TRIM		0x0104
#define DPTX_PHY_LANE_BITS_PER		6
#define DPTX_PHY_LANE_PREEMP		GENMASK(1, 0)	/* within a lane slot */
#define DPTX_PHY_LANE_VSWING		GENMASK(3, 2)

/* MPLL is the link PLL (lane rate) */
#define DPTX_ANA_MPLL			0x0180
#define DPTX_ANA_MPLL_FBDIV_LBIT	GENMASK(31, 24)
#define DPTX_ANA_MPLL_FBDIV_HBIT	GENMASK(19, 16)
#define DPTX_ANA_MPLL_PREDIV		GENMASK(13, 8)
#define DPTX_ANA_MPLL_LOCKED		BIT(7)
#define DPTX_ANA_MPLL_DACPD		BIT(5)
#define DPTX_ANA_MPLL_DSMPD		BIT(4)
#define DPTX_ANA_MPLL_PD		BIT(0)

#define DPTX_ANA_MPLL_FRAC		0x0184
#define DPTX_ANA_MPLL_FRAC_LBIT		GENMASK(23, 16)
#define DPTX_ANA_MPLL_FRAC_MBIT		GENMASK(15, 8)
#define DPTX_ANA_MPLL_FRAC_HBIT		GENMASK(7, 0)

#define DPTX_ANA_MPLL_DIV		0x0188
#define DPTX_ANA_MPLL_VCOCLK_DIV8_EN	BIT(16)
#define DPTX_ANA_MPLL_POSTDIVEN		BIT(11)
#define DPTX_ANA_MPLL_POSTDIV		GENMASK(10, 8)

/* PREPLL is the pixel PLL exposed as a clock. */
#define DPTX_ANA_PREPLL			0x0190
#define DPTX_ANA_PREPLL_FBDIV2_LBIT	GENMASK(31, 24)
#define DPTX_ANA_PREPLL_FBDIV2_HBIT	GENMASK(19, 16)
#define DPTX_ANA_PREPLL_PREDIV		GENMASK(13, 8)
#define DPTX_ANA_PREPLL_LOCKED		BIT(7)
#define DPTX_ANA_PREPLL_DACPD		BIT(5)
#define DPTX_ANA_PREPLL_DSMPD		BIT(4)
#define DPTX_ANA_PREPLL_PCLK_NORMAL	BIT(1)
#define DPTX_ANA_PREPLL_PD		BIT(0)

#define DPTX_ANA_PREPLL_DIV		0x0194
#define DPTX_ANA_PREPLL_PRECLK_DIVM	GENMASK(17, 16)
#define DPTX_ANA_PREPLL_PRECLK_DIVAUX	GENMASK(12, 8)

#define DPTX_ANA_PREPLL_CTRL		0x0198
#define DPTX_ANA_PREPLL_PCLKDIV5_EN	BIT(31)
#define DPTX_ANA_PREPLL_PCLK_DIVAUX	GENMASK(28, 24)
#define DPTX_ANA_PREPLL_LOCK_BYPEN	BIT(17)
#define DPTX_ANA_PREPLL_HDMI_EN		BIT(9)
#define DPTX_ANA_PREPLL_DP_EN		BIT(8)

#define DPTX_ANA_PREPLL_FRAC		0x019c
#define DPTX_ANA_PREPLL_FRAC2_LBIT	GENMASK(23, 16)
#define DPTX_ANA_PREPLL_FRAC2_MBIT	GENMASK(15, 8)
#define DPTX_ANA_PREPLL_FRAC2_HBIT	GENMASK(7, 0)

#define DPTX_ANA_TX_CTRL		0x01a0
#define DPTX_ANA_MPLL_CLKDIV_16M	GENMASK(13, 8)

#define DPTX_ANA_TX_ENABLE		0x01a4
#define DPTX_ANA_TX_ISEL_DRV_D3		GENMASK(31, 28)
#define DPTX_ANA_TX_ISEL_DRV_D2		GENMASK(27, 24)
#define DPTX_ANA_TX_EN_LDO_D3		BIT(11)
#define DPTX_ANA_TX_EN_LDO_D2		BIT(10)
#define DPTX_ANA_TX_EN_LDO_D1		BIT(9)
#define DPTX_ANA_TX_EN_LDO_D0		BIT(8)
#define DPTX_ANA_TX_EN_DRV_D3		BIT(3)
#define DPTX_ANA_TX_EN_DRV_D2		BIT(2)
#define DPTX_ANA_TX_EN_DRV_D1		BIT(1)
#define DPTX_ANA_TX_EN_DRV_D0		BIT(0)

#define DPTX_ANA_TX_CTRL1		0x01a8
#define DPTX_ANA_TX_MAINSEL_D2		GENMASK(28, 24)
#define DPTX_ANA_TX_MAINSEL_D3		GENMASK(20, 16)
#define DPTX_ANA_TX_ISEL_DRV_D1		GENMASK(7, 4)
#define DPTX_ANA_TX_ISEL_DRV_D0		GENMASK(3, 0)

#define DPTX_ANA_TX_CTRL2		0x01ac
#define DPTX_ANA_TX_POSTSEL_D1		GENMASK(31, 28)
#define DPTX_ANA_TX_POSTSEL_D0		GENMASK(27, 24)
#define DPTX_ANA_TX_POSTSEL_D3		GENMASK(23, 20)
#define DPTX_ANA_TX_POSTSEL_D2		GENMASK(19, 16)
#define DPTX_ANA_TX_MAINSEL_D0		GENMASK(12, 8)
#define DPTX_ANA_TX_MAINSEL_D1		GENMASK(4, 0)

#define DPTX_ANA_TX_CTRL3		0x01b0
#define DPTX_ANA_TX_EN_P2S_D3		BIT(31)
#define DPTX_ANA_TX_EN_P2S_D2		BIT(30)
#define DPTX_ANA_TX_EN_P2S_D1		BIT(29)
#define DPTX_ANA_TX_EN_P2S_D0		BIT(28)
#define DPTX_ANA_TX_MODE_D3		BIT(27)
#define DPTX_ANA_TX_MODE_D2		BIT(26)
#define DPTX_ANA_TX_MODE_D1		BIT(25)
#define DPTX_ANA_TX_MODE_D0		BIT(24)
#define DPTX_ANA_TX_PRESEL_D1		GENMASK(14, 12)
#define DPTX_ANA_TX_PRESEL_D0		GENMASK(10, 8)
#define DPTX_ANA_TX_PRESEL_D3		GENMASK(6, 4)
#define DPTX_ANA_TX_PRESEL_D2		GENMASK(2, 0)

#define DPTX_ANA_TX_CTRL6		0x01bc
#define DPTX_ANA_BG_EN			BIT(2)

#define DPTX_ANA_TX_CTRL7		0x01c0
#define DPTX_ANA_BG_EN_RCAL		BIT(27)
#define DPTX_ANA_BG_RCAL_SEL		GENMASK(26, 25)
#define DPTX_ANA_RTCAL_FREQDIV_LBIT	GENMASK(23, 16)
#define DPTX_ANA_RTCAL_BYPASS		BIT(15)
#define DPTX_ANA_RTCAL_FREQDIV_HBIT	GENMASK(14, 8)

#define DPTX_ANA_TX_CTRL8		0x01c4
#define DPTX_ANA_TX_RTM_D3		GENMASK(29, 24)
#define DPTX_ANA_TX_RTM_D2		GENMASK(21, 16)
#define DPTX_ANA_TX_RTM_D1		GENMASK(13, 8)
#define DPTX_ANA_TX_RTM_D0		GENMASK(5, 0)

#define DPTX_ANA_TX_AUX_CTRL		0x01d0
#define DPTX_ANA_TX_AUX_RX_VSEL		GENMASK(13, 12)

#define DPTX_ANA_LANE_EMPH		0x01dc
#define DPTX_ANA_TX_POSTSEL_PRE_D3	GENMASK(23, 20)
#define DPTX_ANA_TX_POSTSEL_PRE_D2	GENMASK(19, 16)
#define DPTX_ANA_TX_POSTSEL_PRE_D1	GENMASK(15, 12)
#define DPTX_ANA_TX_POSTSEL_PRE_D0	GENMASK(11, 8)
#define DPTX_ANA_TX_MODE_DE_D3		BIT(7)
#define DPTX_ANA_TX_MODE_DE_D2		BIT(6)
#define DPTX_ANA_TX_MODE_DE_D1		BIT(5)
#define DPTX_ANA_TX_MODE_DE_D0		BIT(4)
#define DPTX_ANA_TX_MODE_PRE_D3		BIT(3)
#define DPTX_ANA_TX_MODE_PRE_D2		BIT(2)
#define DPTX_ANA_TX_MODE_PRE_D1		BIT(1)
#define DPTX_ANA_TX_MODE_PRE_D0		BIT(0)

/* PRECLK_DIVM register value -> divide factor */
static const u8 k3_inno_dp_divm_factors[] = { 1, 2, 3, 5 };

/* The MPLL settings are only valid for this reference rate */
#define DPTX_REF_CLK_HZ			(24 * HZ_PER_MHZ)

#define DPTX_VCO_MIN_KHZ		1000000
#define DPTX_VCO_MAX_KHZ		3000000
/* fbdiv is 12 bits (FBDIV2_HBIT:FBDIV2_LBIT), frac is 24. */
#define DPTX_PLL_FBDIV_MAX		(BIT(12) - 1)
#define DPTX_PLL_FRAC_MOD		BIT(24)
#define DPTX_PLL_ERR_TOLERANCE		10

struct k3_inno_dp_phy {
	struct device	*dev;
	struct regmap	*regmap;
	struct phy	*phy;
	u8		lanes;		/* tracks last set_lanes */

	struct clk_hw	pxclk_hw;	/* the PREPLL's pixel clock */
	unsigned long	pxclk_rate;	/* last programmed PREPLL rate */
	u32		ref_clk_khz;	/* PLL reference */
};

static int k3_inno_dp_phy_wait_mpll_lock(struct k3_inno_dp_phy *p)
{
	u32 val;

	return regmap_read_poll_timeout(p->regmap, DPTX_ANA_MPLL, val,
					val & DPTX_ANA_MPLL_LOCKED,
					2000, 10 * 1000);
}

static int k3_inno_dp_phy_power_on(struct phy *phy)
{
	struct k3_inno_dp_phy *p = phy_get_drvdata(phy);
	u32 lane_en;
	u32 val;
	int ret;

	/* One transmit enable bit per lane; all four until a count is set. */
	lane_en = GENMASK((p->lanes ?: 4) - 1, 0);

	ret = regmap_write_bits(p->regmap, DPTX_ANA_MPLL, DPTX_ANA_MPLL_PD, 0);
	if (ret)
		return ret;

	/* The pixel PLL may only be started once the MPLL has locked. */
	ret = k3_inno_dp_phy_wait_mpll_lock(p);
	if (ret) {
		dev_err(p->dev,
			"DP PHY core PLL not locked, pixel PLL not started\n");
		goto err_power_down;
	}

	ret = regmap_write_bits(p->regmap, DPTX_ANA_PREPLL,
				DPTX_ANA_PREPLL_PD, 0);
	if (ret)
		return ret;
	usleep_range(2000, 4000);

	ret = regmap_write_bits(p->regmap, DPTX_PHY_CTRL,
				DPTX_PHY_CTRL_XMIT_EN,
				FIELD_PREP(DPTX_PHY_CTRL_XMIT_EN, lane_en));
	if (ret)
		goto err_power_down;
	usleep_range(2000, 4000);

	ret = k3_inno_dp_phy_wait_mpll_lock(p);
	if (ret) {
		dev_err(p->dev, "DP PHY core PLL lock timed out\n");
		goto err_power_down;
	}

	ret = regmap_read_poll_timeout(p->regmap, DPTX_ANA_PREPLL, val,
				       val & DPTX_ANA_PREPLL_LOCKED,
				       2000, 10 * 1000);
	if (ret) {
		dev_err(p->dev, "DP PHY pixel PLL lock timed out\n");
		goto err_power_down;
	}

	return 0;

	/*
	 * The PHY core does not call power_off after a failed power_on, so
	 * park what power_off parks. Not the MPLL: see power_off.
	 */
err_power_down:
	regmap_write_bits(p->regmap, DPTX_PHY_CTRL, DPTX_PHY_CTRL_XMIT_EN, 0);
	regmap_write_bits(p->regmap, DPTX_ANA_PREPLL, DPTX_ANA_PREPLL_PD,
			  DPTX_ANA_PREPLL_PD);
	return ret;
}

/*
 * Asymmetric with power_on on purpose: the MPLL stays up because it also
 * feeds the 16 MHz AUX reference (DPTX_ANA_MPLL_CLKDIV_16M), and AUX must
 * keep working while the link is down (EDID, DPCD, panel detection).
 */
static int k3_inno_dp_phy_power_off(struct phy *phy)
{
	struct k3_inno_dp_phy *p = phy_get_drvdata(phy);

	regmap_write_bits(p->regmap, DPTX_PHY_CTRL, DPTX_PHY_CTRL_XMIT_EN, 0);
	usleep_range(2000, 4000);

	regmap_write_bits(p->regmap, DPTX_ANA_PREPLL, DPTX_ANA_PREPLL_PD,
			  DPTX_ANA_PREPLL_PD);
	usleep_range(2000, 4000);

	return 0;
}

/* Bandgap and lane supplies back on after exit. */
static int k3_inno_dp_phy_init(struct phy *phy)
{
	struct k3_inno_dp_phy *p = phy_get_drvdata(phy);
	struct regmap *rm = p->regmap;
	int ret;

	ret = regmap_set_bits(rm, DPTX_ANA_TX_CTRL6, DPTX_ANA_BG_EN);
	if (ret)
		return ret;

	ret = regmap_set_bits(rm, DPTX_ANA_TX_ENABLE,
			      DPTX_ANA_TX_EN_LDO_D3 | DPTX_ANA_TX_EN_LDO_D2 |
			      DPTX_ANA_TX_EN_LDO_D1 | DPTX_ANA_TX_EN_LDO_D0 |
			      DPTX_ANA_TX_EN_DRV_D3 | DPTX_ANA_TX_EN_DRV_D2 |
			      DPTX_ANA_TX_EN_DRV_D1 | DPTX_ANA_TX_EN_DRV_D0);
	if (ret)
		return ret;

	return regmap_set_bits(rm, DPTX_ANA_TX_CTRL3,
			       DPTX_ANA_TX_EN_P2S_D3 | DPTX_ANA_TX_EN_P2S_D2 |
			       DPTX_ANA_TX_EN_P2S_D1 | DPTX_ANA_TX_EN_P2S_D0);
}

static int k3_inno_dp_phy_exit(struct phy *phy)
{
	struct k3_inno_dp_phy *p = phy_get_drvdata(phy);
	struct regmap *rm = p->regmap;

	regmap_write_bits(rm, DPTX_PHY_CTRL, DPTX_PHY_CTRL_XMIT_EN, 0);

	regmap_write_bits(rm, DPTX_ANA_TX_ENABLE, DPTX_ANA_TX_EN_LDO_D0,
			  FIELD_PREP(DPTX_ANA_TX_EN_LDO_D0, 0));
	regmap_write_bits(rm, DPTX_ANA_TX_ENABLE, DPTX_ANA_TX_EN_LDO_D1,
			  FIELD_PREP(DPTX_ANA_TX_EN_LDO_D1, 0));
	regmap_write_bits(rm, DPTX_ANA_TX_ENABLE, DPTX_ANA_TX_EN_LDO_D2,
			  FIELD_PREP(DPTX_ANA_TX_EN_LDO_D2, 0));
	regmap_write_bits(rm, DPTX_ANA_TX_ENABLE, DPTX_ANA_TX_EN_LDO_D3,
			  FIELD_PREP(DPTX_ANA_TX_EN_LDO_D3, 0));

	regmap_write_bits(rm, DPTX_ANA_TX_ENABLE, DPTX_ANA_TX_EN_DRV_D0,
			  FIELD_PREP(DPTX_ANA_TX_EN_DRV_D0, 0));
	regmap_write_bits(rm, DPTX_ANA_TX_ENABLE, DPTX_ANA_TX_EN_DRV_D1,
			  FIELD_PREP(DPTX_ANA_TX_EN_DRV_D1, 0));
	regmap_write_bits(rm, DPTX_ANA_TX_ENABLE, DPTX_ANA_TX_EN_DRV_D2,
			  FIELD_PREP(DPTX_ANA_TX_EN_DRV_D2, 0));
	regmap_write_bits(rm, DPTX_ANA_TX_ENABLE, DPTX_ANA_TX_EN_DRV_D3,
			  FIELD_PREP(DPTX_ANA_TX_EN_DRV_D3, 0));

	regmap_write_bits(rm, DPTX_ANA_TX_CTRL3, DPTX_ANA_TX_EN_P2S_D0,
			  FIELD_PREP(DPTX_ANA_TX_EN_P2S_D0, 0));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL3, DPTX_ANA_TX_EN_P2S_D1,
			  FIELD_PREP(DPTX_ANA_TX_EN_P2S_D1, 0));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL3, DPTX_ANA_TX_EN_P2S_D2,
			  FIELD_PREP(DPTX_ANA_TX_EN_P2S_D2, 0));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL3, DPTX_ANA_TX_EN_P2S_D3,
			  FIELD_PREP(DPTX_ANA_TX_EN_P2S_D3, 0));

	regmap_write_bits(rm, DPTX_ANA_TX_CTRL6, DPTX_ANA_BG_EN,
			  FIELD_PREP(DPTX_ANA_BG_EN, 0));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL7, DPTX_ANA_BG_EN_RCAL,
			  FIELD_PREP(DPTX_ANA_BG_EN_RCAL, 0));

	regmap_write_bits(rm, DPTX_ANA_MPLL, DPTX_ANA_MPLL_PD,
			  DPTX_ANA_MPLL_PD);
	regmap_write_bits(rm, DPTX_ANA_PREPLL, DPTX_ANA_PREPLL_PD,
			  DPTX_ANA_PREPLL_PD);

	return 0;
}

/* Lanes off and both PLLs down, for the controller to reset the block. */
static int k3_inno_dp_phy_reset(struct phy *phy)
{
	struct k3_inno_dp_phy *p = phy_get_drvdata(phy);
	struct regmap *rm = p->regmap;

	regmap_write_bits(rm, DPTX_PHY_CTRL, DPTX_PHY_CTRL_XMIT_EN, 0);
	usleep_range(2000, 4000);

	regmap_write_bits(rm, DPTX_ANA_MPLL, DPTX_ANA_MPLL_PD,
			  DPTX_ANA_MPLL_PD);
	regmap_write_bits(rm, DPTX_ANA_PREPLL, DPTX_ANA_PREPLL_PD,
			  DPTX_ANA_PREPLL_PD);
	usleep_range(2000, 4000);

	return 0;
}

static int k3_inno_dp_phy_set_lanes(struct k3_inno_dp_phy *p, u8 lanes)
{
	u32 val;
	int ret;

	switch (lanes) {
	case 1:
		val = 0;
		break;
	case 2:
		val = 1;
		break;
	case 4:
		val = 2;
		break;
	default:
		return -EINVAL;
	}

	ret = regmap_write_bits(p->regmap, DPTX_PHY_CTRL,
				DPTX_PHY_CTRL_NUM_LANES,
				FIELD_PREP(DPTX_PHY_CTRL_NUM_LANES, val));
	if (ret)
		return ret;

	p->lanes = lanes;
	return 0;
}

struct k3_inno_dp_mpll_cfg {
	unsigned int link_rate;		/* Mbps per lane */
	u8 prediv;
	u16 fbdiv;
	u32 frac;
	u8 postdiv;
	u8 postdiv_en;
	u8 frac_pd;
	u8 vcoclk_div8_en;
	u8 clk_16mdiv;
};

static const struct k3_inno_dp_mpll_cfg k3_inno_dp_mpll_cfgs[] = {
	{
		.link_rate	= 1620,
		.prediv		= 0x02,
		.fbdiv		= 0x87,
		.frac		= 0,
		.postdiv	= 0,
		.postdiv_en	= 1,
		.frac_pd	= 0x3,
		.vcoclk_div8_en	= 1,
		.clk_16mdiv	= 12,
	}, {
		.link_rate	= 2700,
		.prediv		= 0x02,
		.fbdiv		= 0xe1,
		.frac		= 0,
		.postdiv	= 0,
		.postdiv_en	= 1,
		.frac_pd	= 0x3,
		.vcoclk_div8_en	= 1,
		.clk_16mdiv	= 21,
	}, {
		.link_rate	= 5400,
		.prediv		= 0x02,
		.fbdiv		= 0xe1,
		.frac		= 0,
		.postdiv	= 0,
		.postdiv_en	= 0,
		.frac_pd	= 0x3,
		.vcoclk_div8_en	= 0,
		.clk_16mdiv	= 42,
	},
};

static void k3_inno_dp_phy_program_mpll(struct k3_inno_dp_phy *p,
					const struct k3_inno_dp_mpll_cfg *cfg)
{
	struct regmap *rm = p->regmap;

	/*
	 * Shared with an unwired HDMI path: select DP first, otherwise the
	 * PLLs still lock but nothing reaches the lanes and AUX times out.
	 */
	regmap_write_bits(rm, DPTX_ANA_PREPLL_CTRL, DPTX_ANA_PREPLL_DP_EN,
			  DPTX_ANA_PREPLL_DP_EN);
	regmap_write_bits(rm, DPTX_ANA_PREPLL_CTRL, DPTX_ANA_PREPLL_HDMI_EN, 0);

	regmap_write_bits(rm, DPTX_ANA_MPLL, DPTX_ANA_MPLL_PD,
			  FIELD_PREP(DPTX_ANA_MPLL_PD, 1));
	usleep_range(2000, 4000);

	regmap_write_bits(rm, DPTX_ANA_MPLL, DPTX_ANA_MPLL_PREDIV,
			  FIELD_PREP(DPTX_ANA_MPLL_PREDIV, cfg->prediv));
	regmap_write_bits(rm, DPTX_ANA_MPLL, DPTX_ANA_MPLL_FBDIV_LBIT,
			  FIELD_PREP(DPTX_ANA_MPLL_FBDIV_LBIT, cfg->fbdiv & 0xff));
	regmap_write_bits(rm, DPTX_ANA_MPLL, DPTX_ANA_MPLL_FBDIV_HBIT,
			  FIELD_PREP(DPTX_ANA_MPLL_FBDIV_HBIT, (cfg->fbdiv >> 8) & 0xf));
	regmap_write_bits(rm, DPTX_ANA_MPLL, DPTX_ANA_MPLL_DACPD,
			  FIELD_PREP(DPTX_ANA_MPLL_DACPD, (cfg->frac_pd >> 1) & 0x1));
	regmap_write_bits(rm, DPTX_ANA_MPLL, DPTX_ANA_MPLL_DSMPD,
			  FIELD_PREP(DPTX_ANA_MPLL_DSMPD, cfg->frac_pd & 0x1));

	regmap_write_bits(rm, DPTX_ANA_MPLL_FRAC, DPTX_ANA_MPLL_FRAC_LBIT,
			  FIELD_PREP(DPTX_ANA_MPLL_FRAC_LBIT, cfg->frac & 0xff));
	regmap_write_bits(rm, DPTX_ANA_MPLL_FRAC, DPTX_ANA_MPLL_FRAC_MBIT,
			  FIELD_PREP(DPTX_ANA_MPLL_FRAC_MBIT, (cfg->frac >> 8) & 0xff));
	regmap_write_bits(rm, DPTX_ANA_MPLL_FRAC, DPTX_ANA_MPLL_FRAC_HBIT,
			  FIELD_PREP(DPTX_ANA_MPLL_FRAC_HBIT, (cfg->frac >> 16) & 0xff));

	regmap_write_bits(rm, DPTX_ANA_MPLL_DIV, DPTX_ANA_MPLL_POSTDIV,
			  FIELD_PREP(DPTX_ANA_MPLL_POSTDIV, cfg->postdiv));
	regmap_write_bits(rm, DPTX_ANA_MPLL_DIV, DPTX_ANA_MPLL_POSTDIVEN,
			  FIELD_PREP(DPTX_ANA_MPLL_POSTDIVEN, cfg->postdiv_en));
	regmap_write_bits(rm, DPTX_ANA_MPLL_DIV, DPTX_ANA_MPLL_VCOCLK_DIV8_EN,
			  FIELD_PREP(DPTX_ANA_MPLL_VCOCLK_DIV8_EN, cfg->vcoclk_div8_en));

	regmap_write_bits(rm, DPTX_ANA_TX_CTRL, DPTX_ANA_MPLL_CLKDIV_16M,
			  FIELD_PREP(DPTX_ANA_MPLL_CLKDIV_16M, cfg->clk_16mdiv));

	regmap_write_bits(rm, DPTX_ANA_PREPLL_CTRL, DPTX_ANA_PREPLL_LOCK_BYPEN,
			  FIELD_PREP(DPTX_ANA_PREPLL_LOCK_BYPEN, 1));

	regmap_write_bits(rm, DPTX_ANA_MPLL, DPTX_ANA_MPLL_PD,
			  FIELD_PREP(DPTX_ANA_MPLL_PD, 0));
	usleep_range(2000, 4000);
}

static int k3_inno_dp_phy_set_rate(struct k3_inno_dp_phy *p,
				   unsigned int link_rate)
{
	u32 sel;

	/* The table is indexed by the rate select value. */
	for (sel = 0; sel < ARRAY_SIZE(k3_inno_dp_mpll_cfgs); sel++) {
		if (k3_inno_dp_mpll_cfgs[sel].link_rate == link_rate)
			break;
	}
	if (sel == ARRAY_SIZE(k3_inno_dp_mpll_cfgs))
		return -EINVAL;

	k3_inno_dp_phy_program_mpll(p, &k3_inno_dp_mpll_cfgs[sel]);

	return regmap_write_bits(p->regmap, DPTX_PHY_CTRL,
				 DPTX_PHY_CTRL_RATE,
				 FIELD_PREP(DPTX_PHY_CTRL_RATE, sel));
}

static int k3_inno_dp_phy_set_voltages(struct k3_inno_dp_phy *p,
				       struct phy_configure_opts_dp *opts)
{
	u8 lane;
	int ret;

	for (lane = 0; lane < opts->lanes; lane++) {
		unsigned int shift = lane * DPTX_PHY_LANE_BITS_PER;
		u32 mask = (DPTX_PHY_LANE_VSWING | DPTX_PHY_LANE_PREEMP) << shift;
		u32 val = (FIELD_PREP(DPTX_PHY_LANE_VSWING, opts->voltage[lane]) |
			   FIELD_PREP(DPTX_PHY_LANE_PREEMP, opts->pre[lane])) << shift;

		ret = regmap_write_bits(p->regmap, DPTX_PHY_LANE_TRIM, mask,
					val);
		if (ret)
			return ret;
	}

	return 0;
}

static int k3_inno_dp_phy_configure(struct phy *phy,
				    union phy_configure_opts *opts)
{
	struct k3_inno_dp_phy *p = phy_get_drvdata(phy);
	int ret;

	if (opts->dp.set_lanes) {
		ret = k3_inno_dp_phy_set_lanes(p, opts->dp.lanes);
		if (ret)
			return ret;
	}

	if (opts->dp.set_rate) {
		ret = k3_inno_dp_phy_set_rate(p, opts->dp.link_rate);
		if (ret)
			return ret;
	}

	if (opts->dp.set_voltages) {
		ret = k3_inno_dp_phy_set_voltages(p, &opts->dp);
		if (ret)
			return ret;
	}

	return 0;
}

/* Static transmitter settings, applied after power_on. */
static int k3_inno_dp_phy_calibrate(struct phy *phy)
{
	struct k3_inno_dp_phy *p = phy_get_drvdata(phy);
	struct regmap *rm = p->regmap;
	u32 m_isel = 0x5, m_mainsel = 0x19;
	u32 m_pre = 0x0, m_post = 0x2;
	u32 tx_mode = 0x1, tx_pre = 0x0;
	u32 clk_div = p->ref_clk_khz / 100;

	regmap_write_bits(rm, DPTX_ANA_TX_CTRL3, DPTX_ANA_TX_MODE_D0,
			  FIELD_PREP(DPTX_ANA_TX_MODE_D0, 0));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL3, DPTX_ANA_TX_MODE_D1,
			  FIELD_PREP(DPTX_ANA_TX_MODE_D1, 0));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL3, DPTX_ANA_TX_MODE_D2,
			  FIELD_PREP(DPTX_ANA_TX_MODE_D2, 0));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL3, DPTX_ANA_TX_MODE_D3,
			  FIELD_PREP(DPTX_ANA_TX_MODE_D3, 0));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL7, DPTX_ANA_RTCAL_FREQDIV_HBIT,
			  FIELD_PREP(DPTX_ANA_RTCAL_FREQDIV_HBIT, (clk_div >> 8) & 0x7f));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL7, DPTX_ANA_RTCAL_BYPASS,
			  FIELD_PREP(DPTX_ANA_RTCAL_BYPASS, 1));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL7, DPTX_ANA_RTCAL_FREQDIV_LBIT,
			  FIELD_PREP(DPTX_ANA_RTCAL_FREQDIV_LBIT, clk_div & 0xff));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL7, DPTX_ANA_BG_RCAL_SEL,
			  FIELD_PREP(DPTX_ANA_BG_RCAL_SEL, 0));

	regmap_write_bits(rm, DPTX_ANA_TX_CTRL8, DPTX_ANA_TX_RTM_D3,
			  FIELD_PREP(DPTX_ANA_TX_RTM_D3, 0));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL8, DPTX_ANA_TX_RTM_D2,
			  FIELD_PREP(DPTX_ANA_TX_RTM_D2, 0));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL8, DPTX_ANA_TX_RTM_D1,
			  FIELD_PREP(DPTX_ANA_TX_RTM_D1, 0));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL8, DPTX_ANA_TX_RTM_D0,
			  FIELD_PREP(DPTX_ANA_TX_RTM_D0, 0));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL7, DPTX_ANA_RTCAL_BYPASS,
			  FIELD_PREP(DPTX_ANA_RTCAL_BYPASS, 1));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL7, DPTX_ANA_RTCAL_BYPASS,
			  FIELD_PREP(DPTX_ANA_RTCAL_BYPASS, 0));
	msleep(100);

	regmap_write_bits(rm, DPTX_ANA_LANE_EMPH, DPTX_ANA_TX_MODE_PRE_D3,
			  FIELD_PREP(DPTX_ANA_TX_MODE_PRE_D3, 1));
	regmap_write_bits(rm, DPTX_ANA_LANE_EMPH, DPTX_ANA_TX_MODE_PRE_D2,
			  FIELD_PREP(DPTX_ANA_TX_MODE_PRE_D2, 1));
	regmap_write_bits(rm, DPTX_ANA_LANE_EMPH, DPTX_ANA_TX_MODE_PRE_D1,
			  FIELD_PREP(DPTX_ANA_TX_MODE_PRE_D1, 1));
	regmap_write_bits(rm, DPTX_ANA_LANE_EMPH, DPTX_ANA_TX_MODE_PRE_D0,
			  FIELD_PREP(DPTX_ANA_TX_MODE_PRE_D0, 1));
	regmap_write_bits(rm, DPTX_ANA_LANE_EMPH, DPTX_ANA_TX_MODE_DE_D3,
			  FIELD_PREP(DPTX_ANA_TX_MODE_DE_D3, 1));
	regmap_write_bits(rm, DPTX_ANA_LANE_EMPH, DPTX_ANA_TX_MODE_DE_D2,
			  FIELD_PREP(DPTX_ANA_TX_MODE_DE_D2, 1));
	regmap_write_bits(rm, DPTX_ANA_LANE_EMPH, DPTX_ANA_TX_MODE_DE_D1,
			  FIELD_PREP(DPTX_ANA_TX_MODE_DE_D1, 1));
	regmap_write_bits(rm, DPTX_ANA_LANE_EMPH, DPTX_ANA_TX_MODE_DE_D0,
			  FIELD_PREP(DPTX_ANA_TX_MODE_DE_D0, 1));
	regmap_write_bits(rm, DPTX_ANA_LANE_EMPH, DPTX_ANA_TX_POSTSEL_PRE_D3,
			  FIELD_PREP(DPTX_ANA_TX_POSTSEL_PRE_D3, tx_pre));
	regmap_write_bits(rm, DPTX_ANA_LANE_EMPH, DPTX_ANA_TX_POSTSEL_PRE_D2,
			  FIELD_PREP(DPTX_ANA_TX_POSTSEL_PRE_D2, tx_pre));
	regmap_write_bits(rm, DPTX_ANA_LANE_EMPH, DPTX_ANA_TX_POSTSEL_PRE_D1,
			  FIELD_PREP(DPTX_ANA_TX_POSTSEL_PRE_D1, tx_pre));
	regmap_write_bits(rm, DPTX_ANA_LANE_EMPH, DPTX_ANA_TX_POSTSEL_PRE_D0,
			  FIELD_PREP(DPTX_ANA_TX_POSTSEL_PRE_D0, tx_pre));
	regmap_write_bits(rm, DPTX_ANA_TX_ENABLE, DPTX_ANA_TX_ISEL_DRV_D3,
			  FIELD_PREP(DPTX_ANA_TX_ISEL_DRV_D3, m_isel));
	regmap_write_bits(rm, DPTX_ANA_TX_ENABLE, DPTX_ANA_TX_ISEL_DRV_D2,
			  FIELD_PREP(DPTX_ANA_TX_ISEL_DRV_D2, m_isel));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL1, DPTX_ANA_TX_MAINSEL_D2,
			  FIELD_PREP(DPTX_ANA_TX_MAINSEL_D2, m_mainsel));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL1, DPTX_ANA_TX_MAINSEL_D3,
			  FIELD_PREP(DPTX_ANA_TX_MAINSEL_D3, m_mainsel));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL1, DPTX_ANA_TX_ISEL_DRV_D1,
			  FIELD_PREP(DPTX_ANA_TX_ISEL_DRV_D1, m_isel));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL1, DPTX_ANA_TX_ISEL_DRV_D0,
			  FIELD_PREP(DPTX_ANA_TX_ISEL_DRV_D0, m_isel));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL2, DPTX_ANA_TX_POSTSEL_D1,
			  FIELD_PREP(DPTX_ANA_TX_POSTSEL_D1, m_post));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL2, DPTX_ANA_TX_POSTSEL_D0,
			  FIELD_PREP(DPTX_ANA_TX_POSTSEL_D0, m_post));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL2, DPTX_ANA_TX_POSTSEL_D3,
			  FIELD_PREP(DPTX_ANA_TX_POSTSEL_D3, m_post));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL2, DPTX_ANA_TX_POSTSEL_D2,
			  FIELD_PREP(DPTX_ANA_TX_POSTSEL_D2, m_post));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL2, DPTX_ANA_TX_MAINSEL_D0,
			  FIELD_PREP(DPTX_ANA_TX_MAINSEL_D0, m_mainsel));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL2, DPTX_ANA_TX_MAINSEL_D1,
			  FIELD_PREP(DPTX_ANA_TX_MAINSEL_D1, m_mainsel));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL3, DPTX_ANA_TX_PRESEL_D1,
			  FIELD_PREP(DPTX_ANA_TX_PRESEL_D1, m_pre));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL3, DPTX_ANA_TX_PRESEL_D0,
			  FIELD_PREP(DPTX_ANA_TX_PRESEL_D0, m_pre));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL3, DPTX_ANA_TX_PRESEL_D3,
			  FIELD_PREP(DPTX_ANA_TX_PRESEL_D3, m_pre));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL3, DPTX_ANA_TX_PRESEL_D2,
			  FIELD_PREP(DPTX_ANA_TX_PRESEL_D2, m_pre));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL3, DPTX_ANA_TX_MODE_D3,
			  FIELD_PREP(DPTX_ANA_TX_MODE_D3, tx_mode));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL3, DPTX_ANA_TX_MODE_D2,
			  FIELD_PREP(DPTX_ANA_TX_MODE_D2, tx_mode));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL3, DPTX_ANA_TX_MODE_D1,
			  FIELD_PREP(DPTX_ANA_TX_MODE_D1, tx_mode));
	regmap_write_bits(rm, DPTX_ANA_TX_CTRL3, DPTX_ANA_TX_MODE_D0,
			  FIELD_PREP(DPTX_ANA_TX_MODE_D0, tx_mode));
	regmap_write_bits(rm, DPTX_ANA_TX_AUX_CTRL, DPTX_ANA_TX_AUX_RX_VSEL,
			  FIELD_PREP(DPTX_ANA_TX_AUX_RX_VSEL, 0x0));

	return 0;
}

static int k3_inno_dp_better_cfg(bool new_valid, bool new_is_int, u8 new_pre, u32 new_vco,
				 bool best_valid, bool best_is_int, u8 best_pre, u32 best_vco)
{
	if (!new_valid)
		return 0;
	if (!best_valid)
		return 1;

	if (new_is_int && !best_is_int)
		return 1;
	if (!new_is_int && best_is_int)
		return 0;

	if (new_pre < best_pre)
		return 1;
	if (new_pre > best_pre)
		return 0;

	if (new_vco > best_vco)
		return 1;

	return 0;
}

struct k3_inno_dp_prepll_cfg {
	u32 vco_freq_khz;
	u8 prediv;
	u16 fbdiv;
	u32 frac_pd;
	u32 frac;
	u8 div5_en;
	u8 divm;
	u8 divaux;
	u8 divp;
	u32 actual_pclk_khz;
	bool valid;
};

static u32 k3_inno_dp_pll_rate_khz(u8 pre, u16 fb, u32 frac,
				   u32 ref_clk_khz, u32 total_div)
{
	u64 vco_hz;
	u64 ref_hz = (u64)ref_clk_khz * 1000;
	u64 int_part;
	u64 frac_part;

	/* Integer part: (Ref * FB) / Pre */
	int_part = ref_hz * fb;
	int_part += (pre / 2);
	do_div(int_part, pre);

	/* Fractional part: (Ref * Frac) / (Pre * 2^24) */
	frac_part = ref_hz * frac;

	frac_part += (pre / 2);
	do_div(frac_part, pre);

	frac_part += (DPTX_PLL_FRAC_MOD / 2);
	do_div(frac_part, DPTX_PLL_FRAC_MOD);

	vco_hz = int_part + frac_part;

	/* Final Rate = VCO / total_div */
	vco_hz += (total_div / 2);
	do_div(vco_hz, total_div);

	vco_hz += 500;
	do_div(vco_hz, 1000);

	return (u32)vco_hz;
}

static int k3_inno_dp_solve_frac(u32 target_vco_khz, u32 ref_clk_khz,
				 u8 *best_pre, u16 *best_fb, u32 *best_frac)
{
	u64 min_err = ~0ULL;
	int found = 0;
	bool best_is_int = false;
	int pre;

	for (pre = 1; pre <= FIELD_MAX(DPTX_ANA_PREPLL_PREDIV); pre++) {
		u64 ref_clk_hz = (u64)ref_clk_khz * 1000;
		u64 target_vco_hz = (u64)target_vco_khz * 1000;

		/*
		 * Calculate required multiplier: Mult = (TargetVCO * Pre) / Ref
		 */
		u64 num = target_vco_hz * pre;
		u64 den = ref_clk_hz;
		u64 remainder;
		u64 fb_val;
		u64 frac_val;
		u64 vco_int, vco_frac;
		u64 actual_vco;
		u64 diff;
		bool current_is_int;

		fb_val = num;
		remainder = do_div(fb_val, (u32)den);

		if (fb_val > DPTX_PLL_FBDIV_MAX)
			continue;

		/* Frac = (Remainder * 2^24 + Ref/2) / Ref */
		frac_val = remainder * DPTX_PLL_FRAC_MOD;
		frac_val += (den / 2);
		do_div(frac_val, (u32)den);

		if (frac_val >= DPTX_PLL_FRAC_MOD)
			frac_val = DPTX_PLL_FRAC_MOD - 1;

		/* VCO = (Ref * FB / Pre) + (Ref * Frac / (Pre * 2^24)) */
		vco_int = ref_clk_hz * fb_val;
		do_div(vco_int, pre);
		vco_frac = ref_clk_hz * frac_val;
		do_div(vco_frac, pre);
		do_div(vco_frac, DPTX_PLL_FRAC_MOD);

		actual_vco = vco_int + vco_frac;

		diff = abs_diff(actual_vco, target_vco_hz);
		current_is_int = (frac_val == 0);

		if (diff < min_err) {
			min_err = diff;
			*best_pre = pre;
			*best_fb = (u16)fb_val;
			*best_frac = (u32)frac_val;
			best_is_int = current_is_int;
			found = 1;
		} else if (diff == min_err) {
			if (current_is_int && !best_is_int) {
				*best_pre = pre;
				*best_fb = (u16)fb_val;
				*best_frac = (u32)frac_val;
				best_is_int = true;
				found = 1;
			}
		}
	}

	return found ? 0 : -EINVAL;
}

/* divaux must be 1 for the DivM path and > 1 for the DivAux path. */
static void k3_inno_dp_try_prepll(u32 target_pclk_khz, u32 ref_clk_khz,
				  u32 div_total, u8 div5_en, u8 divaux,
				  u8 divm, u8 divp,
				  struct k3_inno_dp_prepll_cfg *best)
{
	struct k3_inno_dp_prepll_cfg curr = {0};
	u32 target_vco = target_pclk_khz * div_total;
	u32 actual_pclk;
	u32 frac;
	u16 fb;
	u8 pre;

	if (target_vco < DPTX_VCO_MIN_KHZ || target_vco > DPTX_VCO_MAX_KHZ)
		return;

	if (k3_inno_dp_solve_frac(target_vco, ref_clk_khz, &pre, &fb, &frac))
		return;

	actual_pclk = k3_inno_dp_pll_rate_khz(pre, fb, frac, ref_clk_khz,
					      div_total);
	if (abs_diff(actual_pclk, target_pclk_khz) > DPTX_PLL_ERR_TOLERANCE)
		return;

	curr.valid = true;
	curr.vco_freq_khz = target_vco;
	curr.actual_pclk_khz = actual_pclk;
	curr.prediv = pre;
	curr.fbdiv = fb;
	curr.frac = frac;
	curr.frac_pd = (frac == 0) ? 3 : 0;
	curr.div5_en = div5_en;
	curr.divaux = divaux;
	curr.divm = divm;
	curr.divp = divp;

	if (k3_inno_dp_better_cfg(curr.valid, curr.frac == 0, curr.prediv,
				  curr.vco_freq_khz, best->valid,
				    best->frac == 0, best->prediv,
				    best->vco_freq_khz))
		*best = curr;
}

static int k3_inno_dp_solve_prepll(u32 target_pclk_khz, u32 ref_clk_khz,
				   struct k3_inno_dp_prepll_cfg *cfg)
{
	struct k3_inno_dp_prepll_cfg best = {0};
	int pclk_div;
	int i;

	/* Strategy 1: Div5 path (VCO = PCLK * 5) */
	k3_inno_dp_try_prepll(target_pclk_khz, ref_clk_khz, 5, 1, 0, 0, 0,
			      &best);

	for (pclk_div = 1; pclk_div <= FIELD_MAX(DPTX_ANA_PREPLL_PCLK_DIVAUX);
	     pclk_div++) {
		/* Strategy 2: DivM path */
		for (i = 0; i < ARRAY_SIZE(k3_inno_dp_divm_factors); i++)
			k3_inno_dp_try_prepll(target_pclk_khz, ref_clk_khz,
					      2 * k3_inno_dp_divm_factors[i] * pclk_div, 0, 1,
					      i, pclk_div, &best);

		/* Strategy 3: DivAux path */
		for (i = 2; i <= FIELD_MAX(DPTX_ANA_PREPLL_PRECLK_DIVAUX); i++)
			k3_inno_dp_try_prepll(target_pclk_khz, ref_clk_khz,
					      2 * i * pclk_div,
					      0, i, 0, pclk_div, &best);
	}

	if (!best.valid)
		return -EINVAL;

	*cfg = best;
	return 0;
}

static void k3_inno_dp_program_prepll(struct k3_inno_dp_phy *p,
				      const struct k3_inno_dp_prepll_cfg *cfg)
{
	regmap_write_bits(p->regmap, DPTX_ANA_PREPLL, DPTX_ANA_PREPLL_PD,
			  FIELD_PREP(DPTX_ANA_PREPLL_PD, 1));
	usleep_range(2000, 4000);

	regmap_write_bits(p->regmap, DPTX_ANA_PREPLL, DPTX_ANA_PREPLL_PREDIV,
			  FIELD_PREP(DPTX_ANA_PREPLL_PREDIV, cfg->prediv));

	regmap_write_bits(p->regmap, DPTX_ANA_PREPLL,
			  DPTX_ANA_PREPLL_FBDIV2_LBIT,
			  FIELD_PREP(DPTX_ANA_PREPLL_FBDIV2_LBIT, cfg->fbdiv & 0xff));
	regmap_write_bits(p->regmap, DPTX_ANA_PREPLL,
			  DPTX_ANA_PREPLL_FBDIV2_HBIT,
			  FIELD_PREP(DPTX_ANA_PREPLL_FBDIV2_HBIT, (cfg->fbdiv >> 8) & 0xf));

	regmap_write_bits(p->regmap, DPTX_ANA_PREPLL, DPTX_ANA_PREPLL_DACPD,
			  FIELD_PREP(DPTX_ANA_PREPLL_DACPD, (cfg->frac_pd >> 1) & 0x1));
	regmap_write_bits(p->regmap, DPTX_ANA_PREPLL, DPTX_ANA_PREPLL_DSMPD,
			  FIELD_PREP(DPTX_ANA_PREPLL_DSMPD, cfg->frac_pd & 0x1));

	regmap_write_bits(p->regmap, DPTX_ANA_PREPLL_FRAC,
			  DPTX_ANA_PREPLL_FRAC2_LBIT,
			  FIELD_PREP(DPTX_ANA_PREPLL_FRAC2_LBIT, cfg->frac & 0xff));
	regmap_write_bits(p->regmap, DPTX_ANA_PREPLL_FRAC,
			  DPTX_ANA_PREPLL_FRAC2_MBIT,
			  FIELD_PREP(DPTX_ANA_PREPLL_FRAC2_MBIT, (cfg->frac >> 8) & 0xff));
	regmap_write_bits(p->regmap, DPTX_ANA_PREPLL_FRAC,
			  DPTX_ANA_PREPLL_FRAC2_HBIT,
			  FIELD_PREP(DPTX_ANA_PREPLL_FRAC2_HBIT, (cfg->frac >> 16) & 0xff));

	regmap_write_bits(p->regmap, DPTX_ANA_PREPLL_DIV,
			  DPTX_ANA_PREPLL_PRECLK_DIVM,
			  FIELD_PREP(DPTX_ANA_PREPLL_PRECLK_DIVM, cfg->divm));
	regmap_write_bits(p->regmap, DPTX_ANA_PREPLL_DIV,
			  DPTX_ANA_PREPLL_PRECLK_DIVAUX,
			  FIELD_PREP(DPTX_ANA_PREPLL_PRECLK_DIVAUX, cfg->divaux));

	regmap_write_bits(p->regmap, DPTX_ANA_PREPLL_CTRL,
			  DPTX_ANA_PREPLL_PCLKDIV5_EN,
			  FIELD_PREP(DPTX_ANA_PREPLL_PCLKDIV5_EN, cfg->div5_en));
	regmap_write_bits(p->regmap, DPTX_ANA_PREPLL_CTRL,
			  DPTX_ANA_PREPLL_PCLK_DIVAUX,
			  FIELD_PREP(DPTX_ANA_PREPLL_PCLK_DIVAUX, cfg->divp));

	regmap_write_bits(p->regmap, DPTX_ANA_PREPLL,
			  DPTX_ANA_PREPLL_PCLK_NORMAL,
			  FIELD_PREP(DPTX_ANA_PREPLL_PCLK_NORMAL, 1));
	usleep_range(2000, 4000);

	/*
	 * The pixel PLL may only be started once the MPLL has locked. Leave
	 * it parked otherwise: power_on starts it after the MPLL.
	 */
	if (k3_inno_dp_phy_wait_mpll_lock(p))
		return;

	regmap_write_bits(p->regmap, DPTX_ANA_PREPLL, DPTX_ANA_PREPLL_PD,
			  FIELD_PREP(DPTX_ANA_PREPLL_PD, 0));
	usleep_range(2000, 4000);
}

#define to_k3_inno_dp_phy_clk(_hw) \
	container_of(_hw, struct k3_inno_dp_phy, pxclk_hw)

static unsigned long k3_inno_dp_pxclk_recalc_rate(struct clk_hw *hw,
						  unsigned long parent_rate)
{
	struct k3_inno_dp_phy *p = to_k3_inno_dp_phy_clk(hw);

	return p->pxclk_rate;
}

static int k3_inno_dp_pxclk_determine_rate(struct clk_hw *hw,
					   struct clk_rate_request *req)
{
	struct k3_inno_dp_phy *p = to_k3_inno_dp_phy_clk(hw);
	struct k3_inno_dp_prepll_cfg cfg;
	int ret;

	ret = k3_inno_dp_solve_prepll(div_u64(req->rate, 1000),
				      p->ref_clk_khz, &cfg);
	if (ret)
		return ret;

	req->rate = (unsigned long)cfg.actual_pclk_khz * 1000;

	return 0;
}

static int k3_inno_dp_pxclk_set_rate(struct clk_hw *hw, unsigned long rate,
				     unsigned long parent_rate)
{
	struct k3_inno_dp_phy *p = to_k3_inno_dp_phy_clk(hw);
	struct k3_inno_dp_prepll_cfg cfg;
	int ret;

	ret = k3_inno_dp_solve_prepll(div_u64(rate, 1000), p->ref_clk_khz,
				      &cfg);
	if (ret) {
		dev_err(p->dev, "no PLL setting for %lu Hz\n", rate);
		return ret;
	}

	k3_inno_dp_program_prepll(p, &cfg);
	p->pxclk_rate = (unsigned long)cfg.actual_pclk_khz * 1000;

	return 0;
}

/*
 * No prepare/enable ops: power_on starts the pixel PLL and power_off parks
 * it.
 */
static const struct clk_ops k3_inno_dp_pxclk_ops = {
	.recalc_rate	= k3_inno_dp_pxclk_recalc_rate,
	.determine_rate	= k3_inno_dp_pxclk_determine_rate,
	.set_rate	= k3_inno_dp_pxclk_set_rate,
};

/* The PLLs run from the PHY's only clock input */
static const struct clk_parent_data k3_inno_dp_pxclk_parent = {
	.index = 0,
};

static const struct phy_ops k3_inno_dp_phy_ops = {
	.init		= k3_inno_dp_phy_init,
	.exit		= k3_inno_dp_phy_exit,
	.power_on	= k3_inno_dp_phy_power_on,
	.power_off	= k3_inno_dp_phy_power_off,
	.configure	= k3_inno_dp_phy_configure,
	.reset		= k3_inno_dp_phy_reset,
	.calibrate	= k3_inno_dp_phy_calibrate,
	.owner		= THIS_MODULE,
};

static int k3_inno_dp_phy_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct k3_inno_dp_phy *p;
	struct phy_provider *provider;
	struct clk_init_data init = {};
	unsigned long ref_rate;
	struct clk *ref;
	int ret;

	p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;

	p->dev = dev;

	p->regmap = dev_get_regmap(dev->parent, "dp");
	if (!p->regmap)
		return dev_err_probe(dev, -ENODEV,
				     "parent DP regmap not available\n");

	p->phy = devm_phy_create(dev, dev->of_node, &k3_inno_dp_phy_ops);
	if (IS_ERR(p->phy))
		return dev_err_probe(dev, PTR_ERR(p->phy),
				     "failed to create DP PHY\n");

	phy_set_drvdata(p->phy, p);

	/* On while bound: the MPLL stays up for AUX with the link down. */
	ref = devm_clk_get_enabled(dev, NULL);
	if (IS_ERR(ref))
		return dev_err_probe(dev, PTR_ERR(ref),
				     "failed to get reference clock\n");

	ref_rate = clk_get_rate(ref);
	if (ref_rate != DPTX_REF_CLK_HZ)
		return dev_err_probe(dev, -EINVAL,
				     "unsupported reference clock rate %lu Hz\n",
				     ref_rate);

	p->ref_clk_khz = ref_rate / HZ_PER_KHZ;

	of_property_read_string(dev->of_node, "clock-output-names", &init.name);
	if (!init.name)
		init.name = dev_name(dev);
	init.ops = &k3_inno_dp_pxclk_ops;
	init.parent_data = &k3_inno_dp_pxclk_parent;
	init.num_parents = 1;
	p->pxclk_hw.init = &init;

	ret = devm_clk_hw_register(dev, &p->pxclk_hw);
	if (ret)
		return dev_err_probe(dev, ret,
				     "failed to register pixel clock\n");

	ret = devm_of_clk_add_hw_provider(dev, of_clk_hw_simple_get,
					  &p->pxclk_hw);
	if (ret)
		return dev_err_probe(dev, ret,
				     "failed to add pixel clock provider\n");

	/* Providers last: nothing may resolve a half-initialized PHY. */
	provider = devm_of_phy_provider_register(dev, of_phy_simple_xlate);
	if (IS_ERR(provider))
		return dev_err_probe(dev, PTR_ERR(provider),
				     "failed to register PHY provider\n");

	return 0;
}

static const struct of_device_id k3_inno_dp_phy_of_match[] = {
	{ .compatible = "spacemit,k3-inno-dp-phy" },
	{ }
};
MODULE_DEVICE_TABLE(of, k3_inno_dp_phy_of_match);

static struct platform_driver k3_inno_dp_phy_driver = {
	.probe = k3_inno_dp_phy_probe,
	.driver = {
		.name		= "spacemit-k3-inno-dp-phy",
		.of_match_table	= k3_inno_dp_phy_of_match,
		/* An unbind would leave the parent controller a dead PHY */
		.suppress_bind_attrs = true,
	},
};
module_platform_driver(k3_inno_dp_phy_driver);

MODULE_DESCRIPTION("SpacemiT K3 Innosilicon DisplayPort PHY driver");
MODULE_AUTHOR("Cody Kang <codykang.hk@gmail.com>");
MODULE_LICENSE("GPL");
