#!/bin/js
// SPDX-License-Identifier: GPL-2.0-only
let n = 0;
while (true) {
  const hit = mini.show([
    ["text", 238, 60, "Counter: " + n],
    ["button", 128, 128, 160, 52, "+1"],
    ["button", 312, 128, 160, 52, "Reset"],
  ]);
  if (hit[0] === 2) n++;
  if (hit[0] === 3) n = 0;
}
