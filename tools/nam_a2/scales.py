

from dataclasses import dataclass, field

import numpy as np

SIZING_LEVEL_DBFS = -6.0
HEADROOM = 1.0
RESID_EXTRA = 8

INT16_MAX = 32767
INT16_MIN = -32768
BC = 1 << 14            # broadcast constant used to inject biases
PRELU_SLOPE_Q15 = 328   # 0.01 in Q15
PRELU_SHIFT = 15
Q_INPUT = 15            # PCM is Q15
RC_MAX_EXP = 14         # RC = 2^e must fit int16
Q_MAX = 30

class Infeasible(Exception):
    pass

def _fits_int16(a):
    return bool(np.all(a >= INT16_MIN) and np.all(a <= INT16_MAX))

def _q_for(max_abs, headroom=1.0):

    if max_abs <= 0:
        return Q_MAX
    return min(Q_MAX, int(np.floor(np.log2(INT16_MAX / (max_abs * headroom)))))

def _quantize(values, q):
    return np.rint(np.asarray(values, dtype=np.float64) * (2.0 ** q)).astype(np.int64)

@dataclass
class LayerScales:
    qs_in: int
    qs_out: int
    qz: int
    qw_conv: int
    qacc: int
    shift_conv: int
    shift_head_extra: int
    conv_w_q: object          # [K][Cin][Cout]
    conv_b_q: object          # [Cout]
    mixin_w_q: object         # [Cout]
    qw_mixin: int

    qw_l1x1: int
    qacc1: int
    shift_1x1: int      # already reduced by resid_extra
    rc_exp: int         # low-lane constant exponent
    rc: int             # low-lane constant, 2**rc_exp
    rc_hi_exp: int      # high-lane constant exponent, rc_exp + resid_extra
    rc_hi: int
    l1x1_w_q: object          # [Cin][Cout]
    l1x1_b_q: object          # [Cout]

@dataclass
class ModelScales:
    channels: int
    qs: int
    qz: int
    qh: int
    headroom: float

    qw_rechannel: int
    shift_rechannel: int
    rechannel_w_q: object

    per_layer: bool = True
    resid_extra: int = 0
    qs_list: list = field(default_factory=list)   # qs_list[li] enters layer li
    qz_list: list = field(default_factory=list)

    layers: list = field(default_factory=list)

    qw_head: int = 0
    qhacc: int = 0
    shift_head: int = 0
    head_w_q: object = None    # [16][C], head_scale folded in
    head_b_q64: int = 0

    notes: list = field(default_factory=list)

def _layer_scales(lay, qs_in, qs_out, qz, qh, resid_extra=0):
    C = len(lay.conv_b)

    conv_w = np.asarray(lay.conv_w, dtype=np.float64)      # [K][Cin][Cout]
    mixin_w = np.asarray(lay.mixin_w, dtype=np.float64)
    conv_b = np.asarray(lay.conv_b, dtype=np.float64)

    qw_conv_start = _q_for(float(np.max(np.abs(conv_w))))
    for qw_conv in range(qw_conv_start, qw_conv_start - 24, -1):
        qacc = qw_conv + qs_in
        shift_conv = qacc - qz
        if shift_conv < 0:
            continue
        shift_head_extra = qacc - qh - shift_conv
        if shift_head_extra < 0:
            continue
        qw_mixin = qacc - Q_INPUT
        mixin_q = _quantize(mixin_w, qw_mixin)
        b_q = _quantize(conv_b, qacc - 14)
        conv_q = _quantize(conv_w, qw_conv)
        if _fits_int16(mixin_q) and _fits_int16(b_q) and _fits_int16(conv_q):
            break
    else:
        raise Infeasible("no conv scale satisfies mixin and bias for this layer")

    l1x1_w = np.asarray(lay.l1x1_w, dtype=np.float64)      # [Cin][Cout]
    l1x1_b = np.asarray(lay.l1x1_b, dtype=np.float64)

    qw_l1x1_start = _q_for(float(np.max(np.abs(l1x1_w))))
    for qw_l1x1 in range(qw_l1x1_start, qw_l1x1_start - 24, -1):
        qacc1 = qw_l1x1 + qz
        rc_hi_exp = qacc1 - qs_in
        rc_exp = rc_hi_exp - resid_extra
        shift_1x1 = qacc1 - qs_out - resid_extra
        if rc_exp < 0 or rc_hi_exp > RC_MAX_EXP or shift_1x1 < 0:
            continue
        lb_q = _quantize(l1x1_b, qacc1 - 14)
        lw_q = _quantize(l1x1_w, qw_l1x1)
        if _fits_int16(lb_q) and _fits_int16(lw_q):
            break
    else:
        raise Infeasible("no 1x1 scale satisfies the residual fold for this layer")

    return LayerScales(
        qs_in=qs_in, qs_out=qs_out, qz=qz,
        qw_conv=qw_conv, qacc=qacc, shift_conv=shift_conv,
        shift_head_extra=shift_head_extra,
        conv_w_q=conv_q, conv_b_q=b_q, mixin_w_q=mixin_q, qw_mixin=qw_mixin,
        qw_l1x1=qw_l1x1, qacc1=qacc1, shift_1x1=shift_1x1, rc_exp=rc_exp,
        rc=1 << rc_exp, rc_hi_exp=rc_hi_exp, rc_hi=1 << rc_hi_exp,
        l1x1_w_q=lw_q, l1x1_b_q=lb_q)

