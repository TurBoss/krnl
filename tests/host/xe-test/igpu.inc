// intel-xe host test: Gen12 integrated parts (TGL, RKL, ADL, RPL) on the simulator's physical memory and aperture
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

constexpr uint64_t kIgpuDsm = 0xe0000000ull; // stolen memory in the simulated physical space
constexpr uint32_t kFwW = 1920, kFwH = 1080, kFwPitch = kFwW * 4;

// GGC: GMS 05h (160 MiB DSM), GGMS 3 (8 MiB GSM). fw_pipe < 0: no firmware framebuffer.
FbDev* probe_igpu(sim::Sim& s, uint16_t device, int fw_pipe) {
    static abi::IoRing ring{};
    static uint8_t regs_dummy;
    abi::PciDevInfo pi{};
    pi.vendor = abi::kPciVendIntel;
    pi.device = device;
    pi.bar[0].va = reinterpret_cast<uintptr_t>(&regs_dummy);
    pi.bar[0].map_size = pi.bar[0].size = 16u << 20;
    pi.bar[0].flags = abi::kPciBarMapped;
    pi.bar[2].va = reinterpret_cast<uintptr_t>(s.aperture);
    pi.bar[2].map_size = pi.bar[2].size = s.aperture_bytes;
    pi.bar[2].flags = abi::kPciBarMapped | abi::kPciBarWc;
    pi.fb_boot_off = ~0ull;
    s.regs[0x108040] = 0x05u << 8 | 3u << 6;
    s.dsm_reg = kIgpuDsm | 1;
    Sys::ram = 1ull << 30;
    if (fw_pipe >= 0) {
        pi.fb_boot_bar = 2, pi.fb_boot_off = 0, pi.fb_boot_width = kFwW, pi.fb_boot_height = kFwH;
        pi.fb_boot_pitch = kFwPitch, pi.fb_boot_bpp = 32;
        for (uint32_t i = 0; i < (kFwPitch * kFwH + 4095) / 4096; ++i) {
            s.gtt[i] = (kIgpuDsm + i * 4096ull) | 1;
            s.gtt_update(i);
        }
        memset(s.lmem + kIgpuDsm, 0x5a, size_t{kFwPitch} * kFwH);
        const uint32_t p = static_cast<uint32_t>(fw_pipe) * 0x1000;
        s.regs[0x70180 + p] = 1u << 31 | 8u << 23; // linear RGB 8888
        s.regs[0x7019c + p] = 0;
        s.regs[0x70190 + p] = (kFwH - 1) << 16 | (kFwW - 1);
        s.regs[0x70188 + p] = kFwPitch / 64;
    }
    return probe_intel_xe_pci(ring, pi);
}

void test_igpu_ids() {
    section("Gen12 integrated: unknown IDs are declined before any register access");
    sim::Sim s(256u << 20, true);
    CHECK(!probe_igpu(s, 0x0412, -1)); // Haswell GT2 stays with intel-gen6
    CHECK(!probe_igpu(s, 0x3e92, -1));
    CHECK(!probe_igpu(s, 0x9a00, -1)); // outside the IDs Linux 7.3 lists for TGL and ADL-P
    CHECK(!probe_igpu(s, 0x46cf, -1));
    CHECK(s.trace.empty());
}

