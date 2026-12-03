[English](README.en.md) · 简体中文

# IC-7100 随身控制台

<p align="center">
  <img src="assets/images/ic7100_shortwave_cover.png" alt="短波电台氛围图" width="420">
</p>
<p align="center"><sub>短波电台氛围图（示意图，非实物照片）</sub></p>

基于 **ESP32-C3** 的 ICOM IC-7100 手持 CI‑V 控制台，一块 240×320 屏幕加三个按键，就是把 IC‑7100 的控制头装进口袋：上键加频率、中键减频率，OK 切 V/M，M 模式里双击上键换 A–E 记忆组；长按中键发射、松手即停。主页常驻频率与工作模式，旁边是信号、功率、驻波、电压、电流五项实时仪表，人不在电台旁边也能一眼看清工作状态。

设备通过 Wi‑Fi 内的 TCP 串口透传连接 IC‑7100，**不需要 FoloToy AI Passport 账号、云服务或配套 App**，全部功能在本机与电台之间完成。不接电台时，同一块屏幕还能切到网络收音机：内置 130 个中文电台，短按换台、长按调音量、一键暂停，两个程序严格互斥，随时一键互切。

<p align="center">
  <img src="assets/images/ic7100_home_ui_preview.png" alt="IC-7100 控制台主页界面预览" width="360">
</p>
<p align="center"><sub>控制台主页界面预览（示意图）</sub></p>

## 功能

- **频率与记忆控制** — VFO 模式用上/中键调频率；OK 键短按切换到 M 记忆模式，用同样按键切换频道。上键双击切换 A–E 记忆组；OK 键双击可在记忆模式退一个频道，也可自定义为侧键功能。步进、V/M 行为和按键功能均可设置。
- **PTT 发射** — 长按中键约 0.5 秒开始发射，松开即停；发射状态从电台回读并显示，页面切换时会强制停发，避免按键卡住导致长发。
- **实时仪表** — 通过 CI‑V 轮询信号强度、发射功率、驻波比、供电电压与电流，显示在主页。Wi‑Fi 状态和电台链路状态分开显示。
- **频谱显示** — 有界的 64 段频谱历史；逻辑独立于 LVGL，可单独做主机测试。
- **电池状态** — 读取电量计，显示百分比与四段电量图标；未装电量计时按不可用处理。
- **配网页** — 连接热点 `AI-Passport-ICOM` 后访问 `192.168.4.1`，设置 Wi‑Fi、电台 IP/端口、CI‑V 地址等参数，保存在 NVS 中，掉电不丢失。
- **网络收音机** — 不接电台时可用同一块屏幕播放网络电台（MP3 直播流）：独立取流任务 + 环形缓冲，切台、断流自动重连；内置台可改名、换地址、隐藏，另可添加自定义台。网页 `/manage` 与面板同步控制，增删电台、改显示名都会立即反映到设备上。

CI‑V 帧格式为 `FE FE 88 E0 <命令> FD`。传输、协议编解码、界面、电量与频谱逻辑相互分离，协议和界面辅助代码都有主机侧测试。

## 按键操作

| 按键 | 短按 | 双击 | 长按 |
| --- | --- | --- | --- |
| 上键 | 频率 / 频道 +1 | 切换记忆组 A–E（M 模式）；反向步进（VFO 模式） | V/M 模式切换 |
| 中键 | 频率 / 频道 −1 | 无定义 | PTT 发射，松开停发 |
| OK 键 | V/M 模式切换 | 上一记忆频道（M 模式）；自定义侧键功能（VFO 模式） | 打开设置菜单 |

设置菜单共 12 项：工作模式、调谐步进、发射功率、降噪 NR、V/M 模式、M 记忆组、接收音量、上键功能、中键功能、网络与配网、配网热点、切换程序。菜单内上键短按增加数值、双击/长按减少数值；OK 短按切下一项、双击切上一项、长按返回。

## 网络收音机

设置菜单翻到 12/12「切换程序」按上键进入，收音机里长按 OK 回到控制台；两个程序严格互斥，同一时刻只运行一个。

| 按键 | 短按 | 长按 |
| --- | --- | --- |
| 上键 | 下一台 | 音量 +5 |
| 中键 | 上一台 | 音量 −5 |
| OK 键 | 播放 / 暂停 | 返回 IC‑7100 控制台 |

- 内置 130 个中文电台，按 MP3 直播流播放；起播先缓冲一小段再开声。
- 取流与播放分成两个任务，中间是环形缓冲；源站分段断开时在后台续接，声音不断，界面也不会退回“连接中”。
- 打开配网热点后，在 `192.168.4.1` 的「电台列表与管理」里可以新增、改名、隐藏或恢复电台，点「听」直接播放，切台与音量和面板实时同步。
- 电台表与自定义台存在 NVS，掉电不丢。

## 代码结构

| 路径 | 作用 |
| --- | --- |
| `main/icom_protocol.c`、`icom_protocol.h` | CI‑V 帧构造与解析（纯逻辑，主机测试） |
| `main/icom_net.c`、`icom_net.h` | Wi‑Fi、TCP 串口透传、轮询、重连与命令队列 |
| `main/app_ui.c`、`app_ui.h` | 页面、按键动作、LVGL 控件与中文字体 |
| `main/app_audio.c`、`app_audio.h` | 音频通道与编解码器 |
| `main/app_config.c`、`app_config.h` | NVS 参数存储 |
| `main/app_provision.c`、`app_provision.h` | SoftAP 配网页、电台管理与保存处理 |
| `main/radio_app.c`、`radio_app.h` | 网络收音机：取流任务、环形缓冲、ICY 处理与播放调度 |
| `main/radio_stations.c`、`radio_stations.h` | 电台表与自定义台的 NVS 存储 |
| `components/radio_decoder/` | MP3 解码组件与内置电台表 |
| `main/battery_status.c`、`main/waterfall.c` | 电量显示与有界频谱历史 |
| `components/bsp/` | 显示、按键、I2C、电池与音频板级支持 |
| `tests/` | 协议、电量、频谱、按键保护等主机单元测试 |
| `tools/` | 构建、字库生成、字形检查与固件校验脚本 |

## 编译

需要 ESP-IDF 5.5.3（ESP32-C3）。在本目录执行：

```sh
idf.py set-target esp32c3
idf.py build
idf.py -p <PORT> flash monitor
```

仓库不包含 Wi‑Fi 凭证；请用配网页设置网络和电台地址。`sdkconfig.defaults` 包含目标芯片、8 MB Flash、自定义分区表、USB Serial/JTAG console 和 LVGL 配置；`sdkconfig` 不提交。

界面中文使用生成的 SimHei 子集 `main/app_font_cjk_16.c`。修改任何屏幕文案后，重新生成字库并检查覆盖：

```sh
python tools/build_ui_font.py --font C:/Windows/Fonts/simhei.ttf --no-compress
python tools/check_font_coverage.py
```

## 测试

协议、电量、频谱和按键保护逻辑不依赖 ESP-IDF/LVGL，可在主机上测试。烧录前运行仓库校验：

```sh
python tools/check_repo.py
python tools/verify_firmware.py build
```

## 详细文档

[中文说明](docs/README.zh_CN.md) · [English](docs/README.md)

## 许可证

见 [LICENSE](LICENSE)。
