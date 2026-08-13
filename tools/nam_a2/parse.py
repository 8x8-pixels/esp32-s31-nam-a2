

import json
from dataclasses import dataclass, field

HEAD_KERNEL_SIZE = 16

@dataclass
class Layer:
    kernel_size: int
    dilation: int
    conv_w: list = field(default_factory=list)
    conv_b: list = field(default_factory=list)
    mixin_w: list = field(default_factory=list)
    l1x1_w: list = field(default_factory=list)
    l1x1_b: list = field(default_factory=list)

@dataclass
class Submodel:
    max_value: float
    channels: int
    layers: list = field(default_factory=list)
    rechannel_w: list = field(default_factory=list)
    head_w: list = field(default_factory=list)
    head_b: float = 0.0
    head_scale: float = 1.0

    @property
    def prewarm_samples(self):

        n = 1
        for lay in self.layers:
            n += (lay.kernel_size - 1) * lay.dilation
        return n + HEAD_KERNEL_SIZE - 1

class _Stream:
    def __init__(self, values):
        self._v = values
        self._i = 0

    def take(self):
        if self._i >= len(self._v):
            raise ValueError("weight stream exhausted")
        x = self._v[self._i]
        self._i += 1
        return x

    def remaining(self):
        return len(self._v) - self._i

def _parse_submodel(entry):
    model = entry["model"]
    if model["architecture"] != "WaveNet":
        raise ValueError("expected WaveNet submodel, got " + model["architecture"])

    config = model["config"]
    if len(config["layers"]) != 1:
        raise ValueError("expected a single layer array")
    spec = config["layers"][0]

    channels = spec["channels"]
    if spec["bottleneck"] != channels:
        raise ValueError("this exporter assumes bottleneck == channels")

    for name in ("conv_pre_film", "conv_post_film", "input_mixin_pre_film",
                 "input_mixin_post_film", "activation_pre_film",
                 "activation_post_film", "layer1x1_post_film",
                 "head1x1_post_film", "head1x1"):
        if spec.get(name, {}).get("active", False):
            raise ValueError("unsupported feature active: " + name)
    if any(g != "none" for g in spec["gating_mode"]):
        raise ValueError("gating is not supported")
    if any(a is not None for a in spec["secondary_activation"]):
        raise ValueError("secondary activation is not supported")
    for act in spec["activation"]:
        if act["type"] != "LeakyReLU" or abs(act["negative_slope"] - 0.01) > 1e-12:
            raise ValueError("expected LeakyReLU(0.01), got " + repr(act))
    if spec["head"]["kernel_size"] != HEAD_KERNEL_SIZE:
        raise ValueError("unexpected head kernel size")

    sub = Submodel(max_value=entry["max_value"], channels=channels)
    for k, d in zip(spec["kernel_sizes"], spec["dilations"]):
        sub.layers.append(Layer(kernel_size=k, dilation=d))

    s = _Stream(model["weights"])
    C = channels

    sub.rechannel_w = [s.take() for _ in range(C)]

    for lay in sub.layers:
        K = lay.kernel_size

        lay.conv_w = [[[0.0] * C for _ in range(C)] for _ in range(K)]
        for i in range(C):        # out
            for j in range(C):    # in
                for k in range(K):
                    lay.conv_w[k][j][i] = s.take()
        lay.conv_b = [s.take() for _ in range(C)]

        lay.mixin_w = [s.take() for _ in range(C)]

        lay.l1x1_w = [[0.0] * C for _ in range(C)]
        for i in range(C):        # out
            for j in range(C):    # in
                lay.l1x1_w[j][i] = s.take()
        lay.l1x1_b = [s.take() for _ in range(C)]

    sub.head_w = [[0.0] * C for _ in range(HEAD_KERNEL_SIZE)]
    for j in range(C):
        for k in range(HEAD_KERNEL_SIZE):
            sub.head_w[k][j] = s.take()
    sub.head_b = s.take()
    sub.head_scale = s.take()

    if s.remaining() != 0:
        raise ValueError("weight stream has %d trailing values" % s.remaining())

    return sub

def parse(path):

    with open(path, "r", encoding="utf-8") as f:
        doc = json.load(f)

    if doc["architecture"] != "SlimmableContainer":
        raise ValueError("expected SlimmableContainer, got " + doc["architecture"])

    subs = [_parse_submodel(e) for e in doc["config"]["submodels"]]
    for a, b in zip(subs, subs[1:]):
        if b.max_value <= a.max_value:
            raise ValueError("submodels must be sorted by ascending max_value")
    if subs[-1].max_value < 1.0:
        raise ValueError("last submodel max_value must be >= 1.0")
    return subs

if __name__ == "__main__":
    import sys

    for sub in parse(sys.argv[1]):
        print("submodel max_value=%.3f channels=%d layers=%d prewarm=%d" % (
            sub.max_value, sub.channels, len(sub.layers), sub.prewarm_samples))
        print("  head_scale=%.9g head_b=%.9g" % (sub.head_scale, sub.head_b))
        print("  dilations", [l.dilation for l in sub.layers])
        print("  kernels  ", [l.kernel_size for l in sub.layers])
