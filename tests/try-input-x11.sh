#!/usr/bin/env bash
# Desktop input diagnostic, X11 (XWayland under niri). Same as tests/try-input-wayland.sh otherwise.
# One command: tests/try-input-x11.sh   (see tests/try-input-README.md)
exec bash "$(dirname "$0")/try-input-common.sh" x11 "$@"
