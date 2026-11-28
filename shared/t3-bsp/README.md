# `shared/t3-bsp` — Shared Board Support Package (ATORCH / JUWEI T3)

This directory provides the shared hardware abstraction for [`projects/t3-meter-fw`](../../projects/t3-meter-fw/README.md) based on the hardware mapping in [`AGENTS.md`](../../AGENTS.md) and the resolved `BR35` SDK definitions.

## Structure

* [`include/t3_board.h`](include/t3_board.h) — Pin, I2C, GPADC, power-gate, and flash-slot constants for the T3 (`AC707N` / `BR35`).
* [`include/t3_bsp.h`](include/t3_bsp.h) & [`src/t3_bsp.c`](src/t3_bsp.c) — Hardware drivers and persistent USB debug buffer: soft `I2C1` (`PB02`/`PB01`) for `INA226`, `SC7A20`, `BMP280`, `ENS220`; soft `I2C0` + `PB08` IRQ (`CST816D` with 60 ms release fallback); internal 16 kHz microphone ADC + 16-band DFT (`t3_bsp_audio_*`); OEM factory calibration reader (`t3_bsp_read_oem_cal()`); vibration motor (`IO_MT_PG`), LCD power enable (`PA07`), USB UBOOT hook (`go_mask_usb_updata()`), and 2 KB persistent USB debug/crash-dump RAM (`0x00136600..0x00136E00`).
* [`include/t3_bringup_ui.h`](include/t3_bringup_ui.h) & [`src/t3_bringup_ui.c`](src/t3_bringup_ui.c) — LVGL v8 bring-up screen (`jl_gui_init()`) with live `INA226` telemetry, sensor probe badges, touch coordinates, `[BUZZ]`, and `[UBOOT]`.

## Hardware Overview (`AC707N` / `BR35`, `pi32v2`)

* **Display (`ST7789V`, 240×240 RGB565 IPS):**
  * Hardware `JL_DBI` (`0x00fd4320` / `0x00fe2228`), `RST = PC00`, `PA07` as output, init registers `MADCTL = 0x00`, `COLMOD = 0x05`, `INVON = 0x21`.
  * Backlight PWM: `IO_LCD_PG` (`0xE7`, `power_gate_pwm` @ `10 kHz`).
* **Touchscreen (`CST816D`):**
  * `I2C0` on `PA06` (SCL) / `PA05` (SDA) @ `100 kHz`, 7-bit address `0x15` (`chip = 0xb6`), `RST = PA02`, `INT = IO_PORTB_08` (`PB08` falling-edge IRQ + 60 ms release fallback).
  * SDK `cst816d_upgrade()` is permanently disabled in [`scripts/apply_t3_bsp.py`](../../scripts/apply_t3_bsp.py) so the touch panel flash is never overwritten.
* **Sensor Bus (`I2C1`):**
  * `PB02` (SCL) / `PB01` (SDA) for `INA226` (`0x40`), `SC7A20` (`0x19`), and `BMP280` (`0x77`) / `ENS220` (`0x20`).
* **Analog Channels (`JL_GPADC`), Audio & Haptics:**
  * `PB00`: NTC thermistor (`AD_CH_IO_PB0 = 0x00100007`)
  * `PC02` / `PC03`: USB `D-` / `D+` (`0x00100009` / `0x0010000a`)
  * `PA10`: AC-coupled `VBUS` ripple (`ADC_CH_IO_PA10 = 0x00100004`)
  * Internal Audio ADC (`AUDIO_ADC_MIC_0`, 16 kHz) → SPL dB & 16-band DFT (`t3_bsp_audio_start()` / `t3_bsp_audio_get_levels()`)
  * Vibration motor: `IO_MT_PG` (`0xE8`, `power_gate_pwm` @ `10 kHz`)
* **Physical Buttons:**
  * `PB07` (Right) and `PA11` (Left), both active-LOW with internal 10k pull-ups (`t3_bsp_scan_keys()`).
* **USB Reflashing & Live Debug EP0 Hooks:**
  * `user_setup.c` (`VID=0x0483`, `PID=0x5B50`/`0x5750`, `GET_STATUS`, `wIndex=0x00FE`):
    * `wValue=0x00FC`: Enter ROM bootloader (`BR35UBOOT1.00`) via [`scripts/enter_uboot.py`](../../scripts/enter_uboot.py).
    * `wValue=0x00FD`: Touch/key live diagnostics (`16` bytes, [`scripts/touch_diag.py`](../../scripts/touch_diag.py)).
    * `wValue=0x00C0..0x00DF` (32 × 64 B) & `0x00F9`: Read or clear persistent 2 KB `printf()` + RAM-resident `excpt_putbyte` crash-dump buffer (`0x00136600..0x00136E00`) via [`scripts/usb_log.py`](../../scripts/usb_log.py).
* **Slot Packaging (`SDFILE` Requirement):**
  * [`scripts/pack_t3_slot.py`](../../scripts/pack_t3_slot.py) automatically appends the `54,048` B (`0xd320`) OEM resource `SDFILE` directly after `app.bin` (`0x100 + app_len`) so `sdfile_init()` / `syscfg_tools_init()` does not block at boot.

## Live Verification Status (2026-11-29)

| Subsystem | Status | Observation on T3 Hardware |
| :--- | :--- | :--- |
| **`ST7789V` (240×240 IPS)** | Verified | Renders LVGL v8 UI cleanly via `JL_DBI` + `IO_LCD_PG` PWM backlight |
| **`CST816D` (Touch)** | Verified | `addr=0x15 chip=0xb6`, `PB08` IRQ + 25 ms swipe/tap/long-press verified live |
| **`INA226` (`0x40`)** | Verified | `INA:OK`, bidirectional `VBUS`/`IBUS`/`W` accurate; OEM `VM` cal loaded |
| **`SC7A20` (`0x19`)** | Verified | `SC7:OK` on `I2C1` (`PB02`/`PB01`), bubble level & tilt navigation |
| **`ENS220` (`0x20`) / `BMP280`** | Verified | `ENS:OK`, `BMP:--` → test board uses `ENS220` |
| **`IO_MT_PG` (Vibration Motor)** | Verified | Tactile pulses verified on touch, alerts, and button actions |
| **Buttons (`PA11` / `PB07`)** | Verified | Dual-button navigation (short/long/chord) working |
| **Internal Audio ADC (16 kHz)** | Verified | Live dB meter & 16-band DFT spectrum on `AUDIO` page |
| **USB Slave & Live Log (`0483:5B50`)** | Verified | EP0 touch diag + `usb_log.py` (`magic=0x54334442`, `288 MHz`) working |
