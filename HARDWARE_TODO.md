# LIT-5V Hardware TODO List

Running checklist of protoboard/hardware improvements, EMI hardening, and planned peripheral additions for the Mitsubishi LT-5V Pico 2 W controller.

---

## 1. RP2350-E9 Silicon Erratum, Motor EMI Suppression & Input Hardening

Observed during testing on our RP2350 **A2** silicon:
1. **RP2350-E9 Latch-Up Bug**: Without strong external pull-downs (≤ 8.2 kΩ), RP2350-A2's internal ~120 µA pad leakage latches any pull-down input pin permanently HIGH (~2.1 V) after its first press (confirmed on `START`, `CUE`, and `STOP`). Firmware v1.11 works around this in software by keeping `IE=0` between 500 Hz samples, and external **4.7 kΩ** pull-downs fix it permanently in hardware.
2. **Motor EMI Coupling**: When the platter DC motor spins up (~30%+ duty at 40 kHz PWM on GPIO 14), brush/PWM noise couples into adjacent button lines (`CTRL_CUE_PIN` GPIO 10 and `CTRL_STOP_PIN` GPIO 11), especially when floating near the E9 latch voltage.

- [ ] **External pull-down resistors on control buttons (4.7 kΩ — must be ≤ 8.2 kΩ for RP2350-E9!)**
  - Add external **4.7 kΩ** pull-downs to GND on all 5 front-panel button inputs (fixes RP2350-E9 in hardware and lowers EMI impedance):
    - `CTRL_SPEED_PIN` — GPIO 7 (Pin 10)
    - `CTRL_REPEAT_PIN` — GPIO 8 (Pin 11)
    - `CTRL_START_PIN` — GPIO 9 (Pin 12)
    - `CTRL_CUE_PIN` — GPIO 10 (Pin 14) *(highest EMI pickup)*
    - `CTRL_STOP_PIN` — GPIO 11 (Pin 15) *(highest EMI pickup)*
- [ ] **Check external pull-downs on active-HIGH optical inputs (`POS_LEADIN_PIN` GPIO 4, `POS_STOP_PIN` GPIO 6)**
  - Verify their pull-down resistance is ≤ 8.2 kΩ so they also cannot latch HIGH under RP2350-E9.
- [ ] **Hardware RC filtering on button lines (optional)**
  - Add **100 nF (0.1 µF) ceramic capacitors** from button GPIO pins (especially GPIO 10 & 11) to GND to shunt fast EMI spikes directly to ground.
- [ ] **Flyback diode across platter DC motor**
  - Install a fast/Schottky flyback diode (e.g., **1N5819** or **SB140**; 1N4007 as fallback, though Schottky is preferred at 40 kHz PWM) directly across the platter motor terminals (cathode to `+V`, anode to MOSFET drain / motor `-`) to clamp inductive switching transients.
- [ ] **Brush-noise suppression capacitor across platter motor**
  - Solder a **0.1 µF (100 nF) ceramic capacitor** directly across the platter DC motor terminals (as close to the motor housing as possible) to suppress commutator brush arcing EMI.
- [ ] **Wire routing & star ground check**
  - Inspect and secure the platter motor ground connection (strain relief / clean solder joint).
  - Route high-current motor power/ground and `TT_FWD_PIN` (GPIO 14) physically away from the GPIO 7–11 button harness and optical sensor wires (`POS_LEADIN_PIN` GPIO 4, `POS_STOP_PIN` GPIO 6).
- [ ] **Check lead-in photodiode (`POS_LEADIN_PIN`, GPIO 4) shielding/alignment at rest**
  - Firmware v1.7+ ignores `LEADIN=1` while on the rest post (`REST=1`) and requires 40 ms continuous HIGH, as `LEADIN=1` was briefly observed at rest during startup. Check for ambient light bleed or stray reflections near the rest position.
- [ ] **Power OR-ing Schottky diode on Pico VSYS (Pin 39)**
  - When powering the Pico from the motor controller's regulated 5 V rail, feed it into **VSYS (Pin 39)** through a **Schottky diode** (e.g., 1N5819, anode to motor controller 5 V, cathode to VSYS) per the Raspberry Pi Pico datasheet—never directly to VBUS (Pin 40) or without a diode when USB may also be plugged in. Without isolation, dual 5 V rails fight/backfeed and created a ground/reference offset that railed `TRACK_IN` to `4095`.
