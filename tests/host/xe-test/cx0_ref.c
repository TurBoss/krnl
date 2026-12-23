// Linux's C10/C20 HDMI PLL computation and PLL state clocks, compiled from the Linux sources as the reference for
// intel-xe cx0.cc. build.sh extracts the functions into cx0_linux.inc; the kernel helpers below keep their operand
// widths (do_div with a 32-bit divisor, unsigned DIV64_U64_*).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t s64;

#define BIT(n) (1ul << (n))
#define REG_BIT(n) ((u32)(1u << (n)))
#define REG_BIT8(n) ((u8)(1u << (n)))
#define REG_BIT16(n) ((u16)(1u << (n)))
#define REG_GENMASK(h, l) ((u32)(((~0u) >> (31 - (h))) & ~((1u << (l)) - 1)))
#define REG_GENMASK8(h, l) ((u8)REG_GENMASK(h, l))
#define REG_GENMASK16(h, l) ((u16)REG_GENMASK(h, l))
#define REG_FIELD_PREP(m, v) ((u32)((((u32)(v)) << __builtin_ctz(m)) & (m)))
#define REG_FIELD_PREP8(m, v) ((u8)REG_FIELD_PREP(m, v))
#define REG_FIELD_PREP16(m, v) ((u16)REG_FIELD_PREP(m, v))
#define REG_FIELD_GET(m, v) ((u32)(((v) & (m)) >> __builtin_ctz(m)))
#define REG_FIELD_GET8(m, v) ((u8)REG_FIELD_GET(m, v))
#define do_div(n, base)                                                                                                \
    ({                                                                                                                 \
        uint32_t __base = (base);                                                                                      \
        uint32_t __rem = ((uint64_t)(n)) % __base;                                                                     \
        (n) = ((uint64_t)(n)) / __base;                                                                                \
        __rem;                                                                                                         \
    })
#define DIV_ROUND_DOWN_ULL(ll, d)                                                                                      \
    ({                                                                                                                 \
        unsigned long long _tmp = (ll);                                                                                \
        do_div(_tmp, d);                                                                                               \
        _tmp;                                                                                                          \
    })
#define DIV_ROUND_UP_ULL(ll, d) DIV_ROUND_DOWN_ULL((unsigned long long)(ll) + (d) - 1, (d))
#define DIV_ROUND_CLOSEST(x, d) (((x) + ((d) / 2)) / (d))
#define DIV_ROUND_CLOSEST_ULL(x, divisor)                                                                              \
    ({                                                                                                                 \
        __typeof__(divisor) __d = divisor;                                                                             \
        unsigned long long _tmp = (x) + (__d) / 2;                                                                     \
        do_div(_tmp, __d);                                                                                             \
        _tmp;                                                                                                          \
    })
static inline u64 div64_u64(u64 a, u64 b) { return a / b; }
#define DIV64_U64_ROUND_UP(ll, d)                                                                                      \
    ({                                                                                                                 \
        u64 _tmp = (d);                                                                                                \
        div64_u64((ll) + _tmp - 1, _tmp);                                                                              \
    })
#define DIV64_U64_ROUND_CLOSEST(dividend, divisor)                                                                     \
    ({                                                                                                                 \
        u64 _tmp = (divisor);                                                                                          \
        div64_u64((dividend) + _tmp / 2, _tmp);                                                                        \
    })
static inline u64 mul_u32_u32(u32 a, u32 b) { return (u64)a * b; }
#define ilog2(n) (63 - __builtin_clzll((u64)(n)))
#define __fls(x) (63 - __builtin_clzl(x))
#define clamp(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))
#define min_t(t, a, b) ((t)(a) < (t)(b) ? (t)(a) : (t)(b))
#define EXPORT_SYMBOL(x)
#define EINVAL 22

struct intel_c10pll_state {
    u8 tx;
    u8 cmn;
    u8 pll[20];
};
struct intel_c20pll_state {
    u16 tx[3];
    u16 cmn[4];
    union {
        u16 mplla[10];
        u16 mpllb[11];
    };
    struct {
        u8 custom_width, serdes_rate, hdmi_rate;
    } vdr;
};
struct intel_display {
    struct {
        bool meteorlake_u, battlemage;
    } platform;
};
#define DISPLAY_VER(d) 14
// is_arrowlake_s_by_host_bridge() as Linux evaluates it: pdev is NULL after its loop
static bool is_arrowlake_s_by_host_bridge(void) { return false; }

#include "cx0_linux.inc"

void ref_c10_hdmi(unsigned clock, unsigned char* tx, unsigned char* cmn, unsigned char pll[20]) {
    struct intel_c10pll_state s;
    memset(&s, 0, sizeof(s));
    intel_snps_hdmi_pll_compute_c10pll(&s, clock);
    *tx = s.tx, *cmn = s.cmn;
    memcpy(pll, s.pll, 20);
}

int ref_c20_hdmi(unsigned clock, int mtl_u, unsigned short tx[3], unsigned short cmn[4], unsigned short mpllb[11]) {
    struct intel_display d;
    struct intel_c20pll_state s;
    memset(&d, 0, sizeof(d));
    memset(&s, 0, sizeof(s));
    d.platform.meteorlake_u = mtl_u;
    const int r = intel_c20_compute_hdmi_tmds_pll(&d, (int)clock, &s);
    memcpy(tx, s.tx, sizeof(s.tx));
    memcpy(cmn, s.cmn, sizeof(s.cmn));
    memcpy(mpllb, s.mpllb, sizeof(s.mpllb));
    return r;
}

unsigned ref_c10_clock(const unsigned char pll[20]) {
    struct intel_c10pll_state s;
    memset(&s, 0, sizeof(s));
    memcpy(s.pll, pll, 20);
    return (unsigned)intel_c10pll_calc_port_clock(&s);
}

unsigned ref_c20_clock(const unsigned short tx[3], const unsigned short* mpll, int mpllb) {
    struct intel_c20pll_state s;
    memset(&s, 0, sizeof(s));
    memcpy(s.tx, tx, sizeof(s.tx));
    memcpy(mpllb ? s.mpllb : s.mplla, mpll, mpllb ? sizeof(s.mpllb) : sizeof(s.mplla));
    return (unsigned)intel_c20pll_calc_port_clock(&s);
}
