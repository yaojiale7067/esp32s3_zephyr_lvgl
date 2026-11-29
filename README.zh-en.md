# ESP32-S3 Panel (Zephyr + LVGL)

ESP32-S3 面板固件：ILI9341 320×240 屏幕 + FT6336 触摸，运行在 Zephyr 3.7 上，
界面直接复用原 Arduino 工程的 `ui_kit` 视觉规范。

ESP32-S3 panel firmware: ILI9341 320×240 display + FT6336 touch, running on
Zephyr 3.7. The UI reuses the original Arduino project's `ui_kit` design system
so both builds look identical.

---

## 当前状态 / Status

| 功能 / Feature | 状态 / Status |
|---|---|
| 显示屏 ILI9341 (SPI2, 40 MHz) | 完成 / done |
| 触摸 FT6336 (软件 I2C) | 完成 / done |
| 主菜单 + 页面切换 | 完成 / done |
| 温湿度 DHT11 (GPIO7) | 完成 / done |
| 文件管理 (SD, FAT32, SPI) | 完成 / done |
| 继电器 (GPIO41) | 完成 / done |
| nRF24 嗅探驱动 + 屏 | 完成，硬件未识别 / done, module not detected |
| 串口命令 (原工程语法) | 完成 / done |
| CC1101 | 未移植 / not ported |
| WiFi / BLE / RF Monitor / WS2812 | 已移除 / removed |

---

## 编译与烧录 / Build & Flash

需要 Zephyr 工作区（`D:\zephyr-ws`）、Zephyr SDK 0.16.8、west。

```powershell
cd D:\PlatformIO\Projects\esp32s3_zephyr_panel
.\scripts\zbuild.cmd            # 编译 / build
.\scripts\zbuild.cmd pristine   # 全量重编 / clean rebuild
.\scripts\zflash.cmd COM5       # 烧录 / flash
.\scripts\zlog.cmd COM5 6       # 抓 6 秒日志 / capture 6s of log
```

手动等价命令 / manual equivalent:

```powershell
cd D:\zephyr-ws
west build -s D:\PlatformIO\Projects\esp32s3_zephyr_panel `
  -b esp32s3_devkitm/esp32s3/procpu -d build_panel -- `
  -DZEPHYR_TOOLCHAIN_VARIANT=zephyr
west flash -d build_panel --esp-device COM5
```

---

## 串口命令 / Serial commands

115200 8N1，命令语法与 Arduino 版一致。

115200 8N1; command syntax matches the original Arduino build.

```text
dht11 status            读一次温湿度 / read temp + humidity
ls [path]               列 SD 目录 / list SD directory
cat <file>              打印文件 / print file
stat <file>             文件信息 / file info
rm <file>               删除 / delete
relay on|off|status     继电器 / relay
nrf start|sniff [ch]    启动嗅探 / start sniffer
nrf stop|status         停止 / 状态
nrf spectrum            ASCII 频谱 / ASCII spectrum
nrf range <lo> <hi>     扫描窗口 / channel window
nrf dwell <ms>          每信道停留 / dwell per channel
date                    运行时间 / uptime
reboot                  重启 / reboot
```

调试用 / debug helpers: `panel sd | ls | mbr | sdfmt | dht | relay | stats | nrf diag`

---

## 目录结构 / Layout

```text
boards/esp32s3_devkitm.overlay   devicetree 覆盖（屏幕/触摸/继电器/DHT/nRF）
dts/bindings/                    自定义绑定
src/main.c                       入口，LVGL 主循环
src/ili9341_panel.c              显示驱动（初始化序列逐行抄自 TFT_eSPI）
src/ft6336.c + i2c_soft.c        触摸驱动（软件 I2C）
src/ui_panel.c                   主菜单
src/screen_dht.c                 ← ui_dht11.c
src/screen_file.c                ← ui_file.c
src/screen_relay.c               ← ui_relay.c
src/screen_nrf.c                 按 ui_nrf.c 布局
src/dht11.c  src/nrf24.c         器件驱动
src/sd_card.c                    SD 挂载 + 文件操作
src/shell_cmds.c                 串口命令
legacy/                          原始 Arduino 工程（参考实现，未改动）
```

`legacy/lib/lvgl/src/ui_test/ui_kit.c` 与中文字库被直接编译进本工程。

`ui_kit.c` and the CJK font from `legacy/` are compiled into this project as-is.

---

## 已知问题 / Known issues

1. **nRF24 读回全 0**：`panel nrf diag` 显示 `RF_CH write 99 -> read 0`。
   MISO(GPIO17) 上没有数据，硬件接线待确认。
   nRF24 reads all zeros: no data on MISO (GPIO17); wiring to be confirmed.
2. **SD 挂载需要 MBR 支持**：卡是 PC 分区格式，卷从 LBA16 开始，
   已通过 `src/app_fatfs_config.h` 打开 `FF_MULTI_PARTITION`。
3. **LVGL 缓冲只在内部 DRAM**：VDB 25% 时 `dram0_0_seg` 溢出 54 KB，
   目前固定 10%。搬到 PSRAM 需要自定义链接段。
4. **CC1101 未移植**：驱动与屏都还没有，菜单里也没有入口。
