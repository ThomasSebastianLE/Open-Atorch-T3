# `t3-meter-fw` — Enhanced ATORCH T3 Power Meter Firmware

An open, clean, fast, and feature-rich power meter firmware for the ATORCH / JUWEI T3 built on `sdk/ac707n` and [`shared/t3-bsp`](../../shared/t3-bsp/README.md).

## Implemented Features (v2.0)

* **9-Page LVGL v8 UI (`LIVE`, `BIG`, `RING`, `SCOPE`, `CURVE`, `CABLE`, `ENV`, `AUDIO`, `SETUP`)** with full **capacitive touch (`CST816D`, 25 ms poll)**, **2-button (`PB07` right + `PA11` left)**, and optional **`SC7A20` tilt** navigation:
  * **LIVE (Main Meter):** 3-decimal `VBUS` (`V`), bidirectional `IBUS` (`A` with `-> OUT` / `<- IN`), power (`W`), `+mAh / -mAh`, `Wh`, configurable battery cell capacity (`3.7 / 3.2 / 3.85 / 5.0 / 12.0 V`, `80..95%` efficiency), `Pmax`, uptime, USB fast-charge protocol + NTC temperature, and **3 persistent memory banks (`BANK A/B/C`)**.
  * **BIG (High-Contrast Readout):** Custom 44 px numeric font (`src/t3_font_num44.c`) for `V` / `A` / `W`, current direction, and compact status bar.
  * **RING (Power Gauge):** Circular `lv_arc` wattage meter with selectable scale (`20 / 45 / 65 / 100 / 140 / 240 W`), color thresholds (green/yellow/red), and live `V`/`A`/`mAh`/`Wh` summary.
  * **SCOPE (AC Ripple Oscilloscope):** `PA10` GPADC capture with selectable scale (`AUTO`, `20`, `50`, `100 mV/div`), `RUN/HOLD` freeze, `Vpp` / `Avg`, dominant switching frequency (`Hz`/`kHz`), and PSU rating (`CLEAN` / `OK` / `NOISY`).
  * **CURVE (Dual-Trace Chart):** Real-time dual-line graph (`V(Y) / A(C)` or `D+(M) / D-(O)`) with selectable timebase (`30s`, `2m`, `10m`), `Vmin..Vmax`, `Ipeak`, and **brownout counter (`Drp`)** (`VBUS < 4.50 V` under load).
  * **CABLE (Cable & Droop Test):** 2-step measurement (`V0` no-load → apply load → `R_cable` in `mΩ` and voltage droop `%`) with selectable cable length (`0.3m`, `1.0m`, `1.5m`, `2.0m`, `3.0m`) and length-aware quality thresholds (`EXCELLENT` / `GOOD` / `NORMAL` / `POOR`).
  * **ENV (Protocol, Barometer & Bubble Level):** Passive USB protocol monitor (`USB 5V`, `DCP 1.5A`, `Apple 1/2A / 2.4A`, `AFC / FCP`, `QC 2.0/3.0/PPS`, `PD 9V/12V/15V/20V`), `D+` / `D-`, NTC temperature, `BMP280` / `ENS220` pressure & zeroable relative altitude (`ALT 0`), plus live `SC7A20` bubble level.
  * **AUDIO (dB Meter & 16-Band Spectrum):** Internal 16 kHz microphone ADC (`t3_bsp_audio_*`) with SPL dB readout, noise rating (`QUIET`..`LOUD`), and 16-band DFT spectrum analyzer (`250 Hz..7.7 kHz`) with toggleable peak-hold caps.
  * **SETUP (Config & Calibration):** 12 scrollable items (`Brightness`, `Screen Off` `NEVER/1m/5m`, `Haptics`, `Tilt Nav`, `BLE GATT`, `Alarms`, `Active Bank`, `Bat Calc V`, `Bat Calc Eff`, `Zero Current`, `Load OEM Cal` from stock VM, and `USB UBOOT`) saved persistently in `VM` via `syscfg_write`.
* **Alerts & Haptics:**
  * Top-bar alarm badge + vibration pulses for charge-end (`FULL`), overvoltage (`OVP > 21 V`), overcurrent (`OCP > 5 A`), and overtemperature (`OTP > 60 °C`).
* **Bluetooth / BLE GATT & WebBLE App:**
  * Native RCSP BLE GATT (`T3_MTR`, ATorch-compatible service `0xFFE0` with `0xFFE1` Notify/RX and `0xFFE2` RX, 36-byte telemetry frames every 1 s) — verified live in Chrome WebBLE.
  * See [`docs/BLE_APP_PROTOCOL.md`](docs/BLE_APP_PROTOCOL.md) for the protocol spec and [`webble/index.html`](webble/index.html) for the browser dashboard.
* **USB Live Debugging & Diagnostics:**
  * Every `printf()` line mirrors into the persistent 2 KB RAM ring buffer (`0x00136600..0x00136E00`) readable live over USB (`0483:5B50`) via [`scripts/usb_log.py`](../../scripts/usb_log.py).

## Touch & Button Controls

Both control methods work simultaneously at all times:

* **Capacitive Touchscreen (`CST816D`):**
  * **Swipe Left / Right:** Switch to next / previous page.
  * **Top Bar Tap:** Left edge = previous page, **center dots** = jump directly to that page, right edge = next page.
  * **Footer Bar Tap:** Left half = page action (`L`), right half = next page (`R`), long-press right footer = reset bank / save & exit `SETUP`.
  * **Wake from Dim/Screen-Off:** First touch wakes the backlight without triggering an unintended action.
  * **Per-Page Taps & Gestures:**
    * `LIVE` ↔ `BIG`: Vertical swipe or tap main readout area; tap `LIVE` lower card (`y 150..184`) to cycle `BANK A/B/C`; long-press = `Zero Current`.
    * `RING`: Tap = cycle max wattage (`20..240 W`); long-press = reset active bank.
    * `SCOPE` / `CURVE`: Tap = toggle `RUN/HOLD` or timebase (`30s/2m/10m`); tap top-left, swipe vertically, or long-press = cycle scale or `V/A` ↔ `D+/D-`.
    * `CABLE`: Tap = advance test step (`V0` → load → reset); tap top card (`y < 52`) or long-press = cycle cable length.
    * `ENV`: Tap barometer card = zero relative altitude; tap bubble level or long-press = toggle `Tilt Nav`.
    * `AUDIO`: Tap = toggle peak-hold caps; long-press = clear peaks.
    * `SETUP`: Swipe up/down to scroll; **tap any row** to adjust/run it (`USB UBOOT` requires a 2nd confirmation tap once focused); **long-press** saves to `VM` and returns to `LIVE`.
* **2 Physical Buttons (`PA11` Left, `PB07` Right):**
  * `R` short = next page (`SETUP`: next); `R` long = reset bank / save & exit `SETUP`; `L` short/long = page-specific primary/secondary actions shown in the footer; `L+R` chord = toggle `LIVE` ↔ `BIG`.

## Build & Flash

```powershell
.\scripts\build.ps1 -Project meter -Clean

# Option A: via BR35UBOOT1.00 (Administrator PowerShell)
.\scripts\flash-slot.ps1 -SlotPath .\firmware-builds\t3-meter-fw-slot.bin

# Option B: via built-in USB-HID-IAP bootloader (0483:5750) using a packed 0x138000 full image
.\.venv\Scripts\python.exe .\scripts\atorch_iap_flash.py .\firmware-builds\t3-meter-fw-full.bin
```
