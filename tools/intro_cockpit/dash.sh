#!/bin/bash
# bash dash.sh bake|paint : Painter steps for the dash. bake = new project + mesh maps (only after the shapes change), paint = layers and export
cd "$(dirname "$0")"; export PYTHONIOENCODING=utf-8; SP="python sp.py"; mkdir -p out sp/bake; W="$(pwd -W)/sp/"
go(){ (printf "STEP='%s'; W='%s'\n" "$2" "$W"; cat $1) > out/_sp.py; $SP run out/_sp.py 2>&1 | tee out/_sp.log; if grep -q Traceback out/_sp.log; then echo "STEP $2 FAILED"; exit 1; fi; }
w(){ for i in $(seq 240); do [ "$($SP eval "$1" 2>/dev/null | head -1)" = "$2" ] && return; sleep 1; done; echo "TIMEOUT $1"; exit 1; }
if [ "$1" = bake ]; then mkdir -p sp/bake; go sp_dashbake.py new; w 'import substance_painter.project as p; print(p.is_in_edition_state())' True; go sp_dashbake.py bake; w 'import builtins; print(builtins._bk is not None)' True; go sp_dashbake.py maps; fi
if [ "$1" = paint ]; then
 printf "import substance_painter.project as p\nassert not p.is_open() or (p.file_path() or '').replace(chr(92),'/')=='${W}dash.spp', p.file_path()\nif not p.is_open(): p.open('${W}dash.spp')\n" > out/_o.py; $SP run out/_o.py | grep Traceback && exit 1; w 'import substance_painter.project as p; print(p.is_in_edition_state())' True; go sp_dashpaint.py paint
fi
(echo "W='$W'"; cat sp_close.py) > out/_c.py; $SP run out/_c.py      # give Painter back empty
