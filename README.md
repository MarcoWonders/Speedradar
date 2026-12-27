# MAR07 SpeedRadar

A battery-powered Doppler speed radar that stands next to (or behind) a long jump runway and shows the athlete's approach speed on a TFT display. The goal is to see whether the run-up speed is consistent from jump to jump.

> **Status: work in progress.** The schematic is complete. The PCB (4 layers, 111 × 49 mm, 4 × M3 holes on a 103 × 41 mm pattern) is routed and passes DRC with no unconnected items. The first boards (V1) were ordered at JLCPCB on 17 November 2026; the fabrication files are in `20_Hardware/MAR07_SpeedRadar/production/`. A first enclosure design exists (see below). **The first V1 prototype is in (December 2026) and the hardware works.** The radar connector J1 has its supply pins swapped, so on V1 the radar has to be plugged in rotated 180° (see Ideas for V2). It has not been tried on a runway yet.

## How it works

A CDM324 24 GHz Doppler module outputs a low-level IF signal whose frequency is proportional to the target's radial speed:

```
f_d = 2 · v · f0 / c  ≈  161 Hz per m/s   (f0 = 24.125 GHz)
```

A long jump approach peaks at about 8 to 11 m/s, so the signal of interest is roughly 100 Hz to 1.8 kHz. The analog front end amplifies it, a microcontroller samples it, and an FFT picks out the peak frequency.

| Block | Part | Notes |
|---|---|---|
| Radar | CDM324 (24 GHz) | 5 V supply, switched by a P-FET (Q1/Q2) so the MCU can power it down |
| Preamp | LMP7731 | Gain ×130, high-pass ~106 Hz (≈0.66 m/s), low-pass ~6 kHz |
| AGC amp | MAX9814 | Automatic gain control, 50 dB gain setting |
| Anti-alias | RC 4k7 / 10 nF | ~3.4 kHz |
| MCU | Seeed XIAO nRF52840 | ADC on A0, LiPo charger built in, BLE for later |
| 5 V supply | TPS63900 buck-boost | Fed from the switched battery; CFG3 = 36k5 sets 5.0 V |
| Display | 2.79" NV3007 TFT, 142×428, SPI | 8-pin header J4 |
| UI | Power slide switch (SW1), 2 push buttons (SW2/SW3) | Buttons to GND, use the internal pull-ups |

### XIAO pin mapping

| XIAO pin | Function |
|---|---|
| A0 / D0 | Radar signal after the MAX9814 AGC stage (ADC) |
| A1 / D1 | Raw preamp output, before the AGC (ADC, for comparison) |
| D2 / D3 | Display DC / RES |
| D4 / D5 | BTN1 / BTN2 |
| D6 | CDM324 power enable |
| D7 | Display backlight (PWM) |
| D8 / D9 / D10 | Display SCK / CS / MOSI |
| SWD pads (RST/DIO/CLK) | 1.27 mm header J5 |

The display header's pin order (GND, VCC, SCL, SDA, RES, DC, CS, BLK) is taken from vendor listings that don't fully agree. **Check it against the silkscreen on your module before ordering the PCB.** V1 uses this pin order and the display works with the module used on the prototype.

## Prototype options

The first board revision carries a few extra options so things can be measured and tuned on the bench without a new board:

| Ref | What | Default | Alternative |
|---|---|---|---|
| TP1 to TP9 | Test points: IF, PRE, AGC, ADC, VBAT, +5V, +3.3V, 2× GND loop | - | - |
| JP1 | MAX9814 gain | 1-2 bridged: 50 dB | Open: 60 dB, 2-3: 40 dB |
| FB1, C15 | Filter on the radar's 5 V supply | FB1 = 0R | Fit a ferrite bead if the buck-boost's switching noise shows up in the spectrum |
| R11 / Q3 / R12 | Display backlight drive | R11 0R, GPIO drives BLK directly | Remove R11, fit Q3 (high-side P-FET) and R12; the PWM becomes active-low |
| Q4 | Battery reverse-polarity protection (P-FET, gate to GND) | Fitted | - |
| R13 / C16 | Raw preamp signal to A1 through a 3.4 kHz anti-alias RC | Fitted | - |
| J5 | SWD header (3V3, DIO, CLK, RST, GND) | - | For recovering the bootloader or debugging |

Battery current can be measured with an ammeter across the power switch (SW1) while it's off.

## Firmware

`30_Firmware/SpeedRadar/` is an Arduino sketch for the XIAO nRF52840.

