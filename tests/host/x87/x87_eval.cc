// Checks the GLSL constant folder's freestanding math under x87 excess precision
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "core/shader/glsl/eval.cc"
#include <cmath>
#include <cstdio>
using namespace gpu::shader::glsl;
int main() {
    int bad = 0;
    for (float x = -20.0f; x <= 20.0f; x += 0.0137f) {
        const double es = std::fabs(fm_sin(x) - std::sin(double(x))), ec = std::fabs(fm_cos(x) - std::cos(double(x)));
        const double ee = std::fabs(fm_exp2(x) - std::exp2(double(x))) / std::exp2(double(x));
        const volatile float fl = x * 3.7f; // volatile: x87 would otherwise compare an extended copy
        if (es > 1e-6 || ec > 1e-6 || ee > 1e-6 || fm_floor(fl) != std::floor(fl)) {
            if (bad++ < 5) std::printf("x=%g sin %g/%g cos %g/%g exp2 %g/%g\n", x, fm_sin(x), std::sin(x), fm_cos(x), std::cos(x), fm_exp2(x), std::exp2(x));
        }
    }
    std::printf("%s (%d bad)\n", bad ? "X87 EVAL FAIL" : "X87 EVAL PASS", bad);
    return bad != 0;
}
