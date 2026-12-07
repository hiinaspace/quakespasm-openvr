#!/usr/bin/env bash
# Desktop (no headset) tasting flight. Usage: tests/flight-desktop.sh [flight-name]   (default: first)
# Binds [ to "flight_mark bad" and ] to "flight_mark good": press one whenever a moment in a fight
# felt bad or good. Votes: 1, 2 or 3 (number keys; 3 = no difference); the tag prompt takes 1-5.
# Skill 1 (normal). The result file path is printed when the flight ends.
name="${1:-first}"
cd "$(dirname "$0")/.." && exec nix develop -c ./build-drg/vkquake -basedir "$PWD/run" -novr +skill 1 +map drgbox \
  +bind "[" "flight_mark bad" +bind "]" "flight_mark good" +flight "$name"
