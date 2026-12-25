// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// Runs ath9k_hw_init() and ath9k_hw_reset() of Linux on the registers of ath9k_test.cc. Built as a file of
// drivers/net/wireless/ath/ath9k in a Linux 7.3 tree with CONFIG_ATH9K, see linux_ref.sh.
#include "hw.h"
extern unsigned int m_rd(unsigned int); extern void m_wr(unsigned int, unsigned int); extern unsigned short m_ee(unsigned int);
static unsigned int rd(void *p, u32 r) { return m_rd(r); }
static void wr(void *p, u32 v, u32 r) { m_wr(r, v); }
static u32 rmw(void *p, u32 r, u32 set, u32 clr) { u32 v = (m_rd(r) & ~clr) | set; m_wr(r, v); return v; }
static void mrd(void *p, u32 *r, u32 *v, u16 n) { while (n--) *v++ = m_rd(*r++); }
static void csz(struct ath_common *c, int *s) { *s = 16; }
static bool ee(struct ath_common *c, u32 o, u16 *d) { *d = m_ee(o); return true; }
static const struct ath_bus_ops bus = { .ath_bus_type = ATH_PCI, .read_cachesize = csz, .eeprom_read = ee };
static struct ath_hw A; static struct ath9k_hw_cal_data cal; static struct ieee80211_hw H; static struct device D;
static struct ath9k_channel ch; static struct ieee80211_channel ic;
int ref_init(void)
{
	struct ath_hw *ah = &A; struct ath_common *c = ath9k_hw_common(ah);
	memset(&A, 0, sizeof(A));
	ah->dev = &D; ah->hw = &H; ah->hw_version.devid = AR9280_DEVID_PCIE;
	ah->reg_ops.read = rd; ah->reg_ops.write = wr; ah->reg_ops.rmw = rmw; ah->reg_ops.multi_read = mrd;
	c->ops = &ah->reg_ops; c->bus_ops = &bus; c->ah = ah; c->hw = &H;
	ah->is_pciexpress = true;
	ah->opmode = NL80211_IFTYPE_STATION;
	memset(c->bssidmask, 0xff, 6);
	return ath9k_hw_init(ah);
}
int ref_reset(int freq, int max_dbm)
{
	struct ath_hw *ah = &A; struct ath_common *c = ath9k_hw_common(ah);
	struct ath9k_tx_queue_info qi; int r;
	memset(&qi, 0, sizeof(qi)); qi.tqi_aifs = 2; qi.tqi_cwmin = 15; qi.tqi_cwmax = 1023; qi.tqi_qflags = TXQ_FLAG_TXINT_ENABLE;
	if (!ah->txq[0].tqi_type) ath9k_hw_setuptxqueue(ah, ATH9K_TX_QUEUE_DATA, &qi);
	memset(&ch, 0, sizeof(ch)); memset(&ic, 0, sizeof(ic));
	ic.center_freq = freq; ic.max_power = max_dbm; ic.band = freq > 4000 ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ;
	ch.chan = &ic; ch.channel = freq; ch.channelFlags = CHANNEL_HT | (freq > 4000 ? CHANNEL_5GHZ : 0);
	c->clockrate = 0; ah->curchan = &ch;
	memset(&cal, 0, sizeof(cal));
	r = ath9k_hw_reset(ah, &ch, &cal, false);
	return r;
}
