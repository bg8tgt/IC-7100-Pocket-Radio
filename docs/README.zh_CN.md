[English](/docs/README.md) · **简体中文**

# IC-7100 随身控制台

基于 **ESP32-C3** 的 ICOM IC-7100 手持 CI-V 控制台。它把一块 240×320 屏幕和三个按键变成电台的随身控制头：切换频率与记忆频道、按键发射、读取实时仪表数据。设备通过局域网内的 TCP 串口透传与 IC-7100 通信，所有功能在本机与电台之间完成，**不需要 FoloToy AI Passport 账号、云服务或配套 App**。

> 本分支是 IC-7100 控制台应用，不是通用硬件测试基线。界面、交互与任务均为该应用专门设计。

## 它能做什么

| 功能 | 说明 |
| --- | --- |
| 频率与记忆控制 | VFO 模式调频率；M 模式切换记忆频道（1–99）与记忆组（A–E）。频率/模式回读由 CI-V 确认，记忆组与频道选择写入 NVS，重新连接后自动恢复到电台。 |
| PTT 发射 | 长按中键约 0.5 秒开始发射，松开即停；任何页面切换都会强制停发，避免按键跨页面卡住导致长发。发射状态同时从电台回读显示。 |
| 实时仪表 | 通过 CI-V 轮询信号强度（S 表）、发射功率、驻波比、供电电压与电流；Wi‑Fi 状态和电台链路状态分别显示，便于区分本机断网与电台失联。 |
| 频谱/瀑布显示 | 有界的 64 段频谱历史，绘制逻辑独立于 LVGL，可脱离硬件做主机测试。 |
| 电池状态 | 读取电量计，显示百分比和四段电量图标；未安装电量计时按“不可用”处理。 |
| 配网与持久化 | SoftAP 网页设置 Wi‑Fi、电台地址/端口、CI‑V 地址与波特率、A/B 频道、步进、功率、音量、侧键功能等，保存后写入 NVS。 |

TCP 链路只承载 CI‑V 控制、仪表与 PTT；音频通道与编解码器保留给后续音频网关扩展，不依赖本链路传输音频。

## 使用前准备

- IC-7100 接入局域网，并开启 TCP 串口服务器（例如 `192.168.1.100:4001`）。CI‑V 地址码默认 `0x88`，串口服务器侧波特率默认 19200（8N1）。
- 2.4 GHz Wi‑Fi；凭证由配网页设置，仓库不包含任何默认账号或密码。
- 板卡为 ESP32-C3 / 8 MB Flash / 无 PSRAM，带 240×320 ST7789P3 屏幕、三键 ADC 键盘、ES8311 音频与可选 CW2017 电量计。引脚定义只以 `components/bsp/include/bsp_pins.h` 为准。

## 按键操作

| 按键 | 短按 | 双击 | 长按 |
| --- | --- | --- | --- |
| 上键 | 频率 / 记忆频道 +1 | M 模式切换 A–E 记忆组；VFO 模式反向步进 | V/M 模式切换 |
| 中键 | 频率 / 记忆频道 −1 | 无定义 | 约 0.5 秒后 PTT 发射，松开停发 |
| OK 键 | V/M 模式切换 | M 模式频道 −1；VFO 模式执行自定义侧键功能 | 打开设置菜单 |

设置菜单共 12 项：工作模式、调谐步进、发射功率、降噪 NR、V/M 模式、M 记忆组、接收音量、上键功能、中键功能、网络与配网、配网热点、切换程序。菜单内上键短按增加数值、双击/长按减少数值；OK 短按切下一项、双击切上一项、长按返回。

第 12 项「切换程序」按上键在 IC‑7100 控制台与网络收音机之间切换，两个程序严格互斥。收音机里上键短按下一台、中键短按上一台，长按任一键调音量，OK 短按播放/暂停、长按回控制台；打开配网热点后可在 `192.168.4.1` 的「电台列表与管理」里增删、改名、隐藏电台。

