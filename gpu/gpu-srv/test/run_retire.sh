#!/bin/sh
# Builds and runs the host test of releasing shaders and memory by fence
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
TEST=retire_test exec sh "$(dirname "$0")/run_fixed.sh"
