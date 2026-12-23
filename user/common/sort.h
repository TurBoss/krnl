// In-place sort for growable arrays
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/vec.h"

namespace usr {

// Shell sort: no recursion and no extra memory. `less(a, b)` tells whether a comes first.
template <class T, class Less> void sort(Vec<T>& v, Less&& less) {
    for (size_t gap = v.size() / 2u; gap > 0; gap /= 2u) {
        for (size_t i = gap; i < v.size(); ++i) {
            const T tmp = v[i];
            size_t j = i;
            for (; j >= gap && less(tmp, v[j - gap]); j -= gap) v[j] = v[j - gap];
            v[j] = tmp;
        }
    }
}

} // namespace usr
