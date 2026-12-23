#!/bin/sh
# cx0_extract.sh <linux tree> <out.inc>: the Linux C10/C20 HDMI PLL computation and PLL clock functions for cx0_ref.c
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
L=$1/drivers/gpu/drm/i915/display
fn() { # function definitions by name, from the signature line to the closing brace
    for n in "$@"; do
        awk -v n="$n" '!p && $0 ~ ("^(static )?[a-z][a-z0-9_ *]* \\**" n "\\(") {p=1} p {print} p && /^}/ {p=0}' "$F"
    done
}
{
    awk '/^#define[ \t]+(C10_|C20_|MPLL|CAL_DAC|CP_|V2I|HDMI_DIV|SSC_UP|WORD_CLK|REFCLK_38|CLOCK_|DATARATE)/ {c=1} c {print} c && !/\\$/ {c=0}' $L/intel_cx0_phy_regs.h
    F=$1/lib/math/int_sqrt.c; fn int_sqrt
    sed -n '/^#define INTEL_SNPS_PHY_HDMI_4999MHZ/,$p' $L/intel_snps_hdmi_pll.c |
        awk '/^void intel_snps_hdmi_pll_compute_mpllb\(/ {s=1} !s {print} s && /^}/ {s=0}'
    F=$L/intel_cx0_phy.c; fn intel_c10pll_calc_port_clock intel_c20phy_use_mpllb intel_c20pll_calc_port_clock \
        intel_c20_hdmi_tmds_tx_cgf_1 intel_c20_compute_hdmi_tmds_pll
} > "$2"
for n in int_sqrt compute_hdmi_tmds_pll intel_snps_hdmi_pll_compute_c10pll intel_c10pll_calc_port_clock \
    intel_c20pll_calc_port_clock intel_c20_compute_hdmi_tmds_pll; do
    grep -q "^[a-z].*$n(" "$2" || { echo "cx0_extract: $n not found" >&2; exit 1; }
done
