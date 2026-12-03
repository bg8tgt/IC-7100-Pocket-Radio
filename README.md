# IC-7100 Pocket Radio

A pocket CI-V console for the **ICOM IC-7100**, built on ESP32-C3. It turns a
small display-and-three-key device into a handheld control head for the radio:
change frequency and memory channels, key the transmitter, and read live
meters, straight from the radio's TCP serial server on your Wi-Fi network.

No FoloToy AI Passport account, cloud service, or companion app is needed.
Everything runs locally between this device and your IC-7100.

## What it does

- **Frequency and memory control** — in VFO mode the top/middle keys step the
  frequency; short-press the OK key to switch to memory mode, where the same
  keys step through channels. A double-press of the top key changes the
  memory bank (A–E), and the OK key can be reassigned to step memory channels
  down. Step size, V/M behavior and key functions are configurable.
- **PTT** — hold the middle key to transmit, release to stop. The transmit
  state is also read back from the radio and shown on screen.
- **Live meters** — signal strength, transmit power, SWR, supply voltage and
  current are polled over CI-V and displayed on the home screen.
- **Waterfall display** — a bounded 64-bin spectrum history rendered on the
  screen, kept independent of LVGL so the history logic can be unit-tested.
- **Battery status** — reads the fuel gauge and shows both a percentage and a
  four-segment icon; a missing gauge is handled gracefully.
- **Provisioning page** — a small SoftAP web form (`AI-Passport-ICOM` →
  `192.168.4.1`) sets the Wi-Fi network, the radio's IP/port, the CI-V address
  and other preferences. Settings persist in NVS.

The device connects to the IC-7100 over a TCP serial passthrough (CI-V frames
`FE FE 88 E0 <cmd> FD`). The transport, protocol encoding, UI, battery and
waterfall logic are separated so the protocol and presentation helpers have
host-side tests.

## Operation

| Key | Short press | Double press | Long press |
| --- | --- | --- | --- |
| Top | Frequency / channel up | Next memory bank (M mode), step down (VFO mode) | V/M mode toggle |
| Middle | Frequency / channel down | — | PTT (hold to transmit, release to stop) |
| OK / bottom | V/M mode toggle | Previous memory channel (M mode), custom side action (VFO mode) | Settings menu |

Holding the OK key in the settings menu opens the 12-item configuration
screen; the network and provisioning pages are reached from there.

## Code layout

| Path | Purpose |
| --- | --- |
| `main/icom_protocol.c`, `.h` | CI-V / transport frame build and parse helpers (pure logic, host-tested) |
| `main/icom_net.c`, `.h` | Wi-Fi station, TCP serial link, polling, reconnect and command queue |
| `main/app_ui.c`, `.h` | Screens, key actions, LVGL widgets and CJK font selection |
| `main/app_audio.c`, `.h` | Audio path and codec handling |
| `main/app_config.c`, `.h` | NVS-backed configuration |
| `main/app_provision.c`, `.h` | SoftAP web provisioning form and handlers |
| `main/battery_status.c`, `.h` | Battery presentation helpers |
| `main/waterfall.c`, `.h` | Bounded spectrum history |
| `components/bsp/` | Display, button, I2C, battery and audio board support |
| `tests/` | Host unit tests (protocol, battery, waterfall, key guard, etc.) |
| `tools/` | Build, font-generation, coverage and firmware verification scripts |

## Building

Requires ESP-IDF 5.5.3 for ESP32-C3. From this directory:

```sh
idf.py set-target esp32c3
idf.py build
idf.py -p <PORT> flash monitor
```

Wi-Fi credentials are **not** bundled. Use the provisioning page to set the
network and your radio's address. `sdkconfig.defaults` holds the target, flash
size (8 MB), custom partition table, console over USB-Serial-JTAG and LVGL
settings; `sdkconfig` is intentionally not committed.

Chinese UI text uses a generated SimHei subset (`main/app_font_cjk_16.c`).
After editing any on-screen string, regenerate the font and check coverage:

```sh
python tools/build_ui_font.py --font C:/Windows/Fonts/simhei.ttf --no-compress
python tools/check_font_coverage.py
```

## Testing

The protocol, battery, waterfall and key-guard logic is independent of
ESP-IDF and LVGL and can be tested on the host. Run the repository validation
gate before flashing:

```sh
python tools/check_repo.py
python tools/verify_firmware.py build
```

## Detailed documentation

[English](docs/README.md) · [简体中文](docs/README.zh_CN.md)

## License

See [LICENSE](LICENSE).
