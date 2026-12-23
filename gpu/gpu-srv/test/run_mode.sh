#!/bin/sh
# Builds and runs the host test of mode sets that move video memory
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
TEST=mode_test exec sh "$(dirname "$0")/run_fixed.sh"
