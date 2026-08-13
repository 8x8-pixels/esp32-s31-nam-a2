

import numpy as np

LEAKY_SLOPE = 0.01
HEAD_KERNEL_SIZE = 16

def run(sub, x, dtype=np.float32, observe=None):

    x = np.asarray(x, dtype=dtype)
    T = x.shape[0]
    C = sub.channels

    def note(key, arr):
        if observe is not None:
            v = float(np.max(np.abs(arr))) if arr.size else 0.0
            observe[key] = max(observe.get(key, 0.0), v)

    def note_layer(key, li, arr):
        if observe is not None:
            v = float(np.max(np.abs(arr))) if arr.size else 0.0
            lst = observe.setdefault(key, [])
            while len(lst) <= li:
                lst.append(0.0)
            lst[li] = max(lst[li], v)

    cond = x
    layer_in = np.outer(x, np.asarray(sub.rechannel_w, dtype=dtype)).astype(dtype)
    head_sum = np.zeros((T, C), dtype=dtype)
    note("layer_in", layer_in)
    note("layer_in_init", layer_in)

    for li, lay in enumerate(sub.layers):
        K = lay.kernel_size
        D = lay.dilation
        pad = (K - 1) * D

        hist = np.vstack([np.zeros((pad, C), dtype=dtype), layer_in])

        z = np.zeros((T, C), dtype=dtype)
        for k in range(K):
            back = (K - 1 - k) * D
            seg = hist[pad - back: pad - back + T]
            z += seg @ np.asarray(lay.conv_w[k], dtype=dtype)

        z += np.asarray(lay.conv_b, dtype=dtype)
        z += np.outer(cond, np.asarray(lay.mixin_w, dtype=dtype)).astype(dtype)
        z = np.where(z >= 0, z, z * dtype(LEAKY_SLOPE)).astype(dtype)
        note("z", z)
        note_layer("z_layer", li, z)

        head_sum = head_sum + z
        layer_in = layer_in + np.asarray(lay.l1x1_b, dtype=dtype) \
            + z @ np.asarray(lay.l1x1_w, dtype=dtype)
        note("layer_in", layer_in)
        note_layer("layer_in_layer", li, layer_in)

    note("head_sum", head_sum)

    padh = HEAD_KERNEL_SIZE - 1
    hh = np.vstack([np.zeros((padh, C), dtype=dtype), head_sum])
    y = np.full(T, sub.head_b, dtype=dtype)
    for k in range(HEAD_KERNEL_SIZE):
        back = padh - k
        seg = hh[padh - back: padh - back + T]
        y += seg @ np.asarray(sub.head_w[k], dtype=dtype)
    note("y", y)

    return (y * dtype(sub.head_scale)).astype(dtype)

if __name__ == "__main__":
    import sys
    import parse

    subs = parse.parse(sys.argv[1])
    sub = subs[-1]  # the container's default is the last, i.e. full size

    rng = np.random.default_rng(0)
    sig = (rng.standard_normal(sub.prewarm_samples + 2000) * 0.1).astype(np.float32)

    obs = {}
    out = run(sub, sig, observe=obs)
    tail = out[sub.prewarm_samples:]
    print("output samples after prewarm:", tail.shape[0])
    print("output abs max: %.6g" % float(np.max(np.abs(tail))))
    print("observed ranges:")
    for k in sorted(obs):
        print("  %-9s %.6g" % (k, obs[k]))
