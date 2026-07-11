# ATM — ESP32S3 + ILI9341V + AIR780E AT 控制器

ESP32S3 固件：从 `cc` 参考工程中**仅提取 display 显示功能**，叠加一条 UART1 AT 通道，用于与 AIR780E 4G 模块交互。

硬件与 `cc` 完全一致（ESP32-S3 / 16MB Flash / OCT PSRAM / ILI9341V LCD / FT6336 触摸），仅新增 UART1（GPIO47 TX / GPIO48 RX，115200 8N1）连接 AIR780E。

## 功能

- 横屏 320×240 显示，触摸校准沿用 cc。
- 屏幕底部四个按钮（布局/配色与 cc 工程一致）：
  - **A**（蓝）→ UART1 发送 `AT+COPS?\r\n`
  - **B**（绿）→ UART1 发送 `AT+COPS=1,2,"45204",7\r\n`
  - **C**（红）→ UART1 发送 `ATI\r\n`
  - **D**（黄）→ GPIO3 拉高 1 秒后自动回低（上电默认低电平，用 esp_timer 实现，不阻塞 UI）
- 按钮防抖：1 秒内只能触发一次。
- 屏幕上方为**滚动日志列表**，按时间先后显示 `[TX]`/`[RX]` 消息（保留最近 10 条）。

## 构建

需要 ESP-IDF v6.0.x。

```bash
# 设置环境（Windows PowerShell，本机用安装器生成的 profile 脚本）
. C:\Espressif\tools\Microsoft.v6.0.2.PowerShell_profile.ps1

idf.py set-target esp32s3
idf.py build
idf.py -p COMx flash monitor
```

`managed_components` 会自动拉取 `esp_lvgl_port`、`lvgl`、`esp_lcd_ili9341`。

## 硬件连接

| 外设 | 引脚 |
|---|---|
| ILI9341V LCD (SPI2) | CS=10 SCK=12 MOSI=11 MISO=13 DC=7 RST=4 BL=21 |
| FT6336 触摸 (I2C0) | SDA=40 SCL=41 INT=39 RST=42 |
| AIR780E (UART1) | TX=47 RX=48 GND 共地 |
| GPIO3 脉冲输出（按钮D） | GPIO3（上电低，按下高 1s） |

## 目录结构

```
atm/
├── CMakeLists.txt
├── partitions.csv
├── sdkconfig.defaults
├── components/display/   # lcd_driver / touch_driver / at_uart / display_manager
└── main/app_main.c       # 极简入口
```

## 自测（无 AIR780E 时）

将 GPIO47 短接到 GPIO48 做回环：点 A/B/C，发出的 AT 命令字节会被当作 RX 收回并显示，可验证 UART 收发链路。按钮 D 的 GPIO3 脉冲可用万用表/示波器/LED 观测。
