// Adreno 7xx static non-context registers written at the start of every submission
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Userspace drivers write these chicken bits and debug controls before their command streams; the values are
// captured from the blob, the lists below follow freedreno_devices.py (Mesa ce19b2e1875)

#include "drivers/qcom-adreno/static_regs.h"
#include "drivers/qcom-adreno/regs.h"

namespace fb::adreno::static_regs {

namespace {

using namespace reg;

// a730_raw_magic_regs
constexpr Write kA730[] = {
    {kUcheCacheWays, 0x00840004},     {kTpl1DbgEcoCntl, 0x01000000},  {kTpl1DbgEcoCntl1, 0x00040724},
    {kSpChickenBits, 0x00001400},     {kSpChickenBits1, 0x00402400},  {kSpChickenBits2, 0x00000000},
    {kSpChickenBits3, 0x00000000},    {kUcheUnknown0e10, 0x00000000}, {kUcheUnknown0e11, 0x00000040},
    {kSpHlsqDbgEcoCntl, 0x00008000},  {kSpDbgEcoCntl, 0x10000000},    {kPcModeCntl, 0x00001f1f},
    {kPcDbgEcoCntl, 0x20080000},      {kPcUnknown9e24, 0x21fc7f00},   {kVfdDbgEcoCntl, 0x00000000},
    {kSpIsdbCntl, 0x00000000},        {kSpUnknownAe6a, 0x00000000},   {kSpHlsqTimeoutThresholdDp, 0x00000080},
    {kSpHlsqDbgEcoCntl1, 0x00000000}, {kSpHlsqModeCntl, 0x00000000},  {kSpUnknownAb01, 0x00000000},
    {kSpUnknownAb22, 0x00000000},     {kSpUnknownB310, 0x00000000},   {kSpUnknown0ce2, 0},
    {kSpUnknown0ce2 + 1, 0},          {kSpUnknown0ce2 + 2, 0},        {kSpUnknown0ce2 + 3, 0},
    {kSpUnknown0ce2 + 4, 0},          {kSpUnknown0ce2 + 5, 0},        {kGrasRotationCntl, 0x00000000},
    {kGrasDbgEcoCntl, 0x00000800},    {kRbRbpCntl, 0x00000000},       {kRbUnknown8e79, 0x00000000},
    {kRbLrzCntl2, 0x00000000},        {kRbCcuDbgEcoCntl, 0x02080000}, {kVpcDbgEcoCntl, 0x02000000},
    {kUcheUnknown0e12, 0x03200000},   {kRbDbgEcoCntl, 0x00000000},
};

// a740_raw_magic_regs: FD740 and Adreno X1-85
constexpr Write kA740[] = {
    {kUcheCacheWays, 0x00040004},     {kTpl1DbgEcoCntl, 0x11100000},  {kTpl1DbgEcoCntl1, 0x00040724},
    {kSpChickenBits, 0x10001400},     {kSpChickenBits1, 0x00400400},  {kSpChickenBits2, 0x00430800},
    {kSpChickenBits3, 0x00000000},    {kUcheUnknown0e10, 0x00000000}, {kUcheUnknown0e11, 0x00000000},
    {kSpHlsqDbgEcoCntl, 0x00000000},  {kSpDbgEcoCntl, 0x10200000},    {kPcModeCntl, 0x00001f1f},
    {kPcDbgEcoCntl, 0x00100000},      {kPcUnknown9e24, 0x21585600},   {kVfdDbgEcoCntl, 0x00008000},
    {kSpIsdbCntl, 0x00000000},        {kSpUnknownAe6a, 0x00000000},   {kSpHlsqTimeoutThresholdDp, 0x00000080},
    {kSpHlsqDbgEcoCntl1, 0x00000000}, {kSpHlsqModeCntl, 0x00000000},  {kSpUnknownAb01, 0x00000000},
    {kSpUnknownAb22, 0x00000000},     {kSpUnknownB310, 0x00000000},   {kSpUnknown0ce2, 0},
    {kSpUnknown0ce2 + 1, 0},          {kSpUnknown0ce2 + 2, 0},        {kSpUnknown0ce2 + 3, 0},
    {kSpUnknown0ce2 + 4, 0},          {kSpUnknown0ce2 + 5, 0},        {kGrasRotationCntl, 0x00000000},
    {kGrasDbgEcoCntl, 0x00004800},    {kRbRbpCntl, 0x00000000},       {kRbUnknown8e79, 0x00000000},
    {kRbLrzCntl2, 0x00000000},        {kRbCcuDbgEcoCntl, 0x02080000}, {kVpcDbgEcoCntl, 0x02000000},
    {kUcheUnknown0e12, 0x00000000},   {kRbDbgEcoCntl, 0x00000000},
};

// raw_magic_regs of the FD750 entry
constexpr Write kA750[] = {
    {kUcheCacheWays, 0x00000000},     {kUcheUnknown0e10, 0x00000000},  {kUcheUnknown0e11, 0x00000080},
    {kSpChickenBits, 0x10000400},     {kSpChickenBits1, 0x00400000},   {kSpChickenBits2, 0x00431800},
    {kSpChickenBits3, 0x00800000},    {kSpHlsqDbgEcoCntl, 0x00000000}, {kSpDbgEcoCntl, 0x10000000},
    {kPcModeCntl, 0x00003f1f},        {kPcDbgEcoCntl, 0x00100000},     {kPcUnknown9e24, 0x01585600},
    {kVfdDbgEcoCntl, 0x00008000},     {kSpIsdbCntl, 0x00000000},       {kSpUnknownAe6a, 0x00000000},
    {kSpHlsqTimeoutThresholdDp, 0x00000080}, {kSpHlsqDbgEcoCntl1, 0x00000000}, {kSpHlsqModeCntl, 0x00000000},
    {kSpUnknownAb01, 0x00000000},     {kSpUnknownAb22, 0x00000000},    {kSpUnknownB310, 0x00000000},
    {kSpUnknown0ce2, 0},              {kSpUnknown0ce2 + 1, 0},         {kSpUnknown0ce2 + 2, 0},
    {kSpUnknown0ce2 + 3, 0},          {kSpUnknown0ce2 + 4, 0},         {kSpUnknown0ce2 + 5, 0},
    {kGrasRotationCntl, 0x00000000},  {kGrasDbgEcoCntl, 0x00004800},   {kRbRbpCntl, 0x00000000},
    {kRbLrzCntl2, 0x00000000},        {kRbCcuDbgEcoCntl, 0x02082000},  {kVpcFlatshadeModeCntl, 0x00000001},
    {kSpPsOutputConstCntl, 0},        {kSpPsOutputConstMask, 0},       {kTpl1DbgEcoCntl, 0x11100000},
    {kVpcDbgEcoCntl, 0x02000000},     {kUcheUnknown0e12, 0x40000000},  {kRbDbgEcoCntl, 0x00000001},
};

template <uint32_t N> const Write* of(const Write (&t)[N], uint32_t& n) { return n = N, t; }

} // namespace

const Write* list(const ChipInfo& c, uint32_t& n) {
    switch (c.chip_id) {
        case 0x07030001: return of(kA730, n);
        case 0x43050a01:
        case 0x43050c01: return of(kA740, n);
        case 0x43051401: return of(kA750, n);
        default: return n = 0, nullptr;
    }
}

bool emit(pm4::Writer& o, const ChipInfo& c) {
    uint32_t n = 0;
    const Write* w = list(c, n);
    if (!w) return false;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t v = w[i].value;
        // As turnip's tu6_init_static_regs(): layouts count the linear threshold in blocks on all a7xx, the UBWC
        // flag hint is on for gen1 only, and the code generator emits no (eolm)
        if (w[i].reg == kTpl1DbgEcoCntl) v |= kTpl1LinearMipFallbackInBlocks;
        if (w[i].reg == kTpl1DbgEcoCntl1) v = c.chip_id == 0x07030001 ? v | kTpl1UbwcFlagHint : v & ~kTpl1UbwcFlagHint;
        if (w[i].reg == kSpChickenBits) v &= ~kSpChickenEolmEnable;
        o.reg(w[i].reg, v);
    }
    return o.ok;
}

} // namespace fb::adreno::static_regs
