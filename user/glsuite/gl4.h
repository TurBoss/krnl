// Tests of the OpenGL 4 extensions
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

// check() is called with the name and the result of every test that the driver has the extensions for
void gl4_tests(void (*check)(const char* name, bool ok));
