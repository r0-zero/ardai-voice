#!/bin/sh
# xin.c (XTEST typing and clicks) against a private Xvfb, never the desktop you work on:
# the check focuses its own window and types into it. Without Xvfb it is skipped
# (Arch: pacman -S xorg-server-xvfb).
set -eu
bin=tests/bin/xin_check
if ! command -v Xvfb >/dev/null 2>&1; then
	echo "tests/xin_check.c: skipped (no Xvfb)"
	exit 0
fi
n=91
while [ -e /tmp/.X$n-lock ] || [ -e /tmp/.X11-unix/X$n ]; do n=$((n + 1)); done
Xvfb :$n -screen 0 800x600x24 -nolisten tcp >/dev/null 2>&1 &
pid=$!
trap 'kill $pid 2>/dev/null' EXIT INT TERM
i=0
while [ ! -e /tmp/.X11-unix/X$n ] && [ $i -lt 50 ]; do sleep 0.1; i=$((i + 1)); done
DISPLAY=:$n $bin
