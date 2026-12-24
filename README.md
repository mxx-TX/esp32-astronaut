# ESP-VoCat: 太空人智能语音助手

ESP-VoCat 是一个基于 ESP32-S3 的端侧智能语音助手参考设计。集成 1.32 寸圆形触摸彩屏、WiFi/BLE 连接和低功耗电源管理，适用于智能家居中控、桌面助手等场景。

---

## 特性

- **ESP32-S3** 双核 LX7 @240MHz
- **1.85 寸 360x360 圆形 LCD** (ST77916 QSPI 40MHz)
- **电容触摸** (CST816S I2C)
- **双麦克风 + 扬声器** (ES7210 ADC + ES8311 DAC, I2S 48KHz)
- **WiFi 2.4GHz + BLE 5.0**
- **三级电源管理**: 活跃(150mA) -> 浅睡(3mA) -> 深睡(10uA)
- **端侧语音管线**: 唤醒词检测 + ASR + LLM + TTS

---

## 硬件规格


| 项目    | 参数                                     |
| ----- | -------------------------------------- |
| SoC   | ESP32-S3, Xtensa LX7 dual-core @240MHz |
| PSRAM | 16MB Octal SPI PSRAM (OPI)             |
| Flash | 32MB Octal SPI                         |
| 屏幕    | 1.85 寸圆形, 360x360, ST77916 QSPI        |
| 触摸    | CST816S, I2C 100KHz                    |
| 音频输入  | 2x PDM Mic -> ES7210 ADC               |
| 音频输出  | NS4158 功放 -> ES8311 DAC                |
| 无线    | 2.4GHz WiFi + BLE 5.0, PCB 天线          |
| 指示灯   | GPIO43 状态 LED                          |
| 存储    | MicroSD (SDMMC 1-bit)                  |
| 供电    | USB-C 5V, 内置锂电充电                       |
| 功耗    | 活跃 150mA, 空闲 80mA, 浅睡 3mA, 深睡 10uA     |




### 引脚分配


| 功能       | 引脚                                                                    | 说明                 |
| -------- | --------------------------------------------------------------------- | ------------------ |
| LCD QSPI | CS=14, DC=45, RST=3, BL=44, MOSI=46, MISO=13, SCLK=18, QWP=11, QHD=12 | ST77916 @40MHz     |
| LCD 电源使能 | GPIO9                                                                 | 高电平开启              |
| 触摸 I2C   | SDA=2, SCL=1, INT=10                                                  | CST816S, 地址 0x15   |
| 音频 I2S   | MCLK=42, BCLK=40, WS=39, DOUT=41, DIN=15                              | 48KHz 采样           |
| 音频 I2C   | 同触摸总线                                                                 | DAC 0x18, ADC 0x40 |
| 功放使能     | GPIO4                                                                 | PA_EN              |
| 状态 LED   | GPIO43                                                                | 高电平点亮              |
| SD 卡     | CLK=16, CMD=38, D0=17                                                 | SDMMC 1-bit        |


---



## 软件架构



### 四层设计

工程只有一个运行时组件 `main`，代码按职责分区：