- Board package: **Seeed nRF52 Boards** (the non-mbed one), board "Seeed XIAO nRF52840".
- Library: **GFX Library for Arduino** (Arduino_GFX), tested with 1.7.0, for the NV3007 display.
- Board manager URL: `https://files.seeedstudio.com/arduino/package_seeeduino_boards_index.json`
- Build from the command line: `arduino-cli compile -b Seeeduino:nrf52:xiaonRF52840 30_Firmware/SpeedRadar`
- Flash over USB-C: `arduino-cli upload -b Seeeduino:nrf52:xiaonRF52840 -p <port> 30_Firmware/SpeedRadar`. If no serial port shows up, check that the cable carries data, or double-tap the XIAO reset button to start the bootloader.

What it does:
- Samples A0 at exactly 8 kHz on the SAADC's own timer (EasyDMA), takes 1024 samples (128 ms per frame), runs an FFT and picks the strongest peak between 100 and 2400 Hz.
- Shows the speed in large digits, the maximum speed since the last reset, and the battery voltage.
- A small graph right of the digits shows the speed of the current or last run, one point per frame (the last ~5 s, 0 to 12 m/s, grid at 5 and 10 m/s). A run starts at the first frame of at least 2 m/s and ends after ~1.4 s below that. A new run replaces the shown one once it reaches 5 m/s, so walking back through the beam doesn't wipe the last run-up.
- BTN1 resets the maximum and the graph. BTN2 switches between km/h and m/s.
- At boot it feeds a synthetic 10 m/s tone through the analysis and shows `selftest PASS` or `FAIL`.
- Prints one CSV line per frame over USB serial: `Hz, m/s, SNR, valid, capture ms (128 expected), injected m/s (0 = off)`. Use this for tuning on the bench.

**Injection test (V1 bench).** With `INJECT = true`, D5 (SW3 pad 1, SW3 not fitted) puts out a square wave that steps through 1 to 14 m/s every 4 s. Wire D5 through 1 MΩ to J1 pin 2 (/IF), radar unplugged; see [`00_Documentation/injectietest.svg`](00_Documentation/injectietest.svg). The display shows the expected speed in cyan ("inj"), the big digits show what the analysis finds. BTN2 is disabled in this mode. 1 MΩ gives a strong signal (≈3.3 mV at the radar input); 10 MΩ is closer to a real target. The tone and the ADC share one clock, so this checks the analog chain and the analysis, not the clock accuracy.

V1 result (2026-12-02, USB power, radar unplugged), through 1 MΩ: all eight steps (1 to 14 m/s) read within 0.4 Hz of the real tone (≤0.05 FFT bin, ≤0.01 m/s), every frame valid, SNR 58 to 114, capture 127 to 129 ms. Wired straight to /IF (preamp hard clipped) gave the same readings. Through 10 MΩ (≈0.33 mV at /IF, ≈43 mV p-p at /PRE): same readings, SNR 64 to 126. The SNR hardly depends on the input level because the MAX9814's AGC levels its output, so it is no measure of sensitivity; it does show a 0.33 mV-equivalent signal is detected with a wide margin over the threshold of 8. Clock check with a scope on D5: 2.2727 kHz (expected 2272.73 Hz) and 322.16 Hz (expected 322.16 Hz), so HFCLK runs on the crystal (on USB power; still to check on battery).

**Speaker test (whole chain, radar fitted).** A speaker cone vibrating at f Hz gives an IF tone at f Hz, so a tone generator in front of the radar (5 to 20 cm, cone facing it) reads as speed = f / 160.9 m/s. The tone comes from the phone's own crystal, so this also checks the absolute scale. V1 result (2026-12-03, LiPo, radar fitted): 1609 Hz from a phone read 36.0 km/h (10 m/s).

The tuning values (sample rate, frequency band, SNR threshold, SPI speed) sit together near the top of `SpeedRadar.ino`.

The display's CS line is on D9, which is also the XIAO's default SPI MISO pin. The firmware therefore gives the SPI peripheral an unused internal pin as MISO and drives D9 as CS.

## Ideas for V2

Not decided yet, to be checked on V1 first.

