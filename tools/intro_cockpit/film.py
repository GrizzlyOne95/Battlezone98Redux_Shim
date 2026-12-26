"""film.py lit.png out.png : film (48 s, median of 8 frames) over the lit render, same brightening"""
import sys, numpy as np
from PIL import Image
a = np.median([np.array(Image.open(f"ref/m/s48_{i:02d}.png").convert("RGB"), float) for i in range(1, 9)], 0)[435:660, 20:870]; b = np.array(Image.open(sys.argv[1]).convert("RGB").resize((850, 225), 1), float)
g = .55; f = lambda x: Image.fromarray((255 * (x / 255) ** g).clip(0, 255).astype("uint8")).resize((1700, 450), 3)
S = Image.new("RGB", (1700, 900)); S.paste(f(a), (0, 0)); S.paste(f(b), (0, 450)); S.save(sys.argv[2])
for n, (u, v) in dict(ring_top=(180, 460), ring_right=(296, 545), brow_mid=(440, 508), brow_left=(262, 487), brow_right=(610, 480), dish_r=(230, 560), dish_l=(60, 565), hub=(147, 552), bowl_r=(260, 625), haze=(60, 635), ball_top=(710, 480), ball_mid=(700, 550), ball_glow=(735, 590), ball_far=(845, 540), lamp=(780, 612), port_ll=(648, 610), fin=(606, 630), frame_b=(443, 634), knee=(443, 652), screen=(420, 605), screen_r=(485, 560), cold=(538, 590), heat_t=(345, 555), heat_m=(345, 590), heat_b=(345, 620)).items():
    q = lambda z: z[v - 437:v - 432, u - 22:u - 17].reshape(-1, 3).mean(0).round().astype(int).tolist(); print(f"{n:11s} film {q(a)}  ours {q(b)}")
