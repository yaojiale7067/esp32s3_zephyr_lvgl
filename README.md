# ESP32-S3 面板 —— Zephyr 移植工程

原工程（Arduino + PlatformIO + LVGL 8.3.11）完整保留在 `legacy/`，本工程是它的
Zephyr 3.7 移植版本，界面与交互按原工程 1:1 复刻。

- 快速上手（中英对照）：[README.zh-en.md](README.zh-en.md)
- 逐项移植对照（哪一行换成什么、代价在哪）：[PORTING.md](PORTING.md)

---

## 一、硬件

| 项目 | 器件 | 连接 |
|---|---|---|
| MCU | ESP32-S3（N16R8） | — |
| 屏幕 | ILI9341 320×240 | SPI2：SCLK 12 / MOSI 11 / MISO 13 / CS 10 / DC 9 / RST 8 / BL 21 |
| 触摸 | FT6336（电容） | 软件 I2C：SDA 2 / SCL 1 / RST 42，地址 0x38 |
| SD 卡 | SPI 模式 | 共用 SPI2，CS 4 |
| 继电器 | GPIO 输出 | GPIO41 |
| 温湿度 | DHT11 | GPIO7 |
| nRF24L01+ | 2.4 GHz 收 | 软件 SPI：SCK 16 / MISO 17 / MOSI 18 / CSN 15 / CE 14 |

不可用引脚：19/20（USB）、26–32（Flash）、33–37（Octal PSRAM）、43/44（UART）。

---

## 二、移植进度

| 模块 | 原实现 | Zephyr 方案 | 状态 |
|---|---|---|---|
| 显示刷新 | `TFT_eSPI` | 自写 `ili9341_panel.c`（初始化序列逐行抄自 TFT_eSPI） | 完成 |
| 触摸 | `Wire`（硬件 I2C） | `ft6336.c` + `i2c_soft.c`（软件 I2C，硬件 i2c0 必须关闭） | 完成 |
| 界面 | SquareLine + `ui_kit` | 直接编译 `legacy/.../ui_kit.c` 与中文字库 | 完成 |
| 主菜单 | `ui_Screen1.c` | `ui_panel.c`（标题条 40px、行高 35、行宽 306、可滚动） | 完成 |
| 温湿度屏 | `ui_dht11.c` | `screen_dht.c`（逐行照搬几何与字号） | 完成 |
| 文件管理 | `ui_file.c` + `SD.h` | `screen_file.c` + `sd_card.c`（FAT，支持目录进出） | 完成 |
| 继电器 | `ui_relay.c` | `screen_relay.c`（96×48 大开关，三态配色） | 完成 |
| 串口命令 | `process_serial_command()` | `shell_cmds.c`（语法一致：`ls/cat/stat/rm/relay/nrf/dht11/date/reboot`） | 完成 |
| nRF24 嗅探 | `nrf24.cpp`（硬件 SPI） | `nrf24.c`（软件 SPI + 后台采样线程） | 驱动完成，硬件待确认 |
| nRF24 屏 | `ui_nrf.c` | `screen_nrf.c`（统计四列 + 抓包列表/频谱画布） | 完成 |
| CC1101 | `cc1101.cpp` | — | 未移植 |
| WiFi / BLE | `WiFi.h` / `BLEDevice.h` | — | 已移除 |
| RF Monitor | `rf_monitor.cpp`（混杂模式） | Zephyr 无 promiscuous 接口 | 已移除 |
| WS2812 灯带 | RMT | — | 已移除 |

---

## 三、移植中踩到的坑（关键几条）

1. **颜色全错**：LVGL 缓冲是小端 `uint16_t`，SPI 按字节发出去变成高低字节颠倒。
   用 `CONFIG_LV_COLOR_16_SWAP=y` 解决，不是 RGB/BGR 顺序问题。
2. **屏幕全黑**：DC 脚写成 `GPIO_ACTIVE_LOW` 导致整个初始化序列被当成数据；
   另外 BL（GPIO21）必须显式驱动。
3. **CS 必须手动拉**：Zephyr ESP32 SPI 驱动没有 `SPI_HOLD_ON_CS`，
   命令/参数必须处在同一段低电平里，所以 TFT/nRF 都由驱动自己控 CS。
4. **触摸读不到**：软 I2C 引脚必须配成 `GPIO_INPUT | GPIO_OUTPUT | GPIO_OPEN_DRAIN | GPIO_PULL_UP`，
   只配输出时 `gpio_pin_get()` 读的是输出锁存器而不是线上电平。
5. **触摸坐标对不上**：触摸是 240×320 竖屏坐标系，屏幕是 320×240 横屏，
   需要先交换 x/y 再反向（`swap-xy` / `invert-y`），参数在 devicetree 里。
6. **SD 挂不上**：PC 格式化的卡 LBA0 是 MBR，FAT 引导扇区在分区起点（本卡 LBA16）。
   Zephyr 的 elm FAT 默认不读 MBR，用 `src/app_fatfs_config.h` 打开 `FF_MULTI_PARTITION`。
7. **SD 初始化报 EIO**：`spi-max-frequency` 必须降到 4 MHz，高频在杜邦线上首帧就失败。
8. **帧率极低**：TFT 的 SPI 曾在排查期降到 10 MHz，一帧 150 KB 要 120 ms；
   恢复 40 MHz 后约 30 ms/帧。
9. **点 nRF24 的 Scan 卡住界面**：硬件初始化不能放在 LVGL 线程里，
   改成按钮置标志、后台线程执行，软件 SPI 总线加 `k_mutex`。

---

## 四、构建与烧录

```powershell
cd D:\PlatformIO\Projects\esp32s3_zephyr_panel
.\scripts\zbuild.cmd            # 编译
.\scripts\zbuild.cmd pristine   # 全量重编
.\scripts\zflash.cmd COM5       # 烧录
.\scripts\zlog.cmd COM5 6       # 抓 6 秒日志
```

依赖：Zephyr 工作区 `D:\zephyr-ws`、Zephyr SDK 0.16.8、`west`。
环境变量 `ZEPHYR_BASE`、`ZEPHYR_SDK_INSTALL_DIR`、`ZEPHYR_TOOLCHAIN_VARIANT=zephyr`、
`PATHEXT` 含 `.PY`（`west flash` 找 `esptool.py` 需要）。

---

## 五、目录

```text
boards/esp32s3_devkitm.overlay   devicetree 覆盖
dts/bindings/                    custom,ili9341-panel / custom,ft6336 / custom,nrf24 …
src/main.c                       入口 + LVGL 主循环
src/ili9341_panel.c              显示驱动
src/ft6336.c  src/i2c_soft.c     触摸驱动
src/ui_panel.c                   主菜单
src/screen_dht.c                 温湿度屏      ← ui_dht11.c
src/screen_file.c                文件管理屏    ← ui_file.c
src/screen_relay.c               继电器屏      ← ui_relay.c
src/screen_nrf.c                 nRF24 屏      ← ui_nrf.c
src/dht11.c  src/nrf24.c         器件驱动
src/sd_card.c                    SD 挂载与文件操作
src/shell_cmds.c                 串口命令
legacy/                          原始 Arduino 工程（未改动）
```
