#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""PocketBrut WAVE: its two tables, worked out from their harmonics (nothing is sampled). usage: gen_wave_tab.py OUT.h
A: a saw that turns to scrap metal: a comb eats its harmonics while a bump climbs. B: a square whose two formants cross: a robot's vowels."""
import sys
import numpy as np
NF, LV = 9, [(96, 512), (48, 512), (24, 256), (12, 128), (6, 128)]   # frames; harmonics and length of each octave's copy
H = np.arange(1, 97)
SAW = -np.pi / 2 * np.ones(96)
def metal(u):
    comb = np.abs(np.cos(np.pi * H * (0.5 + u * 0.31) / (1 + 3 * u))) ** (2 * u)
    form = (1 - .6 * u * (H < 2.5)) + 9 * u * np.exp(-((H - (3 + 15 * u)) / (2 + 2 * u)) ** 2)
    return comb * form / H ** (1 - .25 * u), SAW + u * 1.3 * np.sin(H * .9)
def robot(u):
    odd = np.where(H % 2 == 1, 1, u * .9)
    f1, f2 = np.exp(-((H - (2 + 5 * u)) / 1.8) ** 2), np.exp(-((H - (16 - 8 * u)) / 2.5) ** 2)
    return odd / H * (1 - .55 * u) * (1 - .5 * u * (H < 2)) + u * (f1 * .55 + f2 * .4), SAW
def wave(a, p, top, n):
    x = np.zeros(n // 2 + 1, complex)
    x[1:top + 1] = (a * np.exp(1j * p))[:top] * n / 2
    return np.fft.irfft(x, n)
out = []
for f in (metal, robot):
    fr = []
    for k in range(NF):
        a, p = f(k / (NF - 1))
        w = wave(a, p, 96, 2048)
        g = min(1 / np.abs(w).max(), .36 / w.std())         # as loud as each other, no peak over 1
        fr.append([np.clip(np.round(wave(a * g, p, t, n) * 118), -127, 127).astype(int) for t, n in LV])
    out.append(np.concatenate([fr[k][l] for l in range(len(LV)) for k in range(NF)]))
with open(sys.argv[1], "w") as o:
    o.write("/* SPDX-License-Identifier: GPL-3.0-only */\n/* Made by tools/gen_wave_tab.py -- do not edit. WAVE's tables, A then B: for each octave's copy (96, 48, 24, 12, 6\n"
            " * harmonics) its %d frames */\n#pragma once\n#include <stdint.h>\n#define WAVE_FRAMES %d\n" % (NF, NF))
    o.write("static const int8_t WAVE_TAB[2][%d] = {\n" % len(out[0]))
    for t in out:
        o.write("{\n" + "\n".join(",".join(map(str, t[i:i + 40])) + "," for i in range(0, len(t), 40)) + "\n},\n")
    o.write("};\n")
print(2 * len(out[0]), "octets")
