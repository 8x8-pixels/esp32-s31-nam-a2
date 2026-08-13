# Example model

`example/A2.nam` is copied from the `example_models/A2.nam` file distributed
with NeuralAmpModelerCore. It is redistributed under that project's MIT
license.

SHA-256:

```text
2d2d744516dc0197737a2c5001010429692d4cb20d72b08264781de626fcf4ca  example/A2.nam
```

`example/A2.ranges.json` freezes the activation ranges used to generate the
checked-in fixed-point weights and verification vectors. Re-run the exporter
from the repository root to reproduce them:

```powershell
python tools/nam_a2/export.py models/example/A2.nam `
  --ranges models/example/A2.ranges.json `
  --out main/nam --name A2
```

Model files supplied by users remain subject to their own licenses. Do not
assume that an arbitrary `.nam` file may be redistributed.
