# ESP32-S31 NAM A2 Full

An integer-only Neural Amp Modeler A2 Full inference engine for ESP32-S31. It
runs 48 kHz mono audio in 32-sample blocks, using S31 SIMD kernels on HP1 while
HP0 handles USB and the console. The model is embedded in application rodata,
then copied at boot to an internal-DRAM arena for deterministic access.

[Watch the hardware demo](https://8x8-pixels.github.io/esp32-s31-nam-a2/)

## Status and requirements

This project targets an ESP32-S31 engineering sample. It requires ESP-IDF
`master` with preview ESP32-S31 support; stable ESP-IDF 5.x releases cannot
build it. The last verified checkout was:

```text
ESP-IDF v6.1-dev-6485-g055ba9d3f9c
commit 055ba9d3f9c6fd9a0efacd4993a2a942972dd65d
```

Verified hardware:

- ESP32-S31 Function CoreBoard 1, revision v0.0 engineering sample
- BEHRINGER UCG102 USB audio interface in UAC1 mode
- 2 MB flash, single factory application partition, no OTA

Other UAC1 devices have not been verified.

## Supported scope

- NAM A2 Full (submodel 1) only: 8 channels, 23 layers, kernel sizes 6 and 15
- 48 kHz, signed 16-bit mono processing in 32-sample blocks
- USB Audio Class 1.0 host input and output
- Offline WAV input and output on a FAT32 USB flash drive
- One or more pre-converted models embedded in rodata at build time

Not supported: A2 Lite, A1, arbitrary WaveNet topologies, UAC2, OTA or network
model delivery, or direct model loading from USB mass storage. Models must be
converted with the included host tools before use. Converted models can be
embedded in application rodata and selected at runtime; adding or replacing
embedded models requires a rebuild and reflash.

The Type-A host port accepts one device at a time. Use either the UCG102 for
real-time audio or a USB flash drive for offline rendering; no hub configuration
has been verified.

## Build and flash

Install an ESP-IDF checkout that contains ESP32-S31 preview support, activate
its environment, then run:

```powershell
idf.py --preview set-target esp32s31
idf.py build
idf.py flash monitor
```

The component manager downloads `usb_host_uac` and `usb_host_msc` according to
`main/idf_component.yml`. `partitions.csv` explicitly defines NVS, PHY data, and
a 1 MiB factory app partition. There is intentionally no internal storage
partition: FAT is mounted only from a USB flash drive. Model weights remain in
the application image; the firmware does not modify them at runtime.

## Console

The USB Serial/JTAG console provides these main commands:

```text
audio <start|stop|bypass|status|rxch [i]|volume [dB]|ingain [dB]>
stat [reset|arm <seconds>]
nam [info|check|layers|ring|perf|render <in.wav>|diag|diagreset]
model [info|list|load <index>]
usb [ls|raw]
```

Run `nam check` with real-time audio stopped. It checks the resident device
state against host-generated fixed-point vectors. `nam layers` and `nam ring`
exercise lower-level kernels and ring addressing. `stat arm <seconds>` opens a
measurement window after a settling interval and freezes it automatically.
`model list` shows the models compiled into rodata; the current build contains
only index 0, A2. With audio stopped, `model load 0` copies its weights into the
resident internal-DRAM arena and prewarms it on HP1. This is also done once at
boot, but the command makes a newly embedded model immediately reloadable from
the console during development. Builds containing additional pre-converted
models use the same indexed selection flow; the console derives valid indices
from the embedded model registry rather than a hard-coded range.

## Offline WAV verification

The USB flash drive must use:

- an MBR partition table, not GPT
- one FAT32 partition
- 512-byte logical sectors

exFAT and NTFS are not supported. The firmware never formats a drive. On a
mount failure, `usb raw` prints the sector 0 signature and MBR partition entries;
partition type `0xEE` indicates a GPT protective MBR.

Place a 48 kHz, signed 16-bit, mono PCM WAV on the drive. Remove the audio
interface, insert the drive, and use:

```text
usb ls
nam render /usb/input.wav
```

The result is written beside the input with the model name prefixed. Stop
real-time audio before rendering because both paths share the one resident model
state. Use source audio you are licensed to process and redistribute. Keep the
input peak at or below about -6 dBFS at unity input gain; hotter input can drive
the fixed-point accumulators into saturation.

This path excludes the UCG102 analog stages and is the reproducible way to
compare device output sample-for-sample with `tools/nam_a2/fixed_model.py`.

## INT16 fixed point

The host tools observe activation ranges, select Q formats per operation, and
freeze those ranges in JSON. Convolution, mix-in, residual, 1x1, and head stages
use explicit shifts and saturating conversion. Residual values that need more
than 16 bits are carried as split high and low words across the SIMD kernels.

At boot, 23.7 KiB of quantized weights are copied from flash-mapped rodata to
internal DRAM. This avoids making the HP1 deadline depend on misses in the
D-cache shared with HP0 USB and console traffic. No PSRAM staging or runtime
model import or conversion path exists; `model load <index>` selects an already
embedded, pre-converted model.

The device implementation and host fixed-point reference are designed to be
bit-exact. That is distinct from fidelity to the floating-point model: the A2
example currently measures about 57.5 dB SNR against the float reference, with
a maximum error of 17.9 PCM LSB. This does not meet a transparent-conversion
claim. Processing also runs at 48 kHz without oversampling, so nonlinear energy
generated above 24 kHz aliases into the audio band.

## Model conversion

The included A2 example and its provenance are documented in
`models/README.md`. To regenerate the embedded model and verification vectors:

```powershell
python tools/nam_a2/export.py models/example/A2.nam `
  --ranges models/example/A2.ranges.json `
  --out main/nam --name A2
```

See `tools/nam_a2/README.md` before converting another model. A model's file
format does not grant redistribution rights; verify the license of every model
you use.

### Adding an embedded model

Additional models must be A2 Full submodel 1 with the same 8-channel,
23-layer geometry as the resident arena. Convert each model on the host; the
device does not parse `.nam` files.

1. Export into a temporary directory using frozen ranges appropriate for that
   model:

   ```powershell
   python tools/nam_a2/export.py path/to/model.nam `
     --ranges path/to/model.ranges.json `
     --out generated --name MyModel
   ```

2. Keep `generated/nam_a2_model.c`, rename the file to a unique name such as
   `main/nam/my_model.c`, and change its exported descriptor symbol:

   ```c
   const nam_a2_model_t my_model = {
   ```

   The internal weight arrays are `static`, so they do not need renaming. The
   generated model header and vectors are not needed for an additional runtime
   model; the repository's canonical A2 header defines the shared format.

3. Add the new C file to `main/CMakeLists.txt`, declare the descriptor in
   `main/nam/nam_model.c`, and add it to `s_models`:

   ```c
   extern const nam_a2_model_t my_model;

   static const nam_a2_model_t *const s_models[] = {
       &nam_a2_model,
       &my_model,
   };
   ```

4. Rebuild and reflash, then select it by the index shown by the firmware:

   ```text
   model list
   audio stop
   model load 1
   audio start
   ```

`model load` validates the selected model's layer geometry before replacing the
resident DRAM weights. Adding or replacing rodata still requires a rebuild and
reflash; only selection among already embedded models happens at runtime.

## Performance

The real-time deadline is 666.7 microseconds per 32-sample block. The A2-only
build was measured on the verified Function CoreBoard 1 and UCG102 with live
USB audio, unity input and output gain, and the model enabled. The release
build was used (`NAM_DIAG` disabled). `stat arm 60` discarded a 3-second
settling interval and then recorded 90,000 blocks:

| Measurement | Result |
|---|---:|
| Processing time, average | 609 us/block |
| Processing time, maximum | 613 us/block |
| Cycles/sample, minimum | 6,059 |
| Cycles/sample, average | 6,082 |
| Cycles/sample, maximum | 6,121 |
| Cycles/sample, p99 | 6,112 |
| Cycles/sample, p99.9 | <= 6,144 (32-cycle buckets) |
| Deadline misses | 0 / 90,000 blocks |
| Input/output XRUNs | 0 |
| USB transfer errors | 0 |

The observed input peak was -4.9 dBFS, above the -6 dBFS signal level used to
size the fixed-point ranges. The run therefore demonstrates deadline margin
under that input, but it does not expand the accuracy guarantee beyond the
quantization results above. The measured maximum leaves 379 cycles/sample, or
about 38 microseconds per block, against the required 6,500 cycles/sample
budget.

Diagnostic segment stamps are intentionally excluded from this result. A
`NAM_DIAG=1` build adds about 13 cycles/sample and is for attributing latency
tails, not for reporting release-build performance.

## License

Original code in this repository is licensed under the MIT License. See
`THIRD_PARTY_NOTICES.md` for NeuralAmpModelerCore-derived material, the example
model, and managed Espressif components.
