"""extract_film.py [intro.ogv] : the film pictures the other scripts measure and take their colours from, cut out of your own copy of the game -> ref/ (never committed: the film is the game's)
Needs ffmpeg on PATH. The film's cockpit is a 900 x 700 window at (510, 200) of the 1920 x 1080 movie."""
import glob, os, subprocess, sys, tempfile, numpy as np
from concurrent.futures import ThreadPoolExecutor
from PIL import Image
os.chdir(os.path.dirname(os.path.abspath(__file__))); os.makedirs("ref/m", exist_ok=True)
M = sys.argv[1] if len(sys.argv) > 1 else "C:/Program Files (x86)/GOG Galaxy/Games/Battlezone 98 Redux/BZ_ASSETS_CORE/pc/movies/intro.ogv"
rd = lambda f: np.stack([np.asarray(Image.open(p).convert("RGB")) for p in sorted(glob.glob(f))])
def cut(start, length, out, vf="", passthrough=True):
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-ss", str(start), "-i", M, "-t", str(length), "-vf", vf + "crop=900:700:510:200"] + ["-fps_mode", "passthrough"] * passthrough + [out], check=True)
with tempfile.TemporaryDirectory() as T, ThreadPoolExecutor(4) as X:
    a = X.submit(cut, 47, 1.4, T + "/s_%03d.png"); b = X.submit(cut, 53, .4, T + "/e_%03d.png"); c = [X.submit(cut, s, 8.5, T + f"/m{s}_%02d.png", "fps=2,", False) for s in (20, 28.5, 37, 45.5)]
    for j in (a, b, *c): j.result()
    for i in range(8): os.replace(T + f"/s_{31 + i:03d}.png", f"ref/m/s48_{i + 1:02d}.png")      # eight frames from 48.0 s: the dash at rest
    os.replace(T + "/e_007.png", "ref/A_master.png")
    Image.fromarray(np.median(rd("ref/m/s48_*.png"), 0).astype("u1")).save("ref/a48.png")
    Image.fromarray(np.median(rd(T + "/m*.png"), 0).astype("u1")).save("ref/dash_median.png")      # 20 to 54 s: what stays put while the hologram and the plates move
print(sorted(glob.glob("ref/**/*.png", recursive=True)))