- [ ] **Optical tracking sensor ambient light shielding & load resistor balance (`TRACK_IN` GPIO 27, `TRACK_OUT` GPIO 28)**
  - Under room lights, `TRACK_IN` saturated near the 4095 (3.3 V) ADC ceiling while `TRACK_OUT` stayed low, leaving < 80 counts of positive headroom (trapped inside the ±79 deadband so inward tracking couldn't engage). Verify carriage light shroud/cover and/or adjust photodiode load resistors so both channels stay centered (~1000–2500 ADC) under ambient room lighting.
- [ ] **Platter speed wow & supply-sag hardware checks**
  - Add a **1000 µF – 2200 µF** (≥ 25 V) bulk electrolytic capacitor across the motor controller's 12 V supply input so tonearm transport motor pulses during playback don't sag the platter motor rail.
  - [x] Disassembled platter/sub-platter, verified clean spindle shaft & tight bearing housing, cleaned with 99.9% IPA, and re-lubed with Singer sewing machine oil.
  - [ ] Replace dormant/kinked drive belt (ordered; DFT confirmed dominant `0.50 Hz` @ 33⅓ / `0.64 Hz` @ 45 RPM belt-loop peak beating against `1×` platter rotation), then re-evaluate `kr` (0 vs tuned for 1× platter) and optional belt-off vertical static balancing.

---

## 2. I2C Monochrome OLED Display (SSD1306 / SH1106 128×64)

### Wiring Options (Raspberry Pi Pico 2 W)

#### Option 1: Share Existing `i2c0` Bus with AS5600 (Simplest — 0 Extra Pins)
- **SDA**: GPIO 12 (Pin 16) — shared with `AS5600_SDA_PIN`
- **SCL**: GPIO 13 (Pin 17) — shared with `AS5600_SCL_PIN`
- **GND**: Pin 18 (directly adjacent to Pin 17)
- **VCC**: 3V3 (Pin 36)
- **I2C Addresses**: AS5600 is fixed at `0x36`; SSD1306/SH1106 OLED is `0x3C` (or `0x3D`) — **no address conflict** at 400 kHz.
- **Firmware note**: Core 1 samples AS5600 at 500 Hz (every 2 ms), whereas a full 128×64 flush takes ~25 ms at 400 kHz. Slice OLED updates into 1-page transfers (~128 B ≈ 3 ms) with bus arbitration or DMA so Core 1's PI loop never stalls.

#### Option 2: Dedicated Bus on GPIO 0 & GPIO 1 (Best Timing Isolation)
- **SDA**: GPIO 0 (Pin 1) — currently default `UART0 TX` (unused when using USB CDC + Wi-Fi CLI)
- **SCL**: GPIO 1 (Pin 2) — currently default `UART0 RX`
- **GND**: Pin 3 (directly adjacent to Pin 2)
- **VCC**: 3V3 (Pin 36)
- **Firmware note**: Drive via **RP2350 PIO-I2C** (`pico_pio_i2c`) on Core 0 so display writes never touch hardware `i2c0` or Core 1's 500 Hz platter loop.

#### Option 3: Dedicated PIO Bus Using Unassigned GPIO 15
- **SDA / SCL**: GPIO 15 (Pin 20 — only completely unassigned GPIO on the header) paired with GPIO 0 (Pin 1) or GPIO 1 (Pin 2).
- **GND**: Pin 23 or Pin 3.

### OLED Checklist
- [ ] Pick OLED module size/controller (0.96" SSD1306 vs 1.3" SH1106) and mounting location on chassis
- [ ] Choose wiring option (Option 1 shared `i2c0` vs Option 2 dedicated GPIO 0/1 PIO-I2C)
- [ ] Implement Core 0 OLED UI driver showing:
  - Target vs measured Platter RPM (e.g., `33.3 RPM` / `45.0 RPM`)
  - Active FSM state (`REST`, `SEEK`, `PLAYING`, `CUED`, `RETURN`, `FAULT`, `OTA`)
  - Repeat mode badge & Wi-Fi IP / OTA upload progress bar
  - Tonearm tracking error bar
