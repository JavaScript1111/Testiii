#!/bin/lua
-- SPDX-License-Identifier: GPL-2.0-only
local ui = require("mini")
local n = 0
while true do
  local hit = ui.show {
    {"text", 238, 60, "Counter: " .. n},
    {"button", 128, 128, 160, 52, "+1"},
    {"button", 312, 128, 160, 52, "Reset", 0x394761},
  }
  if hit == 2 then n = n + 1 end
  if hit == 3 then n = 0 end
end
