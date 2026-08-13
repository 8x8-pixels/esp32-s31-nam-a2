# A2 conversion tools

These Python tools parse a NAM A2 container, observe or load activation ranges,
quantize an A2 Full model, and emit the C weights and device verification
vectors. The host fixed-point implementation is intended to match the device
integer arithmetic exactly.

## Requirements

- Python 3.10 or newer
- NumPy

Run commands from the repository root. The checked-in example has frozen
ranges, so its generated sources are reproducible without calibration audio:

```powershell
python tools/nam_a2/export.py models/example/A2.nam `
  --ranges models/example/A2.ranges.json `
  --out main/nam --name A2
```

This writes `nam_a2_model.c`, `nam_a2_vectors.c`, and their generated headers.
Use `--layers` to select which layers receive verification vectors.

To characterize a different A2 model, first observe ranges using licensed
48 kHz mono calibration WAV files:

```powershell
python tools/nam_a2/ranges.py model.nam `
  --calibration-wav input1.wav input2.wav `
  --out model.ranges.json
python tools/nam_a2/export.py model.nam --ranges model.ranges.json --out main/nam
```

The synthetic signal used when `--calibration-wav` is omitted is useful for
development, but it is not a sound basis for shipping quantized weights.
