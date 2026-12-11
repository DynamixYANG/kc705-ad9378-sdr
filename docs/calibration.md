# Tx -> ORx calibration on the board (KC705 + AD9378-2)

Setup: round-6 bitstream (dp_core timing closed), jesd-bringup firmware, Talise API 3.6.2.1 / ARM 6.2.1,
491.52 MSPS profile, Tx1 -> RF attenuator -> ORx1 (about 40 dB loss), ORx1 gain index 255, Tx1 atten 0 dB,
Tx DDS tone at -10 MHz (scale 0x1000, about -12 dBFS). Measured with `firmware/jesd-bringup/scripts/cal/meas.sh`:

- image (QMC): ORx bin at +10 MHz relative to the tone at -10 MHz
- Tx LO leakage: ORx DC with the DDS off at Tx atten 0 dB minus ORx DC at Tx atten 41.95 dB (complex
  difference, so the ORx's own DC offset drops out)
- ORx DC: DC with Tx at 41.95 dB

| Run | Calibrations | Tone dBFS | Image dBc | Tx LOL dBc | ORx DC dBFS |
|---|---|---|---|---|---|
| A | init cals without txlolint / txqec / lbrxqec / orxqec (mask 0xc08cf) | -35.4 | -27.8 | -25.7 | -28.5 |
| B | A + manual `cal txqec,txlolint,lbrxqec,orxqec` (0x21500, 6.1 s, error 0) | -35.5 | -32.9 | -36.1 | -28.7 |
| C | B + manual `cal txlolext` (0x200, 0.4 s, error 0) | -35.5 | -32.9 | -32.9 | -28.6 |
| D | C + tracking `tx1qec,tx1lol,orx1qec` + 5 x `orxoff 2000` | -36.2 | -31.6 | -33.8 | -29.3 |
| F | full default init (0xe1dcf) after re-init | -35.4 | -31.5 | -36.5 | -28.6 |

Spectra A / B / F: `calibration_spectra.png`.

Talise status (`calstat`):

- A: Tx1 QEC error 0x30003, Tx1 LOL error 4 (cals not run), ORx1 QEC 0 %.
- B: Tx1 QEC error 0, 100 %; Tx1 LOL error 0 (iterations 53, tracking runs); init cal error 0.
- D: tracking enabled 0x54, pending 0x110 before the ORx windows; after them Tx1 QEC iteration 1 metric 12,
  Tx1 LOL iterations 60, ORx1 QEC 0 % (self-check IRR reads 0xFFFFFFFF = not measured yet).
- F: init cals 0xe1dcf done, error cal 0 code 0; Tx1 LOL 100 %, ORx1 QEC 100 %.

What it shows:

1. Tx LO leakage: the internal LOL init cal works, -25.7 -> -36 dBc (about 10 dB). External LOL and
   tracking did not improve on it with this setup.
2. QMC / image: Tx QEC + ORx QEC init cals improve the image by only about 4-5 dB (-27.8 -> -32.9 dBc).
   That is far from the usual Talise result, so the residual image at +10 MHz is probably not the Tx
   image alone: the loopback ORx image, the DDS itself or the ORx QEC (self-check IRR never reported) may
   limit it. Next step: separate Tx and ORx image (move the ORx LO, or use the AUX LO for ORx so Tx and
   ORx images land on different bins).
3. Tracking: Tx QEC / Tx LOL tracking only advance while ORx is disabled (`orxoff`); with ORx captured
   continuously they stay pending. Tx QEC tracking made one iteration in 10 s of windows; longer
   windows or TDD-style ORx gating are needed for it to converge.
4. `dcoff 4` (ORx digital DC offset) broke the measurement (ORx DC -1.9 dBFS, image -8 dBc) and was
   turned off again; leave it at 0 until the ORx DC tracking setup is understood.
5. `calstat` reads tracking enabled 0xff right after an init where none were enabled by the firmware;
   cause not found (ARM default or readback). Enabling a mask explicitly reads back correctly (0x54).
