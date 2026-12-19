#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
printf 'Hello, %s!\n' "$USER"
echo 'Type your name:'
read -r name
printf 'Welcome, %s!\n' "$name"
