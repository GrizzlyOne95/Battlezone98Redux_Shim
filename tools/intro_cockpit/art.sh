#!/bin/bash
# bash art.sh : after dash.sh. Light the painted dash, lay the film's colours on it, export and pack for the game, then compare with the film
cd "$(dirname "$0")"; mkdir -p out tex renders game; B="${BLENDER:-C:/Program Files/Blender Foundation/Blender 5.2/blender.exe}"; run(){ "$B" -b dash.blend -P "$@" > out/_b.log 2>&1; grep -E "Error|line [0-9]" out/_b.log && exit 1; grep -E "^EXPORT|^GROUPS" out/_b.log; }
run detail.py; python paint.py | tail -1; run proof.py -- renders/proof2.png 2; python vs.py renders/proof2.png; run export.py; python pack.py
