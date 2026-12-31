#!/usr/bin/env python3
"""The wake word scores of train.py's features and of ardai-voiced's C stream must match.

A model trained on features the daemon never sees is useless however good its scores
look, so this runs a random classifier over the same audio both ways.

  python3 -I tests/oww_parity.py MODELS_DIR tests/bin/oww_score
Exit 0: they match; 1: they don't; 77: skipped (a model or a Python module is missing).
"""
import math
import os
import subprocess
import sys
import tempfile
import wave

here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(here, "..", "tools", "wakeword"))
try:
    import numpy as np
    import onnx  # noqa: F401 (the export needs it)
    import onnxruntime  # noqa: F401
    import train
except ImportError as ex:
    print(f"oww_parity: skip ({ex.name} is not installed)")
    sys.exit(77)


def main():
    models, score_bin = sys.argv[1], sys.argv[2]
    base = os.path.join(models, "openwakeword")
    if not os.path.exists(os.path.join(base, "melspectrogram.onnx")):
        base = models
    mel = os.path.join(base, "melspectrogram.onnx")
    emb = os.path.join(base, "embedding_model.onnx")
    if not (os.path.exists(mel) and os.path.exists(emb)):
        print(f"oww_parity: skip (no openWakeWord models under {models})")
        sys.exit(77)

    rng = np.random.default_rng(7)
    sr = train.SR
    t = np.arange(int(sr * 6.0)) / sr
    # digital silence, then a gliding tone with a syllable rhythm, then noise
    x = 0.4 * np.sin(2 * math.pi * (200 + 300 * t) * t) * (0.5 + 0.5 * np.sin(2 * math.pi * 4 * t))
    x[: sr // 2] = 0
    x[int(sr * 4.5):] = rng.standard_normal(len(x) - int(sr * 4.5)) * 0.05
    pcm = (np.clip(x, -1, 1) * 32767).astype(np.int16)

    model = train.MLP(16, rng)
    model.p["w3"] *= 4  # spread the scores so a difference shows
    with tempfile.TemporaryDirectory() as d:
        wav = os.path.join(d, "t.wav")
        with wave.open(wav, "wb") as w:
            w.setnchannels(1)
            w.setsampwidth(2)
            w.setframerate(sr)
            w.writeframes(pcm.tobytes())
        cls = os.path.join(d, "c.onnx")
        model.onnx(cls)
        out = subprocess.run([score_bin, mel, emb, cls, wav], capture_output=True, text=True,
                             check=True).stdout.split("\n")
        c = [float(l.split()[1]) for l in out if l.strip()]

    feats = train.Features(models, 2)
    e = feats.embeddings(pcm.astype(np.float32) / 32767)
    py = [float(model.forward(e[i - train.WIN:i].reshape(1, -1))[0])
          for i in range(train.WIN, len(e) + 1)]
    # the C stream starts from openWakeWord's primed state; compare once both are warm
    n = min(len(py), len(c)) - 8
    diff = max(abs(a - b) for a, b in zip(py[-n:], c[-n:]))
    spread = max(py[-n:]) - min(py[-n:])
    print(f"oww_parity: {n} steps, max difference {diff:.2e}, score spread {spread:.2f}")
    sys.exit(0 if diff < 2e-3 and spread > 0.05 else 1)


if __name__ == "__main__":
    main()
