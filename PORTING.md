# 从 Arduino 移植到 Zephyr —— 逐项对照

原工程（`legacy/`）用的是 **Arduino-ESP32 2.0.14 + PlatformIO**，里面几乎所有硬件访问都直接调 Arduino API（`SPI.h`、`Wire.h`、`WiFi.h`、`BLEDevice.h`、`rmt.h`、`SD.h`、`TFT_eSPI`）。Zephyr 没有这些 API，每一处都要换成 Zephyr 自己的设备模型。下面逐项列清楚：换什么、能不能换、代价在哪。

## 一、已经落地的

| 模块 | 原实现 | Zephyr 方案 | 状态 |
|---|---|---|---|
| 显示 ILI9341 | `TFT_eSPI` 自己写 flush，PSRAM 双缓冲 | `display_ili9xxx` 驱动 + `CONFIG_ILI9XXX`，设备树描述 | 已写进 overlay/prj.conf |
| LVGL | 手工 `lv_disp_drv` + 双缓冲 | Zephyr LVGL 模块（`CONFIG_LVGL`）+ `display_write` 后端 | 已配 |
| 触摸 FT6336 | `lib/FT6336-arduino` 轮询 | 自写 I2C 驱动 → `input` 子系统 → `zephyr,lvgl-pointer-input` | `src/ft6336.c`，待上板 |
| 中文 fallback 字体 | `ui_font_cjk12.c` | 同一个文件，CMake 直接编译进 app | 已在 CMakeLists |
| 界面骨架 | `ui_kit` + 9 个屏幕 | 先复刻主菜单（`src/ui_panel.c`），其余按下面清单搬 | 1/10 |

## 二、能直接换，代码量中等

| 模块 | 原实现 | Zephyr 方案 | 要点 |
|---|---|---|---|
| SD 卡 | `SD.h`（SPI 模式 + FAT） | `CONFIG_SDHC_SPI` + `CONFIG_FAT_FILESYSTEM` + `CONFIG_FILE_SYSTEM`，挂在同一条 `spi2` 上，`sdhc@1` 节点 | 挂载点 `/SD:`；原来的 `SD_FILE`/`FILE_APPEND` 换成 POSIX `open/write` |
| 继电器 | `digitalWrite` | `gpio` API + `gpio_dt_spec` | 一个 `gpio_pin_set_dt` 就够 |
| WS2812 | `driver/rmt.h` 手搓时序 | `led_strip` 驱动（ESP32 RMT 后端，`CONFIG_LED_STRIP`） | DT 节点 `worldsemi,ws2812-rpi` 或 ESP32 的 `esp,led-strip`；色相/亮度逻辑可原样搬 |
| DHT11 | 自写位时序 + `noInterrupts` | `gpio` + `k_busy_wait()`，用 `irq_lock()` 包住 5ms 窗口 | 逻辑直接搬，`micros()` → `k_cycle_get_32()`；**建议改用 `sensor` 自定义驱动**，或接 DHT20 走 I2C 更省事 |
| 片内温度 | `temperatureRead()` | `sensor` API + `esp32_temp` | 几行代码 |
| nRF24L01+ | 自写 SPI + 任务 | `spi_dt_spec` + `k_thread` | 寄存器表、RPD 采样、跳频逻辑原样搬；注意 `SPI2` 已被 TFT 占，需另开 `spi3` 或用同一总线加互斥 |
| CC1101 | 同上 | 同上 | 与 nRF 共用总线时要 `k_mutex` 串行化（当前 Arduino 版是"一次只跑一个"） |
| 串口 CLI | `Serial` + 自定义命令分发 | `uart` 中断 + 环形缓冲 + 工作队列 | 命令表可以整段复制 |
| 定时器 | `lv_timer` | 继续用 LVGL 的 `lv_timer`（LVGL 自带） | 不变 |

## 三、需要重写，或者 Zephyr 目前做不了

### 3.1 BLE UART（NUS）

Arduino 的 `BLEDevice` 是 Bluedroid 封装。Zephyr 要写完整的 GATT 服务：`BT_GATT_SERVICE_DEFINE` + NUS 的 RX/TX 特征 + 通知。**能做，但要重写约 200 行**，且 Zephyr 的 BLE 和 WiFi 共存策略与 Arduino 完全不同（原工程的 `g_wifiInitDone` 那套内存排序 hack 直接作废，Zephyr 有自己的 `CONFIG_BT_ESP32` 资源分配）。