- **main.c**：只调用 `app_run()`。
- **app/**：启动编排、设备状态机、音频会话、休眠恢复和界面协议；不包含 LVGL。
- **srv/**：事件、网络与配网、HTTP、OTA、存储、时间、电源和音频服务。
- **ui/**：LVGL 显示与触摸适配、界面任务和状态灯；SquareLine 生成文件位于 `ui/generated/`。
- **bsp/**：唯一硬件目录。`board.h` 集中保存板级参数，LCD、触摸、音频和 SD 卡模块直接管理自己的句柄。

依赖方向为 `main → app → srv/ui → bsp → ESP-IDF`。界面只把用户操作交给应用，不直接启动网络、存储或 OTA；耗时操作由各模块的任务执行。板卡引脚或频率发生变化时，只修改 `main/bsp/board.h`。

### 命名规范

- `bsp_*`：硬件公共接口，例如 `bsp_lcd_init()`、`bsp_audio_write()`。
- `srv_*`：平台服务接口，例如 `srv_wifi_connect()`、`srv_event_post()`。
- `app_*`：设备行为，例如 `app_state_machine_post_event()`。
- `ui_*`：显示和交互接口；SquareLine 自动生成的文件保留生成器命名。
- `BSP_*`：板级宏，例如 `BSP_BOARD_LCD_RST_GPIO`。
- 文件内的 `static` 函数不强制添加公共前缀。

### 官方组件与语音链路

工程保留本板 V1.0 的板级适配，不直接套用已跟随新版硬件调整的 `espressif/esp_vocat` BSP。器件和协议实现来自 Espressif 官方组件，版本由 `main/idf_component.yml` 和 `dependencies.lock` 锁定：

- `espressif/esp_codec_dev`：ES8311 扬声器与 ES7210 双麦克风。
- `espressif/esp-sr`：双麦 AFE、AEC、VAD 和 `wn9_nihaoxiaozhi_tts` WakeNet 模型。
- `espressif/esp_audio_codec`：16kHz 单声道 Opus，60ms 帧。
- `espressif/esp_websocket_client`：小智兼容 WebSocket JSON 与二进制音频通道。
- `espressif/network_provisioning`：官方 BLE 配网（默认，Security 0，与门铃工程一致）或 SoftAP + HTTP 配网，均通过官方配网 App 完成。
- `espressif/led_indicator`：状态灯闪烁模式。

语音任务从 ES7210 采集双路麦克风并送入 AFE，检测“你好小智”后打开 WebSocket、发送 Opus 音频并播放服务端返回的 Opus 语音。播放数据同时进入 AEC 参考缓冲。配网传输由 `network_provisioning` 官方 scheme 实现：默认复用门铃工程的 BLE 方案（`PROV_xxxxxx`、自定义 GATT UUID、Security 0），并把 `{"ver":"v1","name":"PROV_xxxxxx","transport":"ble"}` 生成二维码显示在 LCD 上。在 `idf.py menuconfig` 的 `ESP-VoCat voice assistant -> Provisioning transport` 中可以切换为 `network_prov_scheme_softap`。

AI 服务使用小智兼容协议：首次联网后，`srv/ai/activation.c` 向 `CONFIG_SRV_AI_OTA_URL`（默认 `https://api.tenclass.net/xiaozhi/ota/`）提交真实 STA MAC、持久化 UUID 和板卡信息；如果控制台返回 `activation.code`，屏幕持续显示“小智激活码”，用户在小智控制台输入后，设备重新请求获得 `websocket.url` 与 `token` 并写入 NVS。该流程只读取激活/连接配置，完全忽略服务端下发的固件升级。手动配置的 `CONFIG_SRV_AI_DEFAULT_WS_URL/TOKEN` 或 NVS `ai_ws_url/ai_token` 优先于 OTA 激活。

WebSocket 会话发送 `Protocol-Version: 1`、真实 `Device-Id`/`Client-Id` 与 Bearer Token。握手阶段校验 `hello`、保存 `session_id`，支持 16 kHz/24 kHz 下行 Opus 并重采样到扬声器 16 kHz；上行 PCM 和下行播放均有固定队列，避免阻塞 AFE；唤醒播报中的设备会发送 `abort` 并复用连接开始新一轮监听，监听 30 秒无语音会自动停止并释放电源忙碌锁。当前实现只覆盖默认 v1 原始 Opus 帧，不实现 MCP、Glyph Push、旧 IoT 或二进制协议 v2/v3。

开发阶段的小智服务地址可通过 `idf.py menuconfig` 的 `ESP-VoCat voice assistant` 页面临时填写，或调用 `srv_ai_set_endpoint()` 保存到 NVS。生产连接必须使用 `wss://`，证书由 ESP-IDF 证书包验证；`sdkconfig` 中不要保存需要提交的生产密钥。

ESP-SR 模型单独放在 8MB `model` 分区，两个 OTA 应用区各 8MB，文件区 4MB。ESP-IDF 自动电源管理、tickless idle 和 WiFi 省电已启用；音频会话与 OTA 通过 `srv_power_busy_*` 持有“不允许浅睡”锁。

本板使用 `ESP32-S3-WROOM-2-N32R16V`，32MB Flash 为 Octal SPI。`sdkconfig.defaults` 显式启用 `CONFIG_ESPTOOLPY_OCT_FLASH=y`，因此 ESP-IDF 会自动启用 `CONFIG_BOOTLOADER_CACHE_32BIT_ADDR_OCTAL_FLASH=y`，允许访问 16MB 以上地址的 `ota_1` 和 `storage` 分区，并支持 OTA 升级后从 `ota_1` 启动。`ota_data` 放在 0x1a000 的系统分区区域，首次烧录的 bootloader、分区表、`ota_data`、模型和 `ota_0` 全部位于 16MB 以内。不要再用 DIO 或 Flash 自动识别来替代这项配置。

本地语音唤醒只在 ACTIVE/IDLE 阶段运行；进入浅睡后暂停 AFE 采集以允许芯片省电，由触摸唤醒恢复，进入 ACTIVE 后重新开始监听唤醒词。

ESP-SR AFE 使用 `AFE_MEMORY_ALLOC_MORE_PSRAM`。UI 任务、音频 feed/fetch 任务栈、AEC 播放参考缓冲、AFE 输入帧和普通业务对象优先放在 PSRAM；`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=0` 表示普通 `malloc()` 优先尝试 PSRAM，失败时仍会回退内部 RAM，而 FreeRTOS 对象、DMA、I2S 和 BLE 控制器继续使用明确指定的内部 RAM。显示缓冲缩短到 12 行，Wi-Fi 静态收发缓冲数量也调低，为 BLE Controller 的 `MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA` 申请留出连续空间。音频采集和 AFE `fetch` 由独立任务执行，避免单任务阻塞导致 `AFE(FEED)` 环形缓冲溢出。

这次改造改变了分区布局。首次升级应执行一次 `idf.py erase-flash`，再烧录 `idf.py flash`，以清除旧偏移上的 NVS 和文件系统；这也会清除旧 Wi-Fi 凭据，需要在官方配网 App 中重新配网。

相关官方示例与组件：

- [esp_codec_dev](https://components.espressif.com/components/espressif/esp_codec_dev)
- [esp-sr](https://components.espressif.com/components/espressif/esp-sr)
- [esp_audio_codec](https://components.espressif.com/components/espressif/esp_audio_codec)
- [network_provisioning 示例](https://components.espressif.com/components/espressif/network_provisioning)
- [esp_websocket_client](https://components.espressif.com/components/espressif/esp_websocket_client)
- [ESP-IDF 低功耗管理示例](https://github.com/espressif/esp-idf/tree/v6.0.2/examples/lowpower/power_management)
- [ESP-IDF WiFi 省电示例](https://github.com/espressif/esp-idf/tree/v6.0.2/examples/wifi/power_save)



### 电源管理

三级降级状态机。触摸检测通过 GPIO10 电平轮询 (10ms 间隔)，不进 GPIO 中断，不与 LVGL I2C 触摸读取冲突。

1. **PM_ACTIVE**: 背光 100%, WiFi 在线, ~150mA
2. **PM_IDLE**: 背光 5%, CPU 降频, ~80mA (30 秒无操作进入)
3. **PM_LIGHT_SLEEP**: 背光关, CPU 暂停, ~3mA (60s 无操作进入)
4. **PM_DEEP_SLEEP**: CPU 掉电, ~10uA (30min 无操作或 API 调用进入)

深睡唤醒流程: 触摸 GPIO10 -> CPU 冷启动 -> app_main() -> RTC 数据校验 -> IDLE 就绪。深睡数据通过 RTC_SLOW_MEM 保存，包含 magic 校验、唤醒次数和 CRC32 校验和。

---



## 交互方式

### WiFi 配网

首次开机或无保存凭据时自动进入配网:

默认使用与门铃工程一致的 BLE 方案：

1. 设备启动 BLE 广播，服务名 `PROV_xxxxxx`
2. LCD 显示配网二维码，控制台同时打印 JSON payload
3. 打开 ESP BLE Provisioning App，关闭安全通信（代码使用 Security 0）
4. 扫描屏幕二维码，选择路由器 Wi-Fi 并输入密码
5. 设备把凭据保存到 NVS，连接成功后自动切到 Wi-Fi STA

如果要改用自建热点方式，执行 `idf.py menuconfig`，进入 `ESP-VoCat voice assistant -> Provisioning transport` 选择 `SoftAP hotspot + HTTP provisioning`。同一个固件一次只能启用一种配网传输，这是 `network_provisioning` manager 的限制。



### 触摸交互

- 轻触: 唤醒设备或确认
- 滑动: 切换功能页面
- 长按 (预留): 进入配网模式



### 语音交互

1. 唤醒词“你好小智”触发 (`wn9_nihaoxiaozhi_tts`)
2. LED 亮起，进入聆听状态
3. ASR 将语音转为文字
4. LLM 生成回复
5. TTS 播报回复

---



## 快速开始



### 环境


| 工具                | 版本                          |
| ----------------- | --------------------------- |
| ESP-IDF           | 6.0.2                       |
| LVGL              | 9.3                         |
| SquareLine Studio | 1.4+                        |
| 编译器               | xtensa-esp-elf (esp-15.2.0) |




### 构建

仓库已提交 `sdkconfig` 和 `sdkconfig.defaults`，首次拿到工程直接构建即可：

```powershell
idf.py -B build build
idf.py -p COMx flash monitor
```

`sdkconfig` 是当前生效配置，`sdkconfig.defaults` 是重新生成配置时使用的模板，`sdkconfig.old` 只是上一次配置的自动备份。只有当工程没有 `sdkconfig` 或确实要换芯片目标时才需要执行 `idf.py set-target esp32s3`；本工程已锁定 ESP32-S3，不要反复执行 `set-target`。



