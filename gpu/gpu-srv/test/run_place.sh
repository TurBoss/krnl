#!/bin/sh
# Builds and runs the host test of BOs that the driver places (FbDev::hw_bo_place)
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
TEST=place_test exec sh "$(dirname "$0")/run_fixed.sh"