网络页面按 OK 短按开启配网热点，长按返回。

## 配网

1. 在网络页面按 OK 开启热点，手机连接 `AI-Passport-ICOM`。
2. 浏览器访问 `192.168.4.1`，填写 Wi‑Fi SSID/密码、电台 IP 与端口、波特率、地址码（IC‑7100 为 `88`），以及 A/B 频道频率与模式、步进、功率、音量、NR、侧键功能。
3. 保存后热点关闭，设备重连 Wi‑Fi 并重新建立 CI‑V 链路；参数保存在 NVS 中。

CI‑V 帧格式为 `FE FE 88 E0 <命令> FD`。协议编解码为纯逻辑代码，主机侧有单元测试。

## 代码结构

| 路径 | 作用 |
| --- | --- |
| `main/icom_protocol.c`、`icom_protocol.h` | CI‑V 帧构造与解析（纯逻辑，主机测试） |
| `main/icom_net.c`、`icom_net.h` | Wi‑Fi、TCP 透传、PTT、轮询、命令队列与断线重连 |
| `main/app_ui.c`、`app_ui.h` | 仪表盘页面、按键动作、LVGL 控件与中文字体 |
| `main/app_config.c`、`app_config.h` | NVS 配置与记忆频道缓存 |
| `main/app_provision.c`、`app_provision.h` | SoftAP 配网页面及保存处理 |
| `main/app_audio.c`、`app_audio.h` | 音频通道与 codec 处理 |
| `main/battery_status.c`、`main/waterfall.c` | 电量显示与有界频谱历史 |
| `components/bsp/` | 显示、按键、I2C、电池、音频板级支持 |
| `tests/`、`tools/` | 主机单元测试；构建、字库生成与固件校验脚本 |

跨任务数据以简单快照传递，LVGL 对象只在 LVGL 任务中访问。按键回调不阻塞；网络、配网等慢操作在工作任务中完成。

## 构建与验证

需要 ESP-IDF 5.5.3（ESP32-C3）。在本目录执行：

```sh
idf.py set-target esp32c3
idf.py build
idf.py -p <PORT> flash monitor
```

`sdkconfig.defaults` 提供目标芯片、8 MB Flash、自定义分区表、USB Serial/JTAG console 与 LVGL 默认配置；`sdkconfig` 不提交。

界面中文使用生成的 SimHei 子集 `main/app_font_cjk_16.c`。修改任何屏幕文案后，必须重新生成字库并检查字形覆盖：

```sh
python tools/build_ui_font.py --font C:/Windows/Fonts/simhei.ttf --no-compress
python tools/check_font_coverage.py
```

烧录前运行仓库校验：

```sh
python tools/check_repo.py
python tools/verify_firmware.py build
```

## 文档索引

| 文档 | 内容 |
| --- | --- |
| [环境准备](/docs/development/engineering/environment-setup.zh_CN.md) | ESP-IDF 与工具链安装 |
| [构建与测试](/docs/development/engineering/build-and-test.zh_CN.md) | 编译、主机测试与固件验证 |
| [固件布局](/docs/development/engineering/firmware-layout.zh_CN.md) | 分区表与合并镜像烧录说明 |
| [中文字体](/docs/development/engineering/lvgl-chinese-fonts.zh_CN.md) | 字形覆盖与中文缺字排查 |
| [硬件开发指南](/docs/hardware-design/AI_HARDWARE_DEVELOPMENT_GUIDE.zh_CN.md) | 板卡事实、接口边界与验收 |
| [更新记录](/docs/CHANGELOG.zh_CN.md) | 版本历史 |

以上工程与硬件文档用于底层平台参考；其中面向模板示例应用的内容不属于本控制台功能范围，应用行为以本页和 `main/` 源码为准。

---

[MIT 许可证](/LICENSE)
