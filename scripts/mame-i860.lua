-- Run krnl in the MAME magicst2 model for KRNL_SECONDS of machine time; the console is serial A.
-- KRNL_KEYS="seconds:text;...": AT keyboard input; KRNL_PCLOG=seconds: log the PC from then on
-- Copyright (C) 2026 René Rebe <rene@exactco.de>
-- SPDX-License-Identifier: GPL-2.0-only
local stop = tonumber(os.getenv("KRNL_SECONDS") or "120")
local steps = {}
for t, text in (os.getenv("KRNL_KEYS") or ""):gmatch("(%d+):([^;]*)") do
	table.insert(steps, { tonumber(t), text })
end
local s = 1
local pclog = tonumber(os.getenv("KRNL_PCLOG") or "")
local cpu = manager.machine.devices[":maincpu"]
emu.register_periodic(function()
	local t = manager.machine.time:as_double()
	if s <= #steps and t >= steps[s][1] then
		manager.machine.natkeyboard:post_coded(steps[s][2])
		s = s + 1
	end
	if pclog and t >= pclog then
		print(string.format("PC %.2f %08x psr %08x epsr %08x r1 %08x sp %08x", t, cpu.state["PC"].value,
			cpu.state["PSR"].value, cpu.state["EPSR"].value, cpu.state["R1"].value, cpu.state["R2"].value))
		pclog = pclog + 0.25
	end
	if t >= stop then manager.machine:exit() end
end)
