#!/bin/sh
# Builds and runs the host test of software dispatches, clears and draws in driver layouts (FbDev::sw_layouts)
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
TEST=swlay_test exec sh "$(dirname "$0")/run_fixed.sh"