### 3.2 WiFi

| 功能 | 可行性 |
|---|---|
| STA 连接、DHCP、NTP | ✅ `CONFIG_WIFI_ESP32` + `net_mgmt`，成熟可用 |
| 扫描周围 AP | ✅ `net_mgmt(NET_REQUEST_WIFI_SCAN)`，替代 `WiFi.scanNetworks()` |
| 信道占用分析（`ui_wscan`） | ✅ 用扫描结果的 RSSI 分箱，逻辑照搬 |
| **RF Monitor（混杂模式抓管理帧）** | ❌ **Zephyr 不暴露 promiscuous 模式**。ESP-IDF 的 `esp_wifi_set_promiscuous` 在 Zephyr 的 WiFi 驱动里没有对应接口 |

RF Monitor 是原工程里最有价值的功能之一（deauth 溯源、克隆 SSID 检测）。Zephyr 下只有两条路：
1. 自己 patch Zephyr 的 `esp32_wifi` 驱动，把 promiscuous 回调接出来（要改 Zephyr 源码，工作量大且跟上游绑定）
2. 该功能留在 Arduino 版，Zephyr 版放弃

**这一条需要你决定。**

### 3.3 其它差异

- **显示撕裂策略**：Arduino 版靠"整帧合并 + 35Hz 定频推送"压接缝。Zephyr 的 LVGL 后端是 `display_write` 逐块刷，双缓冲（`CONFIG_LV_Z_DOUBLE_VDB`）能避免撕裂，但刷新节奏由 `lv_task_handler` 决定，原来的 `DISP_FRAME_DIV` 那套参数要重新标定。
- **内存**：Arduino 版把 LVGL 128KB 池手动丢进 PSRAM（`LV_MEM_POOL_ALLOC`）。Zephyr 里 LVGL 的内存池由 `CONFIG_LV_Z_MEM_POOL_SIZE` 静态分配（默认在内部 RAM），要放 PSRAM 需要自定义 `lv_mem` 或者用 `k_malloc` + 自建 allocator。
- **启动顺序**：Arduino 版靠 `g_wifiInitDone` 手工保证 WiFi 先于 BLE 初始化。Zephyr 用 `SYS_INIT` 优先级 + `DEVICE_DT_INST_DEFINE` 的 init level，天然有序，那套 hack 可以删掉。

## 四、构建环境（当前机器缺）

这台机器上**没有** Zephyr：

```
west                : 未安装
zephyrproject       : 不存在
xtensa-espressif_esp32s3_zephyr-elf-gcc : 未安装
```

要构建需要：

```bash
pip install west
west init -l . && west update        # 拉 zephyr + 模块，约 1~2 GB
west sdk install -t xtensa-espressif_esp32s3_zephyr-elf   # 工具链，约 300 MB
```

以当前网络（GitHub 实测 ~15 KB/s，之前下 25 MB 花了半小时）估算，**拉完这些要十几小时**。所以这份 Zephyr 骨架是**按 3.7 LTS 的 API 写的、没有编译验证过**——第一次 `west build` 大概率要修几处（设备树 pinctrl 名字、`input_report_*` 的参数签名随版本有变）。

## 五、建议的推进顺序

1. **先跑通"能亮、能摸"**：`west build` 通过 → 屏幕出主菜单 → 触摸能点。这一步解决了 80% 的风险（显示时序、VDB 缓冲、触摸坐标方向）。
2. **SD + 文件管理**：唯一的大件是把 `SD.h` 的 API 换成 POSIX，界面层几乎不用改。
3. **传感器 + 执行器**：DHT11（建议改 DHT20/I2C）、继电器、WS2812，都是几十行。
4. **串口 CLI**：把命令分发整体搬过去，这是后续所有调试的基础设施。
5. **无线**：nRF24 / CC1101（自写 SPI 驱动，逻辑可搬）→ WiFi 扫描 → BLE。
6. **RF Monitor**：等第 3.2 节的决定。

## 六、回退

`legacy/` 是完整的原工程（含 `platformio.ini`、改过的 `lv_conf.h`、`lib/TFT_eSPI`、`lib/FT6336-arduino`）。任何时候：

```bash
cd legacy && pio run -t upload --upload-port COM5
```

就能回到 Arduino 版本，功能一个不少。
