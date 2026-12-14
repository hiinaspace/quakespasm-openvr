#!/usr/bin/env bash
# Desktop input diagnostic, native Wayland (pointer-constraints/relative-pointer straight to niri).
# One command: tests/try-input-wayland.sh   (see tests/try-input-README.md)
exec bash "$(dirname "$0")/try-input-common.sh" wayland "$@"
