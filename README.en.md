English · [简体中文](README.md)

# IC-7100 Pocket Radio

<p align="center">
  <img src="assets/images/ic7100_shortwave_cover.png" alt="Shortwave radio illustration" width="420">
</p>
<p align="center"><sub>Shortwave radio illustration (concept image, not a product photo)</sub></p>

A pocket CI-V console for the **ICOM IC-7100**, built on ESP32-C3. It turns a
240×320 display and three keys into a handheld control head for the radio:
change frequency and memory channels, key the transmitter, and read live
meters over a TCP serial passthrough on your Wi-Fi network. No FoloToy AI
Passport account, cloud service, or companion app is needed; everything runs
locally between this device and your IC-7100.

<p align="center">
  <img src="assets/images/ic7100_home_ui_preview.png" alt="IC-7100 console home screen preview" width="360">
</p>
<p align="center"><sub>Home screen preview (concept image)</sub></p>

## What it does

- **Frequency and memory control** — in VFO mode the top/middle keys step the
  frequency; short-press OK to switch to memory mode, where the same keys step
  through channels. A double-press of the top key changes the memory bank
  (A–E); a double-press of OK steps back one memory channel, or runs a custom
  side action. Step size, V/M behavior and key functions are configurable.
- **PTT** — hold the middle key for about 0.5 s to transmit, release to stop.
  The transmit state is read back from the radio; a page change forces a stop
  so a held key can never leave the rig transmitting.
- **Live meters** — signal strength, transmit power, SWR, supply voltage and
  current are polled over CI-V and shown on the home screen. Wi-Fi and radio
  link states are displayed separately.
- **Spectrum display** — a bounded 64-bin spectrum history, independent of
  LVGL so the logic can be host-tested.
- **Battery status** — reads the fuel gauge and shows a percentage and a
  four-segment icon; a missing gauge is handled as unavailable.
- **Provisioning page** — connect to the `AI-Passport-ICOM` hotspot and visit
  `192.168.4.1` to set Wi-Fi, radio IP/port, CI-V address and other settings.
  Everything is persisted in NVS.
- **Internet radio** — the same screen can play MP3 streams when no radio is
  attached: a dedicated fetch task plus ring buffer, automatic reconnect on
  station switch or stream loss. Built-in stations can be renamed, re-pointed
  or hidden, and you can add your own. The `/manage` page stays in sync with the
  panel, so edits show up on the device immediately.

CI-V frames use `FE FE 88 E0 <command> FD`. Transport, protocol encoding, UI,
battery and spectrum logic are separated, with host-side tests for the pure
helpers.

## Key map

| Key | Short press | Double press | Long press |
| --- | --- | --- | --- |
| Top | Frequency / channel up | Select memory bank A–E (M mode), step down (VFO mode) | V/M mode toggle |
| Middle | Frequency / channel down | Unassigned | PTT, release to stop |
| OK | V/M mode toggle | Previous memory channel (M mode), custom side action (VFO mode) | Settings menu |

The settings menu has 10 items: operating mode, tuning step, transmit power,
noise reduction, V/M mode, memory bank, receive volume, top-key action,
middle-key action, and network/provisioning. In the menu, a top-key short press
increases a value and double/long press decreases it; OK cycles items with
short/double press and returns with a long press.

## Code layout

| Path | Purpose |
| --- | --- |
| `main/icom_protocol.c`, `.h` | CI-V frame build/parse helpers (pure logic, host-tested) |
| `main/icom_net.c`, `.h` | Wi-Fi, TCP passthrough, polling, reconnect, command queue |
| `main/app_ui.c`, `.h` | Screens, key actions, LVGL widgets, CJK font |
| `main/app_audio.c`, `.h` | Audio path and codec handling |
| `main/app_config.c`, `.h` | NVS-backed configuration |
| `main/app_provision.c`, `.h` | SoftAP provisioning form, station management and handlers |
| `main/radio_app.c`, `.h` | Internet radio: fetch task, ring buffer, ICY parsing, playback scheduling |
| `main/radio_stations.c`, `.h` | Station table and NVS storage for custom stations |
| `components/radio_decoder/` | MP3 decoder component and built-in station table |
| `main/battery_status.c`, `main/waterfall.c` | Battery presentation and bounded spectrum history |
| `components/bsp/` | Display, button, I2C, battery and audio board support |
| `tests/` | Host unit tests (protocol, battery, spectrum, key guard, etc.) |
| `tools/` | Build, font generation, coverage and firmware verification scripts |

## Building

Requires ESP-IDF 5.5.3 for ESP32-C3. From this directory:

```sh
idf.py set-target esp32c3
idf.py build
idf.py -p <PORT> flash monitor
```

Wi-Fi credentials are **not** bundled; use the provisioning page to set the
network and radio address. `sdkconfig.defaults` holds the target, 8 MB flash,
custom partition table, USB-Serial-JTAG console and LVGL settings;
`sdkconfig` is intentionally not committed.

Chinese UI text uses the generated SimHei subset `main/app_font_cjk_16.c`.
After editing any on-screen string, regenerate the font and check coverage:

```sh
python tools/build_ui_font.py --font C:/Windows/Fonts/simhei.ttf --no-compress
python tools/check_font_coverage.py
```

## Testing

Protocol, battery, spectrum and key-guard logic is independent of ESP-IDF and
LVGL and can be tested on the host. Run the validation gate before flashing:

```sh
python tools/check_repo.py
python tools/verify_firmware.py build
```

## Detailed documentation

[English](docs/README.md) · [简体中文](docs/README.zh_CN.md)

## License

See [LICENSE](LICENSE).
