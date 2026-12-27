"""Shows what a recording of the mix holds, second by second: python tools/sound_look.py build/NAME/sound.wav [PICTURE.png]

Loudness (RMS) and peak of each side in dB below the loudest possible, and jumps between two samples that are larger than any music has (clicks).
"""
import sys
import wave

import numpy as np

with wave.open(sys.argv[1]) as w:
    rate, x = w.getframerate(), np.frombuffer(w.readframes(w.getnframes()), "<i2").reshape(-1, 2) / 32768


def db(v):
    return 20 * np.log10(max(v, 1e-5))


for s in range(0, len(x), rate):
    part = x[s:s + rate]
    jumps = int((np.abs(np.diff(part, axis=0)) > 0.5).sum())
    print(f"{s // rate:4d} s  left {db(np.sqrt((part[:, 0] ** 2).mean())):6.1f}  right {db(np.sqrt((part[:, 1] ** 2).mean())):6.1f}  peaks {db(np.abs(part[:, 0]).max()):6.1f} {db(np.abs(part[:, 1]).max()):6.1f}"
          + (f"  jumps {jumps}" if jumps else ""))
if len(sys.argv) > 2:
    from PIL import Image
    size, step = 2048, max(len(x) // 1800, 256)
    mono = np.pad(x.mean(1), (0, size))
    rows = np.array([np.abs(np.fft.rfft(mono[i:i + size] * np.hanning(size)))[:512] for i in range(0, len(x), step)]).T[::-1]
    picture = np.clip((20 * np.log10(rows + 1e-4) + 60) * 2.6, 0, 255).astype("uint8")
    Image.fromarray(picture).save(sys.argv[2])
