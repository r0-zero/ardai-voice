#!/usr/bin/env python3
"""Train the "ardai" wake word for ardai-voiced, on this PC, from local audio only.

The classifier sits on openWakeWord's two fixed models (melspectrogram.onnx and
embedding_model.onnx): it reads the last 16 embeddings (1.28 s) and says how sure it is
that the name was just said. ardai-voiced runs the same pipeline in C (src/oww.c).

Data, all local:
  positives  the name said by Supertonic 3's ten voices in Turkish and English, at several
             speeds, plus your own clips (ardai-voice record ardai), weighted up, plus the
             wakes ardai-voiced heard and confirmed (data/wake-heard)
  negatives  sentences and names that sound close ("Arda", "arada", "aday", ...) by the
             same voices, your own speech (ardai-voice record speech), the false wakes
             ardai-voiced saved (data/false-wakes), noise, silence, and any WAV/FLAC folders
             you add with --negatives (Common Voice Turkish, podcasts, desktop audio)
Everything is mixed with noise and room echo at random levels.

Needs: numpy, onnx, onnxruntime, sherpa-onnx (Python), soundfile. No torch, no network.

  python3 train.py --models /data/models/voice --data /data/ardai/voice
  python3 train.py ... --negatives /data/corpora/commonvoice-tr/clips --steps 6000

Writes data/wakeword/ardai.onnx and ardai.json (scores and the suggested wake_threshold=).
"""
import argparse
import glob
import hashlib
import json
import math
import os
import random
import re
import sys
import time

import numpy as np

SR = 16000
WIN = 16          # embeddings per window
EMB = 96
STEP = 1280        # samples per stream step, as in src/oww.c
CTX = 480          # samples of the step before that the mel model also reads
MEL_WIN = 76       # mel frames per embedding
CLIP = STEP * 26   # audio per positive window: 16 embeddings need 76 + 15 * 8 frames

NAME_TEXTS = ["ardai", "Ardai.", "Ardai,", "Ardai?", "Ardai!", "Hey ardai.", "Ardai ardai.",
              "Tamam ardai.", "Ardaaai.", "ardai"]
# close to the name, or the start of everyday sentences: these must not wake ardai
NEAR_TEXTS = ["Arda.", "Arda!", "Arda'yı gördün mü?", "Arda'ya söyle.", "arada bir",
              "aday", "Ardahan", "hadi", "haydi", "radyo", "arka", "Ardıç", "Aydın",
              "ardı ardına", "Arda, gel.", "Arda'nın", "ardiye", "artı", "ar dağı", "yardım",
              "Hey Arda.", "Tamam Arda.", "Ardalı", "Ada", "Adana", "Ankara", "arduino",
              "hard drive", "already", "Arthur", "are they", "our day", "hard day"]
SENTENCES = [
    "Bugün hava çok güzel, dışarı çıkalım mı?", "Akşam yemeğinde ne yiyelim?",
    "Toplantı saat üçte başlıyor.", "Şu dosyayı bana gönderir misin?",
    "Annemle konuşuyordum, birazdan geliyorum.", "Bilgisayar yine yavaşladı.",
    "Bu hafta sonu ne yapıyorsun?", "Kodu derledim ama testler geçmedi.",
    "Yarın sabah erken kalkmam lazım.", "Kahve ister misin?", "Maç kaçta başlıyor?",
    "Bu şarkıyı çok seviyorum.", "Telefonumu nereye koydum?", "Kapıyı kapatır mısın?",
    "Ekranı biraz kıs.", "Merhaba, nasılsın?", "Tamam, anladım.", "Evet, olur.",
    "Hayır, istemiyorum.", "Biraz bekle, hemen geliyorum.", "Çok yorgunum bugün.",
    "Haberleri izledin mi?", "Faturayı ödedim mi acaba?", "Yine mi yağmur yağıyor?",
    "Can you send me the file?", "The build is broken again.", "Let's meet at three.",
    "I think it works now.", "What did you say?", "That sounds good to me.",
    "Did you push the branch?", "Turn the music down a bit.", "Okay, let's do it.",
]


def log(*a):
    print(*a, flush=True)


# ---- audio ----

def read_audio(path):
    import soundfile as sf
    x, sr = sf.read(path, dtype="float32", always_2d=True)
    x = x[:, 0]
    if sr != SR:
        x = resample(x, sr, SR)
    return x


