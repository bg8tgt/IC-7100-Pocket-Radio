**English** · [简体中文](/docs/README.zh_CN.md)

# IC-7100 Pocket Radio

A pocket CI-V console for the **ICOM IC-7100**, built on ESP32-C3. It turns a
240×320 display and three keys into a handheld control head: change frequency
and memory channels, key the transmitter, and read live meters. The device
talks to the radio over a TCP serial passthrough on your Wi-Fi network.
Everything runs locally between this device and your IC-7100 — no FoloToy AI
Passport account, cloud service, or companion app is needed.

> This branch is the IC-7100 console application, not a generic hardware-test
> baseline. Its screens, interactions, and tasks were designed for this radio.

## What it does

| Feature | Details |
| --- | --- |
| Frequency and memory control | VFO mode steps the frequency; memory mode steps channels (1–99) and banks (A–E). Frequency/mode read-backs confirm the change, and the bank/channel selection is persisted in NVS and re-applied on reconnect. |
| PTT | Hold the middle key for about 0.5 s to transmit; release to stop. Any page change forces a stop so a held key can never leave the rig transmitting. Transmit state is also read back from the radio. |
| Live meters | CI-V polling for S-meter, transmit power, SWR, supply voltage and current. Wi-Fi status and radio link status are shown separately so a local network failure is not mistaken for a radio failure. |
| Spectrum / waterfall | A bounded 64-bin spectrum history, kept independent of LVGL so the history logic can be host-tested. |
| Battery status | Reads the fuel gauge and shows a percentage and a four-segment icon; a missing gauge is handled as unavailable. |
| Provisioning and persistence | A SoftAP web form sets Wi-Fi, radio host/port, CI-V address and baud, A/B channels, step, power, volume and side-key actions. Settings are saved in NVS. |

The TCP link carries CI-V control, meters and PTT only. The audio path and
codec are retained for a future audio gateway; audio does not travel over this
link.

## Before you start

- Put the IC-7100 on the LAN and enable its TCP serial passthrough (for example
  `192.168.1.100:4001`). Default CI-V address is `0x88`; the serial server side
  uses 19200 baud (8N1).
- A 2.4 GHz Wi-Fi network. Credentials are set through the provisioning page;
  the repository contains no default accounts or passwords.
- The board is ESP32-C3 / 8 MB Flash / no PSRAM with a 240×320 ST7789P3 display,
  three-key ADC keypad, ES8311 audio, and an optional CW2017 fuel gauge. Pin
  facts live only in `components/bsp/include/bsp_pins.h`.

## Key map

| Key | Short press | Double press | Long press |
| --- | --- | --- | --- |
| Top | Frequency / memory channel up | Select memory bank A–E in M mode; step down in VFO mode | Toggle V/M mode |
| Middle | Frequency / memory channel down | Unassigned | PTT after about 0.5 s; release stops transmit |
| OK | Toggle V/M mode | Previous memory channel in M mode; custom side action in VFO mode | Open settings |

The settings menu has 12 items: operating mode, tuning step, transmit power,
noise reduction, V/M mode, memory bank, receive volume, top-key action,
middle-key action, network/provisioning, setup hotspot, and switch program. In
the menu, a top-key short press increases a value and double/long press
decreases it; OK cycles items with short/double press and returns with a long
press.

Item 12, "Switch program", uses the top key to swap between the IC-7100 console
and the internet radio; the two programs are mutually exclusive. In the radio,
top/middle short presses change station, holding either adjusts volume, OK plays
or pauses and a long press returns to the console. With the hotspot on,
`192.168.4.1` → "Station list & management" lets you add, rename or hide
stations.

On the network screen, a short OK press starts the provisioning hotspot and a
long press returns.

## Provisioning

1. Open the network screen and short-press OK to start the hotspot; connect your
   phone to `AI-Passport-ICOM`.
2. Browse to `192.168.4.1` and enter the Wi-Fi SSID/password, radio host and
   port, baud rate, CI-V address (`88` for the IC-7100), A/B channel frequencies
   and modes, step, power, volume, NR and side-key actions.
3. Saving stops the hotspot, reconnects to Wi-Fi and re-establishes the CI-V
   link. Settings are stored in NVS.

CI-V frames use `FE FE 88 E0 <command> FD`. Encoding and parsing are pure logic
with host-side unit tests.

## Code layout

| Path | Purpose |
| --- | --- |
| `main/icom_protocol.c`, `.h` | CI-V frame build/parse helpers (pure logic, host-tested) |
| `main/icom_net.c`, `.h` | Wi-Fi, TCP passthrough, PTT, polling, command queue, reconnect |
| `main/app_ui.c`, `.h` | Instrument screens, key actions, LVGL widgets, CJK font |
| `main/app_config.c`, `.h` | NVS configuration and memory-channel cache |
| `main/app_provision.c`, `.h` | SoftAP provisioning page and handlers |
| `main/app_audio.c`, `.h` | Audio path and codec handling |
| `main/battery_status.c`, `main/waterfall.c` | Battery presentation and bounded spectrum history |
| `components/bsp/` | Display, button, I2C, battery and audio board support |
| `tests/`, `tools/` | Host unit tests; build, font generation and firmware verification scripts |

Cross-task data is passed through plain snapshots. LVGL objects are touched only
from the LVGL task; button callbacks never block, and slow work happens in
worker tasks.

## Building and testing

Requires ESP-IDF 5.5.3 for ESP32-C3. From this directory:

```sh
idf.py set-target esp32c3
idf.py build
idf.py -p <PORT> flash monitor
```

`sdkconfig.defaults` holds the target, 8 MB flash, custom partition table,
USB-Serial-JTAG console and LVGL defaults; `sdkconfig` is intentionally not
committed.

Chinese UI text uses the generated SimHei subset `main/app_font_cjk_16.c`.
After editing any on-screen string, regenerate the font and check coverage:

```sh
python tools/build_ui_font.py --font C:/Windows/Fonts/simhei.ttf --no-compress
python tools/check_font_coverage.py
```

Run the repository validation gate before flashing:

```sh
python tools/check_repo.py
python tools/verify_firmware.py build
```

## Documentation index

| Document | What you will find |
| --- | --- |
| [Environment setup](/docs/development/engineering/environment-setup.md) | ESP-IDF and toolchain installation |
| [Build and test](/docs/development/engineering/build-and-test.md) | Builds, host tests and firmware verification |
| [Firmware layout](/docs/development/engineering/firmware-layout.md) | Partition table and merged-image flashing |
| [Chinese fonts](/docs/development/engineering/lvgl-chinese-fonts.md) | Glyph coverage and blank-text troubleshooting |
| [Hardware guide](/docs/hardware-design/AI_HARDWARE_DEVELOPMENT_GUIDE.md) | Board facts, interface boundaries and acceptance |
| [Changelog](/docs/CHANGELOG.md) | Release history |

The engineering and hardware documents cover the underlying platform; material
written for the original template application is outside this console's feature
scope. This page and `main/` are authoritative for application behavior.

---

[MIT License](/LICENSE)
