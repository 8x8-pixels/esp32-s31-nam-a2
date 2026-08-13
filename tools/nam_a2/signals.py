

import os
import wave

import numpy as np

SAMPLE_RATE = 48000

GUITAR_LEVELS_DBFS = (0.0, -12.0, -24.0, -36.0, -48.0)

def read_wav_mono(path):

    with wave.open(path, "rb") as w:
        channels = w.getnchannels()
        width = w.getsampwidth()
        frames = w.getnframes()
        rate = w.getframerate()
        raw = w.readframes(frames)

    if width == 2:
        a = np.frombuffer(raw, dtype="<i2").astype(np.float64) / 32768.0
    elif width == 3:
        b = np.frombuffer(raw, dtype=np.uint8).reshape(-1, 3).astype(np.int32)
        v = b[:, 0] | (b[:, 1] << 8) | (b[:, 2] << 16)
        v = np.where(v & 0x800000, v - 0x1000000, v)
        a = v.astype(np.float64) / 8388608.0
    elif width == 4:
        a = np.frombuffer(raw, dtype="<i4").astype(np.float64) / 2147483648.0
    else:
        raise ValueError("unsupported sample width %d in %s" % (width, path))

    if channels > 1:
        a = a.reshape(-1, channels)[:, 0]
    if rate != SAMPLE_RATE:
        raise ValueError("%s is %d Hz, expected %d" % (path, rate, SAMPLE_RATE))
    return a.astype(np.float32)

def at_dbfs(x, dbfs):
    peak = float(np.max(np.abs(x)))
    if peak == 0.0:
        return x.copy()
    return (x * (10.0 ** (dbfs / 20.0)) / peak).astype(np.float32)

def _sine(n, freq, amp):
    t = np.arange(n, dtype=np.float64)
    return (amp * np.sin(2 * np.pi * freq * t / SAMPLE_RATE)).astype(np.float32)

def synth_pluck(seconds=2.0, f0=110.0, seed=0):

    rng = np.random.default_rng(seed)
    n = int(seconds * SAMPLE_RATE)
    t = np.arange(n, dtype=np.float64) / SAMPLE_RATE
    x = np.zeros(n, dtype=np.float64)
    for h in range(1, 13):
        tau = 1.6 / (1.0 + 0.55 * (h - 1))
        amp = (1.0 / h ** 1.3) * rng.uniform(0.7, 1.3)
        phase = rng.uniform(0, 2 * np.pi)
        x += amp * np.exp(-t / tau) * np.sin(2 * np.pi * f0 * h * t + phase)
    attack = np.exp(-t / 0.004) * rng.standard_normal(n) * 0.35
    x += attack
    x /= np.max(np.abs(x))
    return x.astype(np.float32)

def excitation():

    return synth_pluck(seconds=2.0, seed=0)

def calibration_set(wav_paths=()):

    sources = {}
    for path in wav_paths:
        if not os.path.isfile(path):
            raise FileNotFoundError(path)
        sources[os.path.splitext(os.path.basename(path))[0]] = read_wav_mono(path)
    real = bool(sources)
    if not real:
        sources = {"synth_pluck": synth_pluck(seed=1)}

    prefix = "guitar" if real else "synth"
    out = {}
    for name, sig in sources.items():
        for db in GUITAR_LEVELS_DBFS:
            out["%s_%s_%+.0fdBFS" % (prefix, name, db)] = at_dbfs(sig, db)

    n = SAMPLE_RATE // 2
    impulse = np.zeros(n, dtype=np.float32)
    impulse[16] = 1.0
    any_sig = next(iter(sources.values()))

    out["sine_full"] = _sine(n, 220.0, 0.999)
    out["impulse"] = impulse
    out["silence"] = np.zeros(n, dtype=np.float32)
    out["clipped"] = np.clip(at_dbfs(any_sig, 0.0) * 8.0, -1.0, 1.0).astype(np.float32)
    return out, real

def at_level(sets, dbfs):

    suffix = "%+.0fdBFS" % dbfs
    return {k: v for k, v in sets.items() if k.endswith(suffix)}
