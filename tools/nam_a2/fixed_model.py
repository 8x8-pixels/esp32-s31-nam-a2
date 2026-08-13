

import numpy as np

from scales import BC, INT16_MAX, INT16_MIN, PRELU_SHIFT, PRELU_SLOPE_Q15

HEAD_KERNEL_SIZE = 16
EXACT_LIMIT = 1 << 52       # float64 integer exactness margin
HEAD_WIDE_LIMIT = 1 << 47   # three 16-bit words, sign extended from bit 47

class Counters:

    def __init__(self):
        self.sites = {}

    def add(self, site, n):
        if n:
            self.sites[site] = self.sites.get(site, 0) + int(n)

    def total(self):
        return sum(self.sites.values())

    def __repr__(self):
        if not self.sites:
            return "no saturation"
        return ", ".join("%s=%d" % kv for kv in sorted(self.sites.items()))

def _sat16(v, counters=None, site=None):
    if counters is not None:
        counters.add(site, int(np.count_nonzero((v > INT16_MAX) | (v < INT16_MIN))))
    return np.clip(v, INT16_MIN, INT16_MAX).astype(np.int64)

def _matmul_exact(a, b):

    out = np.rint(a.astype(np.float64) @ b.astype(np.float64))
    if np.any(np.abs(out) >= EXACT_LIMIT):
        raise OverflowError("accumulator left the exact float64 range")
    return out.astype(np.int64)

def _prelu(z, counters=None):
    neg = (z * PRELU_SLOPE_Q15) >> PRELU_SHIFT
    return np.where(z >= 0, z, _sat16(neg, counters, "prelu"))

def run(sub, ms, x_q, counters=None, capture=None):

    x_q = np.asarray(x_q, dtype=np.int64)
    T = x_q.shape[0]
    C = ms.channels
    if counters is None:
        counters = Counters()

    E = ms.resid_extra
    acc = _matmul_exact(x_q.reshape(T, 1), ms.rechannel_w_q.reshape(1, C))
    resid = acc >> (ms.shift_rechannel - E)
    if capture is not None:
        capture["rechannel_resid"] = resid.copy()
    head_sum = np.zeros((T, C), dtype=np.int64)

    for li, (lay, L) in enumerate(zip(sub.layers, ms.layers)):
        K = lay.kernel_size
        D = lay.dilation
        pad = (K - 1) * D

        r_hi = _sat16(resid >> E, counters, "ring_write")
        r_lo = resid - ((resid >> E) << E)
        layer_in = r_hi
        hist = np.vstack([np.zeros((pad, C), dtype=np.int64), layer_in])

        acc = np.zeros((T, C), dtype=np.int64)
        for k in range(K):
            back = (K - 1 - k) * D
            seg = hist[pad - back: pad - back + T]
            acc += _matmul_exact(seg, np.asarray(L.conv_w_q[k]))
        acc += _matmul_exact(x_q.reshape(T, 1), L.mixin_w_q.reshape(1, C))
        acc += L.conv_b_q * BC

        z = _sat16(acc >> L.shift_conv, counters, "conv_readback")
        z = _prelu(z, counters)

        if capture is not None and capture.get("layer") == li:
            capture["hist"] = hist.copy()
            capture["pad"] = pad
            capture["resid_in"] = resid.copy()
            capture["z"] = z.copy()

        z_h = _sat16(acc >> (L.shift_conv + L.shift_head_extra), counters, "head_readback_pre")
        z_h = _prelu(z_h, counters)
        if capture is not None and capture.get("layer") == li:
            capture["head_sum_in"] = head_sum.copy()
        head_sum = _sat16(head_sum + z_h, counters, "head_sum_add")

        acc1 = _matmul_exact(z, L.l1x1_w_q)
        acc1 += L.l1x1_b_q * BC
        acc1 += r_hi * L.rc_hi + r_lo * L.rc
        resid = acc1 >> L.shift_1x1
        if np.any(np.abs(resid) >= (1 << 31)):
            raise OverflowError("residual accumulator exceeds int32")

        if capture is not None and capture.get("layer") == li:
            capture["z_h"] = z_h.copy()
            capture["head_sum_out"] = head_sum.copy()
            capture["resid_out"] = resid.copy()

    padh = HEAD_KERNEL_SIZE - 1
    hh = np.vstack([np.zeros((padh, C), dtype=np.int64), head_sum])
    lane_acc = np.zeros((T, C), dtype=np.int64)
    for k in range(HEAD_KERNEL_SIZE):
        back = padh - k
        seg = hh[padh - back: padh - back + T]
        lane_acc += seg * np.asarray(ms.head_w_q[k], dtype=np.int64)

    if np.any(np.abs(lane_acc) >= HEAD_WIDE_LIMIT):
        raise OverflowError("head lane partial exceeds the 48-bit readback")

    acc64 = lane_acc.sum(axis=1) + ms.head_b_q64
    out = _sat16(acc64 >> ms.shift_head, counters, "head_readback")
    if capture is not None:
        capture["head_hist"] = hh.copy()
        capture["head_pad"] = padh
        capture["out"] = out.copy()
    return out.astype(np.int16), counters

def to_q15(x):

    return np.clip(np.rint(np.asarray(x, dtype=np.float64) * 32768.0),
                   INT16_MIN, INT16_MAX).astype(np.int16)

def from_q15(x):
    return np.asarray(x, dtype=np.float64) / 32768.0
