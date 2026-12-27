#!/bin/bash
# live.sh LABEL FRAMES KEYS INISET: one GOG run of the dash, then a restore check and a contact sheet.
G="${GAME:-/c/Program Files (x86)/GOG Galaxy/Games/Battlezone 98 Redux}"; H="$(cd "$(dirname "$0")" && pwd -W)"
cd "$H/../.."
timeout 420 pwsh -NoProfile -File reverse_engineering/Capture-LiveFrames.ps1 -Dll "${DLL:-bin/Release/plugins/openshim.dll}" -Label "$1" -RepoDir . -Fixture "$H/game/${5:-film_test.lua}" -IniSet "$4" -Frames "$2" -KeysAfter "$3" -StepMs 33 -EnvSet "OPENSHIM_RUN_IN_BACKGROUND=1$ENVX" -LockWaitMinutes 8 -Map "${MAP:-alyard}" -GameArgs "$6" 2>&1 | tail -30
cd "$TEMP/bzr-hudplate/$1"; grep -a "FILMTEST\|Lua script" BZLogger.txt | sed 's/20[0-9-]* [0-9:.]* *//g'; grep -E "\[WARN\]|\[ERROR\]" openshim.log | grep -iE "film|intro|material|mesh" | cut -c1-220 | head
python -c "
import glob; from PIL import Image
f=sorted(glob.glob('openshim_frame_*.png')); print(f)
s=Image.new('RGB',(1600,450*((len(f)+1)//2)))
for i,x in enumerate(f): s.paste(Image.open(x).convert('RGB').resize((800,450)),((i%2)*800,(i//2)*450))
s.save('sheet.png')"
echo "--- restore check"; cd "$G"; ls openshim/ui | grep osh_film; ls bzr_livetest.lock 2>/dev/null; find "$LOCALAPPDATA/CrashDumps" -name "battlezone*" -newer "$TEMP/bzr-hudplate/$1/backup" 2>/dev/null; echo done