void test_igpu_tgl() {
    section("Gen12 integrated: TGL, firmware plane on pipe B, region over the aperture");
    sim::Sim s(256u << 20, true);
    s.vebox_vdbox_disable = 1u << 2; // VDBOX2 fused off
    FbDev* fb = probe_igpu(s, 0x9a49, 1);
    CHECK(fb != nullptr);
    if (!fb) {
        printf("%s", s.log.c_str());
        return;
    }
    Device& d = dev(fb);
    printf("  hw_info: %s\n", fb->hw_info);
    CHECK(d.igpu && d.plat && d.plat->id == Platform::kTgl);
    CHECK(has(fb->hw_info, "tgl region 128 MiB"));
    CHECK(has(fb->hw_info, " gop-fb") && has(fb->hw_info, " blt") && has(fb->hw_info, " rcs") && has(fb->hw_info, " 3d"));
    CHECK_EQ(d.ggtt_size, 4ull << 30);
    CHECK_EQ(d.dsm_base, kIgpuDsm);
    CHECK_EQ(d.dsm_size, 160ull << 20);
    // The region starts above the firmware framebuffer, RAM / 8 limits it
    CHECK_EQ(d.region, 8ull << 20);
    CHECK_EQ(d.lmem_end, d.region + (128ull << 20));
    CHECK_EQ(d.pages.size(), (128ull << 20) / kPage);
    bool ptes = true;
    for (size_t i = 0; i < d.pages.size(); ++i) ptes &= s.gtt[(d.region >> 12) + i] == (d.pages[i] | 1);
    CHECK(ptes);
    CHECK_EQ(dev_addr(d, d.region + 5 * kPage + 12), d.pages[5] | 12);
    CHECK(!(d.fw_present & kFwVdbox2) && (d.fw_present & kFwVdbox0) && (d.fw_present & kFwVebox0));
    // The pool replaced the firmware framebuffer on pipe B; its GGTT range points at the scratch page now
    CHECK_EQ(d.fw_pipe, 1);
    CHECK_EQ(s.regs[0x7119c], static_cast<uint32_t>(d.scanout.gtt));
    CHECK_EQ(d.fw_bytes, 0u);
    CHECK_EQ(s.gtt[0], dev_addr(d, d.scratch.lmem) | 1);
    CHECK_EQ(s.gtt[2024], dev_addr(d, d.scratch.lmem) | 1);
    CHECK_EQ(fb->width, kFwW);
    CHECK_EQ(fb->height, kFwH);
    CHECK_EQ(fb->pitch, kFwPitch);
    CHECK(d.scanout.gtt >= d.region && d.scanout.gtt + d.scanout.size <= d.lmem_end && d.scanout.gtt == d.scanout.lmem);
    // Mappings of memory outside the region go above it
    Mem extra = lmem_alloc(d, kPage, kPage, true);
    CHECK(extra && ggtt_map(d, extra) && extra.gtt == extra.lmem);
    lmem_free(d, extra);
    CHECK(d.ggtt_heap.alloc(kPage) >= d.lmem_end);
    // MOCS from the required table, uncached default index 3
    CHECK_EQ(s.last_write(0x4000 + 3 * 4), 1u | 1u << 2);
    CHECK_EQ(s.last_write(0x4000 + 2 * 4), 3u | 1u << 2 | 3u << 4);
    CHECK_EQ(s.last_write(0x4000 + 1 * 4), 1u | 1u << 2);    // reserved takes uncached
    CHECK_EQ(s.last_write(0x4000 + 18 * 4), 3u | 1u << 2 | 3u << 4 | 3u << 17);
    CHECK_EQ(s.last_write(0xb024), 1u << 20 | 3u << 4);     // LNCFCMOCS 2 (L3 WB), 3 (L3 UC)
    CHECK(s.first_write(0x101008, 1, 1) >= 0);              // GFX_FLSH_CNT
    CHECK(s.regs[0x7010] & 1u << 14);                       // RHWO off (TGL vol 14)
    // Blits land in the system pages the aperture shows
    const uint32_t stride = fb->pitch / 4;
    CHECK(fb->hw_fill_rect(fb, 0, stride, 10, 20, 64, 8, 0x00abcdef));
    CHECK(fb->hw_blit_2d(fb, 0, 0, stride, 200, 300, 10, 20, 64, 8));
    fb->hw_wait_idle(fb);
    const uint64_t at = d.scanout.lmem + (300ull * stride + 200) * 4;
    const uint64_t phys = dev_addr(d, at);
    uint32_t v = 0;
    memcpy(&v, s.lmem + phys, 4);
    CHECK_EQ(v, 0x00abcdefu);
    CHECK_EQ(reinterpret_cast<volatile uint32_t*>(fb->pixels)[300 * stride + 200], 0x00abcdefu);
    // 2 MiB PPGTT pages only over contiguous system pages
    s.cur = &s.eng;
    uint32_t big = 0, bad = 0;
    for (uint64_t off = 0; off < d.scanout.size; off += 64 * kPage) {
        uint64_t pa = 0, pte = 0;
        if (!s.ppgtt_xlate(d.scanout.gtt + off, pa, &pte) || pa != dev_addr(d, d.scanout.lmem + off) || (pte & 1u << 11)) ++bad;
        big += (pte & 1u << 7) != 0;
    }
    CHECK_EQ(bad, 0u);
    CHECK(big > 0);
    // Flips on the firmware plane; no other layout without watermarks
    const uint32_t flip = (fb->fb_bytes + fb->scanout_align - 1) / fb->scanout_align * fb->scanout_align;
    CHECK(fb->hw_set_scanout(fb, flip, true));
    CHECK_EQ(s.regs[0x7119c], static_cast<uint32_t>(d.scanout.gtt + flip));
    CHECK(!fb->hw_set_scanout(fb, flip + 4096, false));
    CHECK(fb->hw_set_mode(fb, kFwW, kFwH, 32));
    CHECK(!fb->hw_set_mode(fb, 1280, 720, 32));
    CHECK(s.eng.errors.empty());
    CHECK(s.rcs.errors.empty());
    for (const auto& e : s.eng.errors) printf("  bcs: %s\n", e.c_str());
    for (const auto& e : s.rcs.errors) printf("  rcs: %s\n", e.c_str());
}

void test_igpu_headless() {
    section("Gen12 integrated: ADL-P and RKL without a firmware framebuffer");
    for (uint16_t id : {uint16_t{0x46a6}, uint16_t{0x4c8a}}) {
        sim::Sim s(256u << 20, true);
        FbDev* fb = probe_igpu(s, id, -1);
        CHECK(fb != nullptr);
        if (!fb) {
            printf("%s", s.log.c_str());
            continue;
        }
        printf("  hw_info: %s\n", fb->hw_info);
        Device& d = dev(fb);
        CHECK(has(fb->hw_info, id == 0x46a6 ? "adl-p" : "rkl") && !has(fb->hw_info, "gop-fb"));
        CHECK_EQ(d.region, 2ull << 20);
        CHECK_EQ(d.fw_pipe, -1);
        CHECK_EQ(fb->width, 1920u);
        CHECK(fb->hw_set_mode(fb, 1280, 720, 32) && fb->pitch == 1280u * 4);
        CHECK(fb->hw_set_scanout(fb, 0, true));
        CHECK(fb->hw_fill_rect(fb, 0, fb->pitch / 4, 0, 0, 16, 16, 0x1234));
        CHECK(s.eng.errors.empty());
    }
}

void test_gen12() {
    test_igpu_ids();
    test_igpu_tgl();
    test_igpu_headless();
}
