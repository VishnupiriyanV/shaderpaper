#!/bin/bash
# Compiles and draws the shaders in tests/shaders without a window.
set -euo pipefail
render="$1"
cd "$(dirname "$0")/shaders"
check() { "$render" --check "$1.json" 320 180 2>/dev/null; }

check simple | grep -q '"ms"'
# Buffer A counts its own frames, so blue is full only if feedback works.
check feedback | grep -q '"center":\[[0-9]*,[0-9]*,255,255\]'
# Red says the noise has Shadertoy's (37, 17) shift, blue that it is 256 wide.
check noise | grep -q '"center":\[255,[0-9]*,255,255\]'
check raymarch | grep -q '"ms"'
if "$render" --check broken.json 320 180 2>/dev/null; then exit 1; fi
{ "$render" --check broken.json 320 180 2>&1 || true; } | grep -q '^Image line 3: error'
