# Sourced from the top directory by the host test scripts: brings rivr/build/librivr.a up to date with the rivr checkout,
# also after its pin moved. One make at a time, since tests run side by side.
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
mkdir -p rivr/build || exit 1
if command -v flock > /dev/null; then
    flock rivr/build/.host-lock make -s -C rivr -j4 build/librivr.a || exit 1
else
    make -s -C rivr -j4 build/librivr.a || exit 1
fi
