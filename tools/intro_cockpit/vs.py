"""vs.py PIC.png [k] : the film (top) and PIC (the 850 x 225 strip at any scale) in four matching pieces -> out/vs_a.png, out/vs_b.png"""
import sys; from PIL import Image
f = Image.open("ref/a48.png").convert("RGB"); print("film", f.size); p = Image.open(sys.argv[1]).convert("RGB"); k = p.width / 850
if f.size != (850, 225): f = f.crop((20, 435, 870, 660))
for n, x in (("a", 0), ("b", 425)):
    S = Image.new("RGB", (1600, 860)); S.paste(f.crop((x, 0, x + 425, 225)).resize((1600, 423), 3).crop((0, 0, 1600, 423)), (0, 0)); S.paste(p.crop((int(x * k), 0, int((x + 425) * k), int(225 * k))).resize((1600, 423), 3), (0, 432)); S.save(f"out/vs_{n}.png")