def resample(x, sr, to):
    """Band-limited resampling (FFT), rolled off like a sound card's filter.

    A plain interpolation folds everything above the new Nyquist frequency back into the
    band the mel model hears, and a model trained on that learns the fold instead of the
    voice. A brick wall at Nyquist is wrong the other way: a model can learn the last few
    hundred Hz that real microphones (and sox) cut. Both miss the same words from a mic."""
    if sr == to or len(x) == 0:
        return x
    n = int(round(len(x) * to / sr))
    X = np.fft.rfft(x.astype(np.float64))
    Y = np.zeros(n // 2 + 1, np.complex128)
    k = min(len(X), len(Y))
    Y[:k] = X[:k]
    f = np.fft.rfftfreq(n, 1.0 / to)
    ny = min(sr, to) / 2
    Y *= np.clip((0.97 * ny - f) / (0.07 * ny), 0, 1)  # flat to 90%, gone at 97%
    return (np.fft.irfft(Y, n) * (n / len(x))).astype(np.float32)


def colour(x, rng):
    """A random microphone and room: a low-pass between 3.4 and 7.8 kHz and a tilt, so no
    single band decides the score."""
    X = np.fft.rfft(x.astype(np.float64))
    f = np.fft.rfftfreq(len(x), 1.0 / SR)
    cut = rng.uniform(3400, 7800)
    g = 1.0 / (1.0 + (f / cut) ** rng.uniform(4, 12))
    tilt = rng.uniform(-6, 6)  # dB per 4 kHz
    g *= 10 ** (tilt * (f - 2000) / 4000 / 20)
    if rng.random() < 0.5:  # a cheap mic: weak bass
        g *= 1.0 / (1.0 + (rng.uniform(80, 300) / np.maximum(f, 1)) ** 2)
    return np.fft.irfft(X * g, len(x)).astype(np.float32)


def noise(n, rng, kind=None):
    kind = kind or rng.choice(["white", "pink", "brown"])
    w = rng.standard_normal(n).astype(np.float32)
    if kind == "white":
        y = w
    elif kind == "pink":
        f = np.fft.rfft(w)
        f /= np.maximum(1.0, np.sqrt(np.arange(len(f))))
        y = np.fft.irfft(f, n)
    else:
        y = np.cumsum(w)
        y -= np.convolve(y, np.ones(800) / 800, mode="same")
    return (y / (np.std(y) + 1e-9)).astype(np.float32)


def reverb(x, rng):
    """A synthetic room: exponentially decaying noise, 0.1-0.6 s."""
    t60 = rng.uniform(0.1, 0.6)
    n = int(SR * t60)
    ir = rng.standard_normal(n).astype(np.float32) * np.exp(-6.9 * np.arange(n) / n)
    ir[0] = 1.0
    ir /= np.sqrt(np.sum(ir ** 2))
    y = np.convolve(x, ir)[: len(x)]
    return y.astype(np.float32)


def augment(x, rng, background=None):
    x = x.copy()
    if rng.random() < 0.5:
        x = resample(x, SR, int(SR * rng.uniform(0.9, 1.1)))  # speed and pitch
    if rng.random() < 0.5:
        x = reverb(x, rng)
    if rng.random() < 0.7:
        x = colour(x, rng)
    peak = np.max(np.abs(x)) + 1e-9
    x = x / peak * rng.uniform(0.05, 0.9)
    if rng.random() < 0.85:
        snr = rng.uniform(3, 30)
        if background is not None and len(background) > len(x) and rng.random() < 0.5:
            s = rng.integers(0, len(background) - len(x))
            nz = background[s:s + len(x)].copy()
            nz /= np.std(nz) + 1e-9
        else:
            nz = noise(len(x), rng)
        x = x + nz * (np.std(x) + 1e-9) / (10 ** (snr / 20))
    return np.clip(x, -1, 1).astype(np.float32)


def place_end(x, rng, n=CLIP):
    """The clip at the end of an n-sample window, with 0-0.25 s after it."""
    tail = int(rng.uniform(0, 0.25) * SR)
    x = x[-(n - tail):] if len(x) > n - tail else x
    out = np.zeros(n, np.float32)
    end = n - tail
    out[end - len(x):end] = x
    return out


# ---- speech synthesis ----

class Espeak:
    """IPA phonemes from libespeak-ng, the way src/tts.c makes them for Piper voices."""

    def __init__(self):
        import ctypes
        import ctypes.util
        name = ctypes.util.find_library("espeak-ng") or "libespeak-ng.so.1"
        self.lib = ctypes.CDLL(name)
        self.lib.espeak_Initialize.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_char_p,
                                               ctypes.c_int]
        self.lib.espeak_SetVoiceByName.argtypes = [ctypes.c_char_p]
        self.lib.espeak_TextToPhonemes.argtypes = [ctypes.POINTER(ctypes.c_void_p),
                                                   ctypes.c_int, ctypes.c_int]
        self.lib.espeak_TextToPhonemes.restype = ctypes.c_char_p
        if self.lib.espeak_Initialize(2, 0, None, 0x8000) < 0:  # synchronous, don't exit
            raise OSError("espeak_Initialize failed")
        self.ct = ctypes
        self.voice = None

    def sentences(self, text, lang):
        ct = self.ct
        if self.voice != lang:
            if self.lib.espeak_SetVoiceByName(b"en-us" if lang == "en" else lang.encode()):
                raise OSError(f"no espeak-ng voice for {lang}")
            self.voice = lang
        raw = ct.create_string_buffer(text.encode())
        ptr = ct.c_void_p(ct.addressof(raw))
        out, cur = [], ""
        while ptr.value:
            before = ptr.value - ct.addressof(raw)
            ph = self.lib.espeak_TextToPhonemes(ct.byref(ptr), 1, 0x02)  # utf-8, IPA
            after = ptr.value - ct.addressof(raw) if ptr.value else len(raw.value)
            # espeak moves one character into the next clause: the mark can sit before it
            chunk = raw.value[before:after].decode(errors="ignore").rstrip()
            m = re.search(r"([.?!,:;])\s*" + (r"\S?" if ptr.value else "") + r"\s*$", chunk)
            punct = m.group(1) if m else ""
            ph = re.sub(r"\([a-z-]{1,6}\)", "", (ph or b"").decode(errors="ignore"))
            cur += ph.replace("\n", "") + punct
            if punct in (",", ":", ";"):
                cur += " "
            if punct in (".", "?", "!") or not ptr.value:
                if cur.strip():
                    out.append([ord(c) for c in cur.rstrip()])
                cur = ""
        return out


