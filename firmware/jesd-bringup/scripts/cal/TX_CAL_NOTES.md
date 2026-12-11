# AD9378-2 Tx calibration: status 2026-12-11 (on hold)

## Targets
The AD9378 data sheet is not public. The closest public part is the ADRV9008-2 (Rev. 0, same Talise Tx + ORx device).
At 600 to 4000 MHz (the board runs at 2400 MHz):

| Item | Spec | Condition |
|---|---|---|
| Tx image rejection, in large-signal BW | 65 dB | QEC active |
| Tx image rejection, beyond large-signal BW | 40 dB | |
| Carrier leakage, carrier offset from LO | -82 dBFS | LO leakage correction active, 0 dB atten, dB for dB with atten |
| Carrier leakage, carrier on LO | -71 dBFS | |
| ORx image rejection | 65 dB | QEC active, ORx atten 0 to 6 dB |

## Measurement method
With Tx and ORx on the same LO, the Tx image and the ORx image fall on the same bin, and the Tx LO leakage sits on
the ORx DC (-28.6 dBFS). The old `meas.sh` numbers (image -28 to -33 dBc, LOL -36 dBc) are limited by this.

Fix: put ORx1 on the AUX LO, offset d from the Tx LO, so that the bins are, relative to the ORx LO:
tone f-d, Tx image -f-d, ORx image d-f, Tx LOL -d, ORx DC 0.

- `TALISE_setOrxLoSource(AUX)` does not stick: the stream that runs on every ORx enable puts the LO mux back to
  the RF LO. What works: `orxlo aux 3000` (sets the AUX PLL to LO + 3 MHz), then `w 880 34` (reg 0x880 bit 2 =
  ORx1 on AUX LO), and capture without toggling ORx. Use `orxlo rf` (or any ORx enable) to go back.
- `cw -10000` puts the tone at LO + 10 MHz (the DDS sign is inverted). ORx bins are RF minus the ORx LO.
  `meas2.py` detects the DDS sign from the tone.
- 1 MB captures (262144 samples) work over JTAG in about 10 s and lower the floor (`CAPBYTES`, default 1 MB).

## Results (bitstream 2829c98, LO 2400 MHz, default init cals 0xe1dcf, Tx atten 0 dB, tone -12 dBFS, ~40 dB pad)

| Quantity | Measured | Spec |
|---|---|---|
| Tx image, tone LO+10 MHz | -54.7 dBc (64 KB), -61.1 dBc (1 MB) | 65 dB |
| Tx image, tone LO-20 MHz | -53.9 dBc (64 KB) | 65 dB |
| ORx image | -25.1 to -25.5 dBc | 65 dB |
| Tx LO leakage at the Tx | about -55 to -65 dBFS, near the ORx floor | -82 dBFS |

- The Tx image is already within about 4 to 11 dB of spec with init cals only. The large image in earlier
  results was the ORx image: ORx1 QEC stays at 0 % and its self-check IRR is never reported.
- The Tx LOL number is not reliable yet. The ORx floor is about -96 dBFS per bin with the tone at -36 dBFS.

## Tracking cals
`track tx1qec,tx1lol,orx1qec` followed by `trackrun 60 200 50` (ORx off 200 ms / on 50 ms): Tx QEC iter 0,
Tx LOL no new iterations, ORx QEC 0 %, pending 0x1110. Tracking is still not running; cause not found.

## Next steps
1. Find out why the tracking cals stay pending: ORx gating mode (pin vs API), the Tx-to-ORx mapping during the off
   windows, the signal level the ARM needs at the ORx, and the ARM tracking status/error bits.
2. Get ORx1 QEC to converge: it needs signal in the ORx band while the ORx is on.
3. Reduce the loopback pad from 40 dB to about 25 dB (ORx around -20 dBFS) for more dynamic range.
4. Measure the Tx image vs tone frequency (`sweep.sh`) to rule out an I/Q timing skew.
5. Make the 0x880 workaround a firmware command.
6. Check against a spectrum analyzer if one is available.

## Tools (scripts/cal)
`con.sh "<cmd>"` sends one console line and prints the reply (it needs a UART logger writing to
`~/work/txcal/run/uart.log`). `load.sh` loads the ELF over JTAG without reloading the FPGA and retries `init`
until both links are up. `meas2.sh <tag> [kHz] [scale]` (env `ORXOFF_KHZ`, `CAPBYTES`), `meas2.py`, `sweep.sh`,
`peaks.py`.
