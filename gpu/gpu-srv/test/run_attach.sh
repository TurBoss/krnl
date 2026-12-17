#!/bin/sh
# Builds and runs the host test of a driver that attaches its 3D backend at run time
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
TEST=attach_test exec sh "$(dirname "$0")/run_fixed.sh"
