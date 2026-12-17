#!/bin/sh
# Builds and runs the host test of a driver that gives its ring up
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
TEST=lost_test exec sh "$(dirname "$0")/run_fixed.sh"
