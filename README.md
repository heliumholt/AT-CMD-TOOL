# AT-CMD-TOOL

> ESP32-S3 固件（CMake 工程名 `atm`）：在 `cc` 参考工程的显示子系统（ILI9341V + FT6336 + LVGL）之上，叠加一条 UART1 AT 通道，通过屏幕按钮向 **AIR780E** 4G Cat.1 模组发送 AT 指令，并把模组的响应实时回显到屏幕日志。

硬件与 `cc` 完全一致（ESP32-S3 / 16MB Flash / OCT PSRAM / ILI9341V LCD / FT6336 触摸），仅新增 UART1 连接 AIR780E。

---

## 功能特性

- **横屏 320×240** 显示，触摸校准沿用 `cc`。
- 屏幕底部四个按钮（布局/配色与 `cc` 工程一致），**1 秒防抖**（每秒最多触发一次）：

  | 按钮 | 颜色 | 动作 |
  |---|---|---|
  | **Check**  | 蓝   | UART1 发送 `AT+COPS?\r\n`（查询当前运营商） |
  | **Set**    | 绿   | UART1 发送 `AT+COPS=1,2,"45204",7\r\n`（手动选网 China Telecom） |
  | **Time**   | 红   | UART1 发送 `AT+CCLK?\r\n`（查询网络时钟） |
  | **Reboot** | 黄   | GPIO3 拉高 1 秒后自动回低（上电默认低，`esp_timer` 单次定时实现，不阻塞 UI） |

- 屏幕上方为**滚动日志列表**，按时间先后显示 `[TX]`/`[RX]` 消息（深蓝 / 深绿着色，保留最近 10 条，自动滚动到最新）。
- AT 响应**自动成帧**：UART RX 任务累积字节，遇到 `OK` / `ERROR` 或静默 300ms 即作为一条完整响应推送到 UI 队列。

---

## 硬件连接

| 外设 | 引脚 |
|---|---|
| **ILI9341V LCD**（SPI2，40MHz） | CS=GPIO10 SCK=GPIO12 MOSI=GPIO11 MISO=GPIO13 DC=GPIO7 RST=GPIO4 BL=GPIO21 |
| **FT6336 触摸**（I2C0，400kHz，地址 0x38） | SDA=GPIO40 SCL=GPIO41 INT=GPIO39 RST=GPIO42 |
| **AIR780E**（UART1，115200 8N1） | TX=GPIO47 RX=GPIO48 GND 共地 |
| **GPIO3 脉冲输出**（按钮 D） | GPIO3（上电低，按下高 1s） |

> ⚠️ **AIR780E 供电**：模组发射时峰值电流可达 2A，须由独立电源（如 3.8–4.2V 锂电池或降压器）供电，并与 ESP32-S3 **共地**，不可直接挂在 ESP32-S3 的 3.3V LDO 上。

> ⚠️ **GPIO3 是 strapping 引脚**（MTDI）：上电瞬间必须为低电平才能正常启动。本工程已将 GPIO3 初始化为输出且空闲低电平，仅在按下按钮 D 时短暂拉高 1 秒，不影响上电。

---

## 目录结构

```
AT-CMD-TOOL/
├── CMakeLists.txt              # 顶层工程（project atm，自定义分区表）
├── partitions.csv              # 16MB Flash 分区：nvs / phy / factory(1MB)
├── sdkconfig.defaults          # 默认配置（PSRAM OCT、16MB QIO、LVGL BASIC 主题等）
├── .gitignore
├── main/
│   ├── CMakeLists.txt
│   └── app_main.c              # 极简入口：仅调用 display_manager_init()
└── components/
    └── display/
        ├── CMakeLists.txt
        ├── idf_component.yml   # 组件依赖（esp_lvgl_port / lvgl / esp_lcd_ili9341）
        ├── at_uart.{c,h}       # UART1 AT 通道 + RX 成帧 + UI 消息队列
        ├── display_manager.{c,h} # 显示总控：初始化各驱动、构建 UI、消息循环
        ├── lcd_driver.{c,h}    # ILI9341V SPI 驱动 + 厂商初始化序列 + LEDC 背光
        └── touch_driver.{c,h}  # FT6336 I2C 触摸驱动
```

---

## 依赖

- **ESP-IDF v6.0.x**
- 组件依赖（首次构建时由 IDF Component Manager 自动拉取到 `managed_components/`）：

  | 组件 | 版本 |
  |---|---|
  | `espressif/esp_lvgl_port` | ^2.0.0 |
  | `lvgl/lvgl` | ^8.3.0 |
  | `espressif/esp_lcd_ili9341` | ^2.0.0 |

---

## 构建与烧录

需要 ESP-IDF v6.0.x 环境。

```bash
# 设置 ESP-IDF 环境（Windows PowerShell 示例，路径以本机安装为准）
. C:\Espressif\tools\Microsoft.v6.0.2.PowerShell_profile.ps1

idf.py set-target esp32s3
idf.py build
idf.py -p COMx flash monitor     # COMx 替换为实际串口
```

> `managed_components/` 不纳入版本控制（见 `.gitignore`），构建时自动恢复。

---

## 工作原理

### 任务划分

| 任务 | 核心 | 优先级 | 栈 | 职责 |
|---|---|---|---|---|
| `display` | 0 | 3 | 16KB | 初始化 LCD/触摸/LVGL/UART，构建 UI，循环消费 UI 消息队列 |
| `at_rx` | 0 | 2 | 4KB | UART1 RX：累积字节 → 成帧 → 推送 `MSG_RX` 到队列 |
| LVGL task（`esp_lvgl_port`） | — | — | 12KB | LVGL 定时器/刷新/触摸轮询 |

### 数据流

```
按钮点击 ──(LVGL task)──> at_uart_send() ──UART TX──> AIR780E
                              │
                              └──> MSG_TX ─> 消息队列 ─┐
                                                       │
AIR780E ──UART RX──> at_rx 任务 ──成帧──> MSG_RX ─> 消息队列 ─┴─> display 任务 ─> 日志列表
```

所有 `lv_*` 调用都在持有 `lvgl_port_lock()` 的情况下进行；UART 层只与队列交互，绝不直接触碰 LVGL。

---

## 自测（无 AIR780E 时）

将 **GPIO47（TX）短接到 GPIO48（RX）** 做回环：点击 Check / Set / Time，发出的 AT 命令字节会被当作 RX 收回并显示在日志中，可验证 UART 收发与成帧链路。按钮 D 的 GPIO3 脉冲可用万用表 / 示波器 / LED 观测。

---

## 备注

- LCD 采用 BOE 3.2" IPS 屏的**厂商初始化序列**（覆盖 `esp_lcd_ili9341` 默认值），并开启显示反转（`0x21`）与 RGB565（`0x55`）；MADCTL（`0x36`）交由 `esp_lvgl_port` 的 `swap_xy` 管理。
- LVGL 使用 **BASIC 主题**（纯色，无渐变），避免 RGB565 下默认主题渐变导致的垂直条纹伪影；`CONFIG_LV_COLOR_16_SWAP=y` 适配 SPI 总线大端序。