class Voices:
    """Every local voice that can say the name: Supertonic 3's ten, plus any Piper voices
    under the models folder (vits-piper-*; they need libespeak-ng)."""

    def __init__(self, models, threads):
        import sherpa_onnx
        self.sherpa = sherpa_onnx
        self.list = []  # (engine, sid or None, languages, name)
        d = None
        for cand in sorted(glob.glob(os.path.join(models, "*supertonic*"))):
            if os.path.isdir(cand):
                d = cand
        if not d:
            sys.exit(f"no Supertonic model under {models} (ardai-voice-models downloads it)")

        def f(name):
            p = os.path.join(d, name + ".int8.onnx")
            return p if os.path.exists(p) else os.path.join(d, name + ".onnx")

        cfg = sherpa_onnx.OfflineTtsConfig(model=sherpa_onnx.OfflineTtsModelConfig(
            supertonic=sherpa_onnx.OfflineTtsSupertonicModelConfig(
                duration_predictor=f("duration_predictor"), text_encoder=f("text_encoder"),
                vector_estimator=f("vector_estimator"), vocoder=f("vocoder"),
                tts_json=os.path.join(d, "tts.json"),
                unicode_indexer=os.path.join(d, "unicode_indexer.bin"),
                voice_style=os.path.join(d, "voice.bin")),
            num_threads=threads))
        self.supertonic = sherpa_onnx.OfflineTts(cfg)
        for sid in range(self.supertonic.num_speakers):
            self.list.append((self.supertonic, sid, ("tr", "en"), f"supertonic-{sid}"))
        self.espeak = None
        for pd in sorted(glob.glob(os.path.join(models, "vits-piper-*"))):
            onnx = sorted(glob.glob(os.path.join(pd, "*.onnx")))
            lang = os.path.basename(pd)[len("vits-piper-"):][:2]
            if not onnx or not os.path.exists(os.path.join(pd, "tokens.txt")):
                continue
            try:
                if self.espeak is None:
                    self.espeak = Espeak()
                self.espeak.sentences("test", lang)
            except OSError as ex:
                log(f"  skip {os.path.basename(pd)}: {ex}")
                continue
            vc = sherpa_onnx.OfflineTtsConfig(model=sherpa_onnx.OfflineTtsModelConfig(
                vits=sherpa_onnx.OfflineTtsVitsModelConfig(
                    model=onnx[0], tokens=os.path.join(pd, "tokens.txt")),
                num_threads=threads))
            self.list.append((sherpa_onnx.OfflineTts(vc), None, (lang,), os.path.basename(pd)))
        self.n = len(self.list)

    def say(self, text, voice, lang, speed, steps=4):
        tts, sid, langs, _ = self.list[voice]
        if lang not in langs:
            lang = langs[0]
        g = self.sherpa.GenerationConfig()
        g.speed = speed
        if sid is not None:
            g.sid, g.num_steps = sid, steps
            g.extra = {"lang": lang}
        else:
            g.phoneme_codepoints = self.espeak.sentences(text, lang)
        a = tts.generate(text, g)
        x = np.asarray(a.samples, np.float32)
        # trim the quiet ends
        idx = np.where(np.abs(x) > 0.02)[0]
        if len(idx):
            x = x[max(0, idx[0] - 800): idx[-1] + 1600]
        return resample(x, a.sample_rate, SR)


