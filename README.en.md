English · [简体中文](README.md)

# IC-7100 Pocket Radio

<p align="center">
  <img src="assets/images/ic7100_shortwave_cover.png" alt="Shortwave radio illustration" width="420">
</p>
<p align="center"><sub>Shortwave radio illustration (concept image, not a product photo)</sub></p>

A pocket CI-V console for the **ICOM IC-7100**, built on ESP32-C3: a 240×320
display and three keys become a handheld control head. The top key steps the
frequency up, the middle key down, OK toggles V/M, and in M mode a double-press
of the top key changes banks A–E. Hold the middle key to transmit and release to
stop. Frequency and mode stay on screen next to live signal, power, SWR, voltage
and current meters, so you can read the rig without standing next to it.

Everything runs over a TCP serial passthrough on your Wi-Fi network: no FoloToy
AI Passport account, cloud service, or companion app is needed. When no radio is
attached, the same screen switches to the internet radio - 130 Chinese stations,
tap to change, hold to adjust volume, one key to pause. The two programs are
mutually exclusive and switch with a single key.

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

The settings menu has 12 items: operating mode, tuning step, transmit power,
noise reduction, V/M mode, memory bank, receive volume, top-key action,
middle-key action, network/provisioning, setup hotspot, and switch program. In
the menu, a top-key short press increases a value and double/long press
decreases it; OK cycles items with short/double press and returns with a long
press.

## Internet radio

In Settings go to 12/12 "Switch program" and press the top key; long-press OK in
the radio to return to the console. The two programs are mutually exclusive -
only one runs at a time.

| Key | Short press | Long press |
| --- | --- | --- |
| Top | Next station | Volume +5 |
| Middle | Previous station | Volume −5 |
| OK | Play / pause | Back to the IC-7100 console |

- 130 built-in Chinese stations played as MP3 streams, with a short pre-buffer
  before the first sound.
- Fetching and playback run in separate tasks around a ring buffer; when a
  station closes a segment, playback rejoins in the background, so audio keeps
  going and the screen never falls back to "Connecting".
- With the setup hotspot on, `192.168.4.1` → "Station list & management" lets
  you add, rename, hide or restore stations and play one directly; changes stay
  in sync with the panel.
- Stations and custom entries live in NVS and survive power loss.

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
