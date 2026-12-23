// Fragment shaders with more inputs than 3DSTATE_SBE_SWIZ has attributes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static Module fp_wide(uint32_t n, bool special) {
    Module m;
    m.stage = ir::Stage::kFragment;
    const uint32_t o = m.output(Sem::kColor), t = m.temp();
    const uint32_t col = m.input(Sem::kColor);
    m.emit(Op::kMov, ir::rdst(t), ir::isrc(col));
    const ir::Src k = imm4(m, 0.75f, -0.5f, 1.25f, 0.875f);
    for (uint32_t i = 0; i + 1 < n; ++i) {
        const ir::Interp ip = i % 5 == 1 ? ir::Interp::kFlat : i % 7 == 2 ? ir::Interp::kNoPerspective : ir::Interp::kSmooth;
        const uint32_t in = m.input(Sem::kGeneric, uint8_t(i), ip);
        m.emit(Op::kMad, ir::rdst(t), ir::rsrc(t), k, ir::isrc(in));
    }
    if (special) {
        m.emit(Op::kAdd, ir::rdst(t), ir::rsrc(t), ir::isrc(m.input(Sem::kPointCoord)));
        m.emit(Op::kAdd, ir::rdst(t), ir::rsrc(t), ir::isrc(m.input(Sem::kFragCoord)));
    }
    m.emit(Op::kMov, ir::odst(o), ir::rsrc(t));
    return m;
}

static void wide_inputs(const RunOpts& base) {
    char name[64];
    for (const uint32_t n : {16u, 17u, 20u, 24u, 31u, 32u})
        for (uint32_t order = 0; order < 3; ++order) {
            const bool special = n < 32 && order == 1;
            // in order behind clip distances, reversed, and shuffled with outputs nobody reads between them
            gpu::Vec<eu::VueSlot> vue;
            if (!order) vue.push({Sem::kClipDist, 0}), vue.push({Sem::kClipDist, 1});
            vue.push({Sem::kColor, 0});
            for (uint32_t i = 0; i + 1 < n; ++i) {
                const uint32_t g = order == 1 ? n - 2 - i : order == 2 ? (i * 5 + 3) % (n - 1) : i;
                if (order == 2 && (n - 1) % 5 == 0 && i) continue;
                vue.push({Sem::kGeneric, uint8_t(g)});
                if (order == 2 && i % 4 == 0 && n <= 24) vue.push({Sem::kGeneric, uint8_t(100 + i)});
            }
            if (order == 2 && (n - 1) % 5 == 0) continue;
            RunOpts o = base;
            o.cg.prev_vue = &vue;
            std::snprintf(name, sizeof(name), "fp_wide%u_%u", n, order);
            diff_run(name, fp_wide(n, special), gen_default, 12, o);
        }
    // Clip distances nobody reads do not count, an input 32 slots behind the first cannot be reached
    const Module m = fp_wide(32, false);
    gpu::Vec<eu::VueSlot> far;
    far.push({Sem::kColor, 0});
    for (uint32_t i = 0; i < 4; ++i) far.push({Sem::kGeneric, uint8_t(60 + i)});
    for (uint32_t i = 0; i < 31; ++i) far.push({Sem::kGeneric, uint8_t(i)});
    eu::Program p;
    const char* err = nullptr;
    eu::CgOptions cg;
    CHECK(!eu::compile(m, cg, p, &err) && err, "wide without layout");
    cg.prev_vue = &far;
    CHECK(!eu::compile(m, cg, p, &err) && err, "wide beyond the attributes");
}