def build(sub, obs, headroom=HEADROOM, per_layer=True, resid_extra=RESID_EXTRA):

    C = sub.channels
    n = len(sub.layers)

    qh = _q_for(obs["head_sum"], headroom)

    if per_layer:
        qz_list = [max(_q_for(obs["z_layer"][i], headroom), qh) for i in range(n)]
        qs_list = [_q_for(obs["layer_in_init"], headroom)]
        qs_list += [_q_for(obs["layer_in_layer"][i], headroom) for i in range(n)]
    else:
        qz = min(_q_for(obs["z"], headroom), qh)
        qs = _q_for(obs["layer_in"], headroom)
        qz_list = [qz] * n
        qs_list = [qs] * (n + 1)
        qh = qz

    ms = ModelScales(channels=C, qs=qs_list[0], qz=qz_list[0], qh=qh,
                     headroom=headroom, qw_rechannel=0, shift_rechannel=0,
                     rechannel_w_q=None, per_layer=per_layer,
                     qs_list=qs_list, qz_list=qz_list, resid_extra=resid_extra)

    rech = np.asarray(sub.rechannel_w, dtype=np.float64)
    qw_rech_start = _q_for(float(np.max(np.abs(rech))))
    for qw_rech in range(qw_rech_start, qw_rech_start - 24, -1):
        shift_rech = qw_rech + Q_INPUT - qs_list[0]
        if shift_rech < 0:
            continue
        rq = _quantize(rech, qw_rech)
        if _fits_int16(rq):
            break
    else:
        raise Infeasible("no rechannel scale")
    ms.qw_rechannel = qw_rech
    ms.shift_rechannel = shift_rech
    ms.rechannel_w_q = rq

    for i, lay in enumerate(sub.layers):
        ms.layers.append(_layer_scales(lay, qs_list[i], qs_list[i + 1],
                                       qz_list[i], qh, resid_extra))

    head_w = np.asarray(sub.head_w, dtype=np.float64) * sub.head_scale
    head_b = float(sub.head_b) * sub.head_scale

    qw_head_start = _q_for(float(np.max(np.abs(head_w))))
    for qw_head in range(qw_head_start, qw_head_start - 24, -1):
        qhacc = qw_head + qh
        shift_head = qhacc - Q_INPUT
        if shift_head < 0:
            continue
        hw_q = _quantize(head_w, qw_head)
        if _fits_int16(hw_q):
            break
    else:
        raise Infeasible("no head scale")

    ms.qw_head = qw_head
    ms.qhacc = qhacc
    ms.shift_head = shift_head
    ms.head_w_q = hw_q
    ms.head_b_q64 = int(np.rint(head_b * (2.0 ** qhacc)))

    return ms

def describe(ms):
    out = []
    out.append("%s scaling, Qh=%d headroom=%.1f resid_extra=%d" % (
        "per-layer" if ms.per_layer else "global", ms.qh, ms.headroom, ms.resid_extra))
    out.append("rechannel: Qw=%d shift=%d" % (ms.qw_rechannel, ms.shift_rechannel))
    out.append("head: Qw=%d Qhacc=%d shift=%d b_q64=%d" % (
        ms.qw_head, ms.qhacc, ms.shift_head, ms.head_b_q64))
    out.append("layer Qs_in Qz Qs_out Qw_cv Qacc sh_cv sh_hd Qw_mix Qw_1x1 Qacc1 sh_1x1 RC_e")
    for i, L in enumerate(ms.layers):
        out.append("%5d %5d %2d %6d %5d %4d %5d %5d %6d %6d %5d %6d %4d" % (
            i, L.qs_in, L.qz, L.qs_out, L.qw_conv, L.qacc, L.shift_conv,
            L.shift_head_extra, L.qw_mixin, L.qw_l1x1, L.qacc1, L.shift_1x1,
            L.rc_exp))
    return "\n".join(out)

if __name__ == "__main__":
    import sys
    import parse
    import ranges

    model_path = sys.argv[1]
    ranges_path = sys.argv[2] if len(sys.argv) > 2 else ranges.DEFAULT_PATH
    sub = parse.parse(model_path)[-1]
    _, obs = ranges.load(ranges_path)
    print(describe(build(sub, obs)))
