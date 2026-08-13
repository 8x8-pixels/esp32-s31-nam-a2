# Third-party notices

## NeuralAmpModelerCore

The A2 model topology and the floating-point algorithm used as the basis for
the fixed-point implementation derive from
[NeuralAmpModelerCore](https://github.com/sdatkinson/NeuralAmpModelerCore),
which is licensed under the MIT License.

The derived or corresponding parts in this repository are:

- `models/example/A2.nam`
- model parsing and host reference processing under `tools/nam_a2/`
- the A2 Full inference implementation under `main/nam/`

See `models/README.md` for the model's provenance and digest. The upstream MIT
license and copyright notice apply to the derived material.

```text
MIT License

Copyright (c) 2023 Steven Atkinson

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## Espressif USB host components

`espressif/usb_host_uac` and `espressif/usb_host_msc` are fetched by the ESP-IDF
component manager and are licensed under Apache License 2.0. They are not
vendored in this repository. Their versions are constrained in
`main/idf_component.yml`.