- **Fix J1's pin order (found on V1).** J1 has 5V on pin 1 and GND on pin 3; the CDM324 has them the other way round. On V1 the radar only works plugged in rotated 180°, so it sticks out past the left edge of the board. In V2, swap the 5V and GND pins in the J1 footprint (IF stays in the middle).
- **No radar on USB alone (found on V1).** Without a battery the radar's 5V sags to about 1.1 V and fluctuates, because the TPS63900 is fed from BAT through the XIAO's charger. That gave a false constant reading of about 1 m/s. With a LiPo it reads 4.985 V. Either accept this (a battery is always fitted) or feed the TPS63900 from VUSB through a diode as well.
- **Built-in injection with the radar fitted.** Route the XIAO's NFC1 pad (P0.09, a bottom pad of the module, unused on V1) to /IF: NFC1 → 10k → 10 nF to GND (low-pass, rounds the square wave and keeps edge noise off /IF) → 100 nF (DC block) → R_INJ → /IF. Fit R_INJ as a DNP option (1 to 10 MΩ) so it can be removed if it adds noise. Firmware: set UICR NFCPINS to GPIO once. A `#define` in the sketch does nothing in core 1.1.12; build with `--build-property compiler.c.extra_flags=-DCONFIG_NFCT_PINS_AS_GPIOS` (the UICR write is in the core's `SystemInit()`), or do the NVMC write to `NRF_UICR->NFCPINS` in `setup()` and reset. Drive P0.09 low when idle, and inject a known tone for one frame at boot to check the whole chain with the radar on. Check on V1 first: radar plugged in and powered, the 1 MΩ injection wire on TP1, and see whether the tone still comes through (the CDM324's IF output impedance is not in its datasheet).

## Placement

Put the radar **behind the landing pit**, pointing back up the runway and as close to the runway's line as possible. A radar only measures the speed component toward itself. From beside the runway, the angle changes as the athlete passes, so the reading changes even if the athlete's speed doesn't. From behind the pit, the take-off board is about 10 to 12 m away, and the calculated angle error stays under about 0.5%. Whether the radar picks up a runner at that distance has not been measured yet.

## Repository layout

```
00_Documentation/               injection test wiring drawing
20_Hardware/MAR07_SpeedRadar/   KiCad 9 project (schematic + PCB)
  production/                   fabrication files of the V1 order
30_Firmware/SpeedRadar/         Arduino sketch for the XIAO nRF52840
30_Mechanical/                  3D-printed enclosure: concept drawing (enclosure_v0.svg)
                                generated by enclosure_drawing.py (parameters in PCB coordinates)
                                shell.stl, lid.stl, button_cap.stl generated by enclosure_3d.py
```

> **Enclosure STLs are unverified.** They pass an automatic collision check, but that check uses estimated dimensions. Measure these on the real parts and update the parameters before printing: display glass position and stack height (assumed 15 mm above the PCB), radar antenna height in its socket (14.6 mm), shield can height (4 mm), tact switch height (5 mm), and the SW1 body and lever position.

The KiCad project uses some third-party libraries: the PCM "AKL" libraries, SamacSys parts (TPS63900, SRN3015 inductor, SMS-210F shield), and a Seeed XIAO nRF52840 symbol. Install them through KiCad's Plugin and Content Manager or from the vendors before opening the project.

## Credits

The analog front end is based on **limpkin's CDM324 Doppler Motion Sensor Backpack**:
[CDM324 Doppler Motion Sensor Backpack, now with FFTs!](https://www.limpkin.fr/index.php?post/2022/03/31/CDM324-Doppler-Motion-Sensor-Backpack,-now-with-FFTs!)
The LMP7731 preamp, the MAX9814 AGC stage and the general approach come from that design. Thanks for publishing it in such detail.

Changes in this project compared with that design:
- Adapted for a long jump runway: a higher input high-pass and a lower anti-alias corner, matched to running speeds.
- A Seeed XIAO nRF52840 as the MCU, with LiPo power and a buck-boost converter for the radar's 5 V.
- A TFT display and buttons for standalone use on the track.

Datasheets (not included in this repository):
- CDM324: search for "CDM324 datasheet" from your module's vendor.
- [TPS63900 (TI)](https://www.ti.com/product/TPS63900)
- [MAX9814 (Analog Devices)](https://www.analog.com/en/products/max9814.html)
- [LMP7731 (TI)](https://www.ti.com/product/LMP7731)
- [XIAO nRF52840 (Seeed)](https://wiki.seeedstudio.com/XIAO_BLE/)

## License

Apache License 2.0, see [LICENSE](LICENSE). You may use, change and build on the hardware, firmware and enclosure files, also commercially, as long as you keep the notices.

The analog front end is based on limpkin's CDM324 backpack, which is MIT licensed; its notice is kept in [NOTICE](NOTICE).