def synth_set(voices, texts, count, rng, cache, tag):
    """count clips of texts by every voice, both languages, several speeds (cached)."""
    os.makedirs(cache, exist_ok=True)
    out = []
    jobs = []
    for i in range(count):
        jobs.append((texts[i % len(texts)], i % voices.n, "tr" if (i // voices.n) % 3 else "en",
                     round(float(rng.uniform(0.8, 1.25)), 2)))
    t0 = time.time()
    for k, (text, sid, lang, speed) in enumerate(jobs):
        name = voices.list[sid][3]
        who = sid if voices.list[sid][1] == sid else name  # Supertonic keys stay as before
        digest = hashlib.sha1(repr((text, who, lang, speed)).encode()).hexdigest()[:16]
        path = os.path.join(cache, f"{tag}-v3-{digest}.npy")
        if os.path.exists(path):
            out.append((text, name, np.load(path)))
            continue
        x = voices.say(text, sid, lang, speed)
        np.save(path, x)
        out.append((text, name, x))
        if k % 50 == 0:
            log(f"  {tag}: {k}/{len(jobs)} ({time.time() - t0:.0f} s)")
    return out


# ---- features ----

class Features:
    def __init__(self, models, threads):
        import onnxruntime as ort
        so = ort.SessionOptions()
        so.intra_op_num_threads = threads
        base = os.path.join(models, "openwakeword")
        if not os.path.exists(os.path.join(base, "melspectrogram.onnx")):
            base = models
        self.mel = ort.InferenceSession(os.path.join(base, "melspectrogram.onnx"), so)
        self.emb = ort.InferenceSession(os.path.join(base, "embedding_model.onnx"), so)

    def embeddings(self, x):
        """[n, 96] embeddings of an audio array (float in [-1, 1]), one per 1280 samples.

        This mirrors ardai-voiced's stream exactly (src/oww.c): the mel model runs on
        each 1280-sample step plus the 480 samples before it, one step at a time, and an
        embedding reads the last 76 mel frames after each step. Running the mel model on
        a whole clip gives other numbers: it clamps every frame to 80 dB under the
        loudest frame of its input, so quiet audio looks different in a long input than
        in a short step. The steps are aligned to the end of x.
        """
        pcm = (np.clip(x, -1, 1) * 32767).astype(np.int16).astype(np.float32)
        n = (len(pcm) // STEP) * STEP
        if n < STEP:
            return np.zeros((0, EMB), np.float32)
        lead = np.random.default_rng(len(pcm)).uniform(-3, 3, CTX).astype(np.float32)
        pcm = np.concatenate([lead, pcm[len(pcm) - n:]])
        frames = []
        for k in range(n // STEP):
            c = pcm[k * STEP: k * STEP + CTX + STEP]
            frames.append(self.mel.run(None, {"input": c[None, :]})[0].reshape(-1, 32))
        m = np.concatenate(frames) / 10.0 + 2.0
        per = frames[0].shape[0]
        ends = range(MEL_WIN + (-MEL_WIN) % per, m.shape[0] + 1, per)
        wins = [m[e - MEL_WIN:e] for e in ends]
        if not wins:
            return np.zeros((0, EMB), np.float32)
        b = np.stack(wins)[:, :, :, None].astype(np.float32)
        out = []
        for i in range(0, len(b), 256):
            out.append(self.emb.run(None, {"input_1": b[i:i + 256]})[0].reshape(-1, EMB))
        return np.concatenate(out)

    def last_window(self, x):
        e = self.embeddings(x)
        return e[-WIN:] if len(e) >= WIN else None

    def windows(self, x, every=1):
        e = self.embeddings(x)
        return [e[i:i + WIN] for i in range(0, len(e) - WIN + 1, every)]


# ---- the classifier: numpy MLP, exported as ONNX ----

def layernorm(h, g, b):
    mu = h.mean(-1, keepdims=True)
    var = h.var(-1, keepdims=True)
    return (h - mu) / np.sqrt(var + 1e-5) * g + b, mu, var


class MLP:
    """1536 -> H -> LN -> ReLU -> H -> LN -> ReLU -> 1 -> sigmoid (openWakeWord's shape)."""

    def __init__(self, hidden, rng):
        def w(i, o):
            return (rng.standard_normal((i, o)) * math.sqrt(2.0 / i)).astype(np.float32)
        self.p = {"w1": w(WIN * EMB, hidden), "b1": np.zeros(hidden, np.float32),
                  "g1": np.ones(hidden, np.float32), "c1": np.zeros(hidden, np.float32),
                  "w2": w(hidden, hidden), "b2": np.zeros(hidden, np.float32),
                  "g2": np.ones(hidden, np.float32), "c2": np.zeros(hidden, np.float32),
                  "w3": w(hidden, 1), "b3": np.zeros(1, np.float32)}
        self.m = {k: np.zeros_like(v) for k, v in self.p.items()}
        self.v = {k: np.zeros_like(v) for k, v in self.p.items()}
        self.t = 0

    def forward(self, x, keep=False):
        p = self.p
        z1 = x @ p["w1"] + p["b1"]
        n1, mu1, v1 = layernorm(z1, p["g1"], p["c1"])
        a1 = np.maximum(n1, 0)
        z2 = a1 @ p["w2"] + p["b2"]
        n2, mu2, v2 = layernorm(z2, p["g2"], p["c2"])
        a2 = np.maximum(n2, 0)
        z3 = a2 @ p["w3"] + p["b3"]
        y = 1 / (1 + np.exp(-np.clip(z3, -30, 30)))
        if keep:
            self.cache = (x, z1, n1, mu1, v1, a1, z2, n2, mu2, v2, a2)
        return y[:, 0]

    @staticmethod
    def ln_back(dn, z, mu, var, g):
        n = z.shape[-1]
        xh = (z - mu) / np.sqrt(var + 1e-5)
        dg = (dn * xh).sum(0)
        db = dn.sum(0)
        dxh = dn * g
        dz = (1.0 / n) / np.sqrt(var + 1e-5) * (n * dxh - dxh.sum(-1, keepdims=True)
                                                - xh * (dxh * xh).sum(-1, keepdims=True))
        return dz, dg, db

    def step(self, x, y, wts, lr, l2=1e-3):
        p = self.p
        out = self.forward(x, keep=True)
        x, z1, n1, mu1, v1, a1, z2, n2, mu2, v2, a2 = self.cache
        eps = 1e-7
        loss = -np.mean(wts * (y * np.log(out + eps) + (1 - y) * np.log(1 - out + eps)))
        dz3 = ((out - y) * wts / len(y))[:, None]
        g = {"w3": a2.T @ dz3, "b3": dz3.sum(0)}
        da2 = dz3 @ p["w3"].T
        dn2 = da2 * (n2 > 0)
        dz2, g["g2"], g["c2"] = self.ln_back(dn2, z2, mu2, v2, p["g2"])
        g["w2"], g["b2"] = a1.T @ dz2, dz2.sum(0)
        da1 = dz2 @ p["w2"].T
        dn1 = da1 * (n1 > 0)
        dz1, g["g1"], g["c1"] = self.ln_back(dn1, z1, mu1, v1, p["g1"])
        g["w1"], g["b1"] = x.T @ dz1, dz1.sum(0)
        self.t += 1
        for k in p:
            if k.startswith("w"):
                g[k] = g[k] + l2 * p[k]
            self.m[k] = 0.9 * self.m[k] + 0.1 * g[k]
            self.v[k] = 0.999 * self.v[k] + 0.001 * g[k] ** 2
            mh = self.m[k] / (1 - 0.9 ** self.t)
            vh = self.v[k] / (1 - 0.999 ** self.t)
            p[k] -= (lr * mh / (np.sqrt(vh) + 1e-8)).astype(np.float32)
        return loss

    def onnx(self, path):
        import onnx
        from onnx import TensorProto, helper, numpy_helper
        p = self.p
        inits = [numpy_helper.from_array(v.astype(np.float32), k) for k, v in p.items()]
        inits.append(numpy_helper.from_array(np.array([1, WIN * EMB], np.int64), "shape"))
        nodes = [
            helper.make_node("Reshape", ["x", "shape"], ["f"]),
            helper.make_node("Gemm", ["f", "w1", "b1"], ["z1"]),
            helper.make_node("LayerNormalization", ["z1", "g1", "c1"], ["n1"], axis=-1,
                             epsilon=1e-5),
            helper.make_node("Relu", ["n1"], ["a1"]),
            helper.make_node("Gemm", ["a1", "w2", "b2"], ["z2"]),
            helper.make_node("LayerNormalization", ["z2", "g2", "c2"], ["n2"], axis=-1,
                             epsilon=1e-5),
            helper.make_node("Relu", ["n2"], ["a2"]),
            helper.make_node("Gemm", ["a2", "w3", "b3"], ["z3"]),
            helper.make_node("Sigmoid", ["z3"], ["score"]),
        ]
        g = helper.make_graph(
            nodes, "ardai_wakeword",
            [helper.make_tensor_value_info("x", TensorProto.FLOAT, [1, WIN, EMB])],
            [helper.make_tensor_value_info("score", TensorProto.FLOAT, [1, 1])], inits)
        m = helper.make_model(g, opset_imports=[helper.make_opsetid("", 17)],
                              producer_name="ardai-voice")
        m.ir_version = 8
        onnx.checker.check_model(m)
        onnx.save(m, path)


# ---- main ----

def wavs(d):
    out = []
    for ext in ("wav", "flac", "ogg", "mp3"):
        out += glob.glob(os.path.join(d, "**", "*." + ext), recursive=True)
    return sorted(out)


def stream_scores(model, feats, neg_audio):
    """The score of every 80 ms step of each long negative audio, and its hours."""
    out, hours = [], 0.0
    for x in neg_audio:
        if len(x) < CLIP:
            continue
        w = feats.windows(x)
        if not w:
            continue
        hours += len(x) / SR / 3600
        out.append(model.forward(np.stack(w).reshape(len(w), -1)))
    return out, hours


def false_accepts(scores, hours, thr):
    """Detections per hour, with ardai-voiced's 1 s refractory time after each."""
    hits = 0
    for s in scores:
        i = 0
        while i < len(s):
            if s[i] >= thr:
                hits += 1
                i += 13  # about 1 s
            else:
                i += 1
    return hits / hours if hours else float("nan")


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--models", default="/data/models/voice")
    ap.add_argument("--data", default="/data/ardai/voice")
    ap.add_argument("--negatives", action="append", default=[],
                    help="folder of WAV/FLAC with speech or sound that is not the name")
    ap.add_argument("--synth-positives", type=int, default=600)
    ap.add_argument("--synth-negatives", type=int, default=600)
    ap.add_argument("--synth-near", type=int, default=900,
                    help="clips of names that sound close (Arda, arada, ...)")
    ap.add_argument("--augment", type=int, default=8, help="noisy copies per clip")
    ap.add_argument("--own-weight", type=int, default=6,
                    help="extra copies of your own recordings (they matter most)")
    ap.add_argument("--eval", action="append", default=[],
                    help="folder of long real audio without the name, only for the score")
    ap.add_argument("--hidden", type=int, default=64)
    ap.add_argument("--feature-noise", type=float, default=0.25,
                    help="noise on the embeddings while training, as a share of their spread: "
                         "more finds the name in voices it never heard, less keeps close "
                         "names apart")
    ap.add_argument("--steps", type=int, default=4000)
    ap.add_argument("--threads", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--out", default=None, help="default: DATA/wakeword/ardai.onnx")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--holdout-voice", default="",
                    help="leave the voices whose name holds this out of training and score on "
                         "them: how the model does on a voice it never heard (fahrettin, ...)")
    a = ap.parse_args()
    rng = np.random.default_rng(a.seed)
    random.seed(a.seed)
    out = a.out or os.path.join(a.data, "wakeword", "ardai.onnx")
    os.makedirs(os.path.dirname(out), exist_ok=True)
    cache = os.path.join(a.data, "wakeword", "cache")

    feats = Features(a.models, a.threads)
    voices = Voices(a.models, a.threads)
    log(f"voices: {voices.n} ({', '.join(v[3] for v in voices.list if v[1] is None) or 'Supertonic only'})")

    log("positives: synthesizing the name")
    def by_voice(clips):
        """the clips of the voices to train on, and of the held-out voice"""
        hold = a.holdout_voice
        return ([x for _, v, x in clips if not hold or hold not in v],
                [x for _, v, x in clips if hold and hold in v])

    pos_syn, pos_hold = by_voice(synth_set(voices, NAME_TEXTS, a.synth_positives, rng, cache,
                                           "pos"))
    own_pos = [read_audio(p) for p in wavs(os.path.join(a.data, "recordings", "ardai"))]
    # what ardai-voiced heard before the classifier fired and Whisper confirmed (1.8 s)
    own_pos += [read_audio(p)[-int(SR * 1.8):]
                for p in wavs(os.path.join(a.data, "wake-heard"))]
    log(f"  {len(pos_syn)} synthetic, {len(own_pos)} of yours")

    log("negatives: close names and everyday sentences")
    neg_near, near_hold = by_voice(synth_set(voices, NEAR_TEXTS, a.synth_near, rng, cache,
                                             "near"))
    neg_syn, syn_hold = by_voice(synth_set(voices, SENTENCES, a.synth_negatives, rng, cache,
                                           "neg"))
    if a.holdout_voice:
        log(f"  held out {a.holdout_voice}: {len(pos_hold)} names, "
            f"{len(near_hold) + len(syn_hold)} other clips, for the scores only")
    own_neg = [read_audio(p) for p in wavs(os.path.join(a.data, "recordings", "speech"))]
    own_neg += [read_audio(p) for p in wavs(os.path.join(a.data, "false-wakes"))]
    ext_neg = []
    for d in a.negatives:
        for p in wavs(d):
            try:
                ext_neg.append(read_audio(p))
            except Exception as ex:  # a broken file is skipped, not fatal
                log(f"  skip {p}: {ex}")
    log(f"  {len(neg_syn)} synthetic, {len(own_neg)} of yours, {len(ext_neg)} from --negatives")
    background = np.concatenate(ext_neg + own_neg) if (ext_neg or own_neg) else None

    # hold out a fifth of every source for the scores
    def split(xs):
        xs = list(xs)
        random.shuffle(xs)
        k = max(1, len(xs) // 5) if len(xs) >= 5 else 0
        return xs[k:], xs[:k]

    ps_tr, ps_te = split(pos_syn)
    po_tr, po_te = split(own_pos)
    ns_tr, ns_te = split(neg_syn)
    nn_tr, nn_te = split(neg_near)
    no_tr, no_te = split(own_neg)
    ne_tr, ne_te = split(ext_neg)

    log("features")
    X, Y, W = [], [], []

    def add_pos(clips, copies, weight, label=1.0):
        for x in clips:
            for c in range(copies):
                y = augment(x, rng, background) if c else x / (np.max(np.abs(x)) + 1e-9) * 0.5
                f = feats.last_window(place_end(y, rng))
                if f is not None:
                    X.append(f.reshape(-1)), Y.append(label), W.append(weight)

    def stream(clips, k):
        """k clips one after another with short pauses, like talk in the room"""
        parts = [np.zeros(CLIP // 2, np.float32)]
        for x in random.sample(clips, min(k, len(clips))):
            parts.append(augment(x, rng, background))
            parts.append(noise(int(SR * rng.uniform(0.15, 0.9)), rng) * 0.003)
        return np.concatenate(parts)

    def add_neg(clips, copies, weight, every=2, per_stream=8):
        if not clips:
            return
        for c in range(copies):
            order = list(range(len(clips)))
            random.shuffle(order)
            for i in range(0, len(order), per_stream):
                y = stream([clips[j] for j in order[i:i + per_stream]], per_stream)
                for f in feats.windows(y, every):
                    X.append(f.reshape(-1)), Y.append(0.0), W.append(weight)

    add_pos(ps_tr, a.augment, 1.0)
    add_pos(po_tr, a.augment * a.own_weight, 1.0)
    add_neg(ns_tr, max(1, a.augment // 2), 1.0)
    add_neg(nn_tr, a.augment, 3.0)        # names that sound close: the hard part
    add_pos(nn_tr, a.augment, 3.0, label=0.0)  # ... and ending just where the name would
    add_neg(no_tr, max(1, a.augment // 2), 2.0)
    add_neg(ne_tr, 1, 1.0, every=4)
    for _ in range(200):  # noise and silence
        n = noise(CLIP * 2, rng) * float(rng.uniform(0.0005, 0.3))
        for f in feats.windows(n, 6):
            X.append(f.reshape(-1)), Y.append(0.0), W.append(1.0)
    X = np.asarray(X, np.float32)
    Y = np.asarray(Y, np.float32)
    W = np.asarray(W, np.float32)
    npos = int(Y.sum())
    log(f"  {npos} positive and {len(Y) - npos} negative windows")
    # each class weighs half
    W[Y == 1] *= (len(Y) / 2) / max(1, npos)
    W[Y == 0] *= (len(Y) / 2) / max(1, len(Y) - npos)

    log("training")
    model = MLP(a.hidden, rng)
    xstd = (X.std(0) * a.feature_noise).astype(np.float32)
    bs = 512
    for s in range(1, a.steps + 1):
        idx = rng.integers(0, len(Y), bs)
        lr = 1e-3 * (0.5 * (1 + math.cos(math.pi * s / a.steps))) + 1e-5
        # noise on the embeddings: no single clip is learned by heart
        xb = X[idx] + rng.standard_normal((bs, X.shape[1])).astype(np.float32) * xstd
        loss = model.step(xb, Y[idx], W[idx], lr)
        if s % 500 == 0 or s == a.steps:
            log(f"  step {s}/{a.steps} loss {loss:.4f}")

    log("scores on held-out audio")

    def clip_scores(clips, copies=3):
        """the best score near the end of each clip, in noise; the name ends in the last
        steps, and the daemon fires on any step over the threshold"""
        out = []
        for x in clips:
            for _ in range(copies):
                w = feats.windows(place_end(augment(x, rng, background), rng, CLIP + 3 * STEP))
                if w:
                    out.append(float(np.max(model.forward(np.stack(w[-4:]).reshape(
                        len(w[-4:]), -1)))))
        return np.asarray(out)

    held = ns_te + nn_te + no_te + ne_te
    neg_test = [stream(held, 10) for _ in range(max(6, len(held) // 2))]
    if a.eval:
        for d in a.eval:
            neg_test += [read_audio(p) for p in wavs(d)]
    neg_s, hours = stream_scores(model, feats, neg_test)
    # the near names alone, for their own line
    near_s, near_h = stream_scores(model, feats, [stream(nn_te, 6) for _ in range(6)]
                                   if nn_te else [])
    pos_syn_s, pos_own_s = clip_scores(ps_te), clip_scores(po_te, 5)
    pos_hold_s = clip_scores(pos_hold)
    hold_s, hold_h = stream_scores(model, feats, [stream(near_hold + syn_hold, 10)
                                                  for _ in range(max(1, (len(near_hold) +
                                                                         len(syn_hold)) // 4))]
                                   if near_hold or syn_hold else [])
    report = {"thresholds": {}}
    best = None
    for thr in (0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9, 0.95):
        fa = false_accepts(neg_s, hours, thr)
        fa_near = false_accepts(near_s, near_h, thr)
        r_syn = float(np.mean(pos_syn_s >= thr)) if len(pos_syn_s) else float("nan")
        r_own = float(np.mean(pos_own_s >= thr)) if len(pos_own_s) else float("nan")
        report["thresholds"][str(thr)] = {"recall_synthetic": r_syn, "recall_yours": r_own,
                                          "false_wakes_per_hour": fa,
                                          "false_wakes_per_hour_close_names": fa_near}
        line = (f"  threshold {thr:.2f}: recall synthetic {r_syn:.2%}, yours "
                f"{'-' if math.isnan(r_own) else f'{r_own:.2%}'}, false wakes {fa:.1f}/h "
                f"(on {hours * 60:.0f} min), on close names only {fa_near:.1f}/h")
        if len(pos_hold_s):
            r_hold = float(np.mean(pos_hold_s >= thr))
            fa_hold = false_accepts(hold_s, hold_h, thr)
            report["thresholds"][str(thr)].update({"recall_held_out_voice": r_hold,
                                                   "false_wakes_per_hour_held_out_voice":
                                                   fa_hold})
            line += f"; unseen voice: recall {r_hold:.2%}, false wakes {fa_hold:.1f}/h"
        log(line)
        r = r_own if not math.isnan(r_own) else r_syn
        if fa <= 2.0 and r >= 0.95 and (best is None or abs(thr - 0.5) < abs(best - 0.5)):
            best = thr
    best = best or 0.5
    report.update({"suggested_wake_threshold": best, "test_negative_minutes":
                   sum(len(x) for x in neg_test) / SR / 60, "own_positives": len(own_pos),
                   "own_negatives": len(own_neg), "external_negatives": len(ext_neg),
                   "trained": time.strftime("%Y-%m-%dT%H:%M:%S")})
    model.onnx(out)
    with open(os.path.splitext(out)[0] + ".json", "w") as f:
        json.dump(report, f, indent=1)
    log(f"\nwrote {out}")
    log(f"suggested: wake_threshold={best} in ~/.config/phyos/ardai-voice/voice.conf")
    log("Whisper checks the name after every wake (wake_confirm=auto): a false wake costs a "
        "moment of GPU, no beep and no answer.")
    if not own_pos:
        log("tip: ardai-voice record ardai (50 clips of your own voice) makes it much better")


if __name__ == "__main__":
    main()
