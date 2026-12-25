// vrtl: "vrtl run", a program of a container image in a Linux guest of its own
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

namespace vrtl {

// The arguments behind "run"; returns the exit code.
int run_container(int argc, char** argv);

} // namespace vrtl
