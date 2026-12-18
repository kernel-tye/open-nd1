<div align="center">

# ☢️ OpenND1

**正点原子 ND1 (`ATK-POND1`) 核辐射检测仪 · 全裸机开源固件**  
*100% Clean-Room Bare-Metal Firmware & Unbrickable USB Bootloader for `AT32F403ARGT7`*

[![MCU](https://img.shields.io/badge/MCU-AT32F403ARGT7%20240MHz-00B4D8?style=flat-square&logo=arm)](docs/HARDWARE.md)
[![Bare-Metal](https://img.shields.io/badge/Arch-Zero%20HAL%20%7C%20Zero%20RTOS-2ECC71?style=flat-square)](#)
[![Firmware](https://img.shields.io/badge/Firmware-67%20KB%20%7C%20v3.7-F39C12?style=flat-square)](#)
[![Blackbox](https://img.shields.io/badge/Logger-6MB%20Flash%20%7C%20136.5%20Days-9B59B6?style=flat-square)](#)
[![License](https://img.shields.io/badge/License-MIT-blue?style=flat-square)](LICENSE)

<br>

<img src="assets/hero.jpg" alt="OpenND1 v3.7 running on ALIENTEK ND1" width="780" />

<br>

**零 HAL 库 · 零 RTOS · 纯寄存器手写 ~3,700 行 C/汇编**  
**1.6 秒纯 Type-C 免拆壳升级 · 136.5 天掉电黑匣子 · 免驱 FAT16 U 盘导出 CSV · 2 MHz 关 PLL 超低功耗**

</div>

---

> [!CAUTION]
> **高压安全红线 / High-Voltage Safety Warning**  
> 本设备内部存在 **~380 V 直流高压**（驱动 `J321` 盖格管）。切勿在通电开壳时触碰高压升压区域！  
> 修改高压驱动代码时，**严禁突破以下三条红线**：
> 1. `PB7` (`TMR4_CH2`) 必须锁定 **`9.000 kHz`**，占空比硬上限 **`≤ 75.0%`**（标称 `73.75%` ≈ `380 V`）；
> 2. 禁止任何死循环/异常分支将 `PB7` 悬停在高电平（会导致电感直通短路烧 MOS 管）；
> 3. 进入 Bootloader、Standby 关机、USB U 盘模式前，必须强制将 `PB7` 拉低至 **`0 V`**。

---

## 🔥 为什么刷 OpenND1？（原厂 vs OpenND1）

| 能力维度 | 原厂固件 | **OpenND1 v3.7** |
| :--- | :--- | :--- |
| **底层架构** | 闭源标准库 + 模板 UI | **100% 净室纯寄存器裸机**（零 HAL / 零 RTOS，仅 67 KB） |
| **屏幕观感** | 默认小号点阵字，留白大 | **4 套 2-bit 抗锯齿大字库**（最大 `36×64` + 窄比例小数点），横/竖屏自适应 |
| **固件升级** | 需拆壳接 SWD | **16 KB 防变砖 USB Bootloader**，一根 Type-C 线 **1.6 秒**免拆壳升级 |
| **历史记录** | 断电丢失 / 导出不便 | **6 MB SPI Flash 循环黑匣子**（每 30 秒记录，掉电连存 **136.5 天**） |
| **数据导出** | 无 U 盘导出 | **免驱 16 MB 虚拟 FAT16 U 盘**，插电脑直接拖出 `RAD_LOG.CSV`（含完整年月日） |
| **低功耗续航** | 固定高频亮屏 | **拔线自动息屏 + 关 PLL 降频至 `2 MHz` + 50 ms 节拍**（底功耗 ~7 mA） |
| **安全报警** | 基础报警 | **辐射超标 & `<3.40V` 低电双唤醒全屏闪红框**，`<3.25V` 防过放关机 |
| **极客扩展** | 无 | **量子衰变 64-bit 真随机数** · 赛博大时钟 · 交互式串口菜单 · 网页大屏 · ESP32 网关 |

---

## 🧩 硬件架构框图 (Hardware Block Diagram)

```mermaid
flowchart LR
    subgraph HV["⚡ 380V 高压与盖格计数"]
        BOOST["Boost 电感升压<br/>~380V DC"] --> GM["J321 盖格管<br/>210 CPM/(μSv/h)"]
        GM -->|"负脉冲 PC7"| MCU
    end

    subgraph MCU["🧠 AT32F403ARGT7 (Cortex-M4F)"]
        CORE["Active: 240 MHz PLL<br/>Sleep: 2 MHz HEXT/4"]
        TMR4["TMR4_CH2 (PB7)<br/>9.000 kHz / 73.75%"]
        TMR8["TMR8_CH2 (PC7)<br/>硬件脉冲计数"]
        RTC["LEXT 32.768 kHz<br/>掉电实时时钟"]
    end

    TMR4 -->|"PWM"| BOOST

    MCU <-->|"XMC 8080 8-bit 并口<br/>PB15 背光 PWM"| LCD["🖥️ 2.0&quot; IPS LCD<br/>320×240 横/竖屏"]
    MCU <-->|"SPI3 @ 30 MHz<br/>PB3/4/5/6"| FLASH["💾 8 MB SPI NOR Flash<br/>前 6 MB: 136.5 天黑匣子"]
    MCU <-->|"USBD PA11/PA12<br/>VID 2E3C"| USB["🔌 Type-C USB<br/>CDC 串口 + 16MB FAT16 U盘"]
    MCU <-->|"UART5 (REMAP5)<br/>PB8/PB9 + PC10"| BLE["📡 JieLi BLE 透传<br/>DaHaiVision-ND1 (1 Hz)"]
    BLE -.->|"无线"| ESP["🌐 ESP32 WiFi 网关"]
    MCU <-->|"SW-I2C PB10/PB11"| AHT["🌡️ AHT20 温湿度"]
    BAT["🔋 3.7V 锂电 / 亿纬 50E<br/>PB0 ADC1_IN8"] --> MCU
    KEYS["🎮 5 物理按键<br/>PA0 / PA15 / PC0..2"] --> MCU
    MCU -->|"TMR3 PA6"| BEEP["🔊 蜂鸣器"]
```

---

## 📌 芯片引脚图与完整引脚表 (Pinout Diagram)

### AT32F403ARGT7 (LQFP-64) 核心功能引脚速查

```text
                      ┌───────────────────────────┐
   PC0  (BACK/救砖) ──┤ 8                     48  ├── VDD
   PC1  (DOWN)      ──┤ 9                     47  ├── VSS
   PC2  (OK)        ──┤ 10                    46  ├── PA13 (SWDIO)
   PC3  (LCD D0)    ──┤ 11                    45  ├── PA12 (USB D+)
   PA0  (POWER/WKUP)──┤ 14                    44  ├── PA11 (USB D-)
   PA2..5 (LCD Bus) ──┤ 16..21   AT32F403A    50  ├── PA15 (UP)
   PA6  (BUZZER)    ──┤ 22       (LQFP-64)    51  ├── PC10 (BLE WAKE)
   PC4..5 (LCD Bus) ──┤ 24..25    240 MHz     52..54├ PC11/12/PD2 (LCD)
   PB0  (BAT ADC)   ──┤ 26                    55  ├── PB3  (SPI3 SCK)
   PB2  (PWR HOLD)  ──┤ 28                    56  ├── PB4  (SPI3 MISO)
   PB10 (AHT SCL)   ──┤ 29                    57  ├── PB5  (SPI3 MOSI)
   PB11 (AHT SDA)   ──┤ 30                    58  ├── PB6  (SPI3 CS)
   PB13 (LCD RST)   ──┤ 34                    59  ├── PB7  (⚡HV 9kHz PWM)
   PB14 (LCD Bus)   ──┤ 35                    61  ├── PB8  (BLE UART5 RX)
   PB15 (LCD BL)    ──┤ 36                    62  ├── PB9  (BLE UART5 TX)
   PC6  (LCD Bus)   ──┤ 37                    38  ├── PC7  (☢️GM PULSE)
                      └───────────────────────────┘
```

### 外设与 GPIO 完整映射表

| 模块 | 引脚 | 外设 / 寄存器说明 |
| :--- | :--- | :--- |
| **⚡ 380V 高压升压** | `PB7` | `TMR4_CH2` — **9.000 kHz / ≤75% 占空比红线** |
| **☢️ 盖格脉冲输入** | `PC7` | `TMR8_CH2` 硬件外部时钟计数（下降沿），`210.0 CPM/(μSv/h)` |
| **🔋 电源锁存 & 电量** | `PB2`, `PC9`, `PB0` | `PB2/PC9` 电源保持锁存；`PB0` (`ADC1_IN8`, `mV = raw*4950/4095`) |
| **🎮 五向按键** | `PA0`, `PA15`, `PC0`, `PC1`, `PC2` | `PA0`=电源、`PA15`=上、`PC0`=返回(开机按住进救砖)、`PC1`=下、`PC2`=OK |
| **🖥️ 2.0" IPS 彩屏** | `PA2..5, PB13..15, PC3..6, PC11..12, PD2` | 硬件 XMC Bank1 Subbank4 8080 并口；`PB13`=RST、`PB15`=`TMR12` 背光 |
| **💾 8 MB SPI Flash** | `PB3`, `PB4`, `PB5`, `PB6` | `SPI3` @ 30 MHz（JEDEC `0x522217`），前 6 MB 为 30s 循环日志区 |
| **📡 蓝牙芯片 (JieLi)** | `PB9`(TX), `PB8`(RX), `PC10` | **`UART5` 必须先设 `IOMUX_REMAP5[3:0]=1` (`0x40010028`)**，否则冲突花屏！ |
| **🌡️ AHT20 温湿度** | `PB10`(SCL), `PB11`(SDA) | 软件 I2C（7-bit 地址 `0x38`） |
| **🔌 Type-C USB** | `PA11`(DM), `PA12`(DP) | `USBD` 全速（`VID 2E3C`，CDC `PID 5740` / MSC `PID 5741`） |
| **🔊 蜂鸣器** | `PA6` | `TMR3_CH1` PWM（默认静音 CPM，报警强制双音蜂鸣） |

---

## 🗺️ Flash 存储分区图 (Memory Map)

```text
片内 1 MB Flash (AT32F403ARGT7):
┌──────────────────────┬───────────────────────────────────────────┬──────────────┐
│ 0x08000000 (16 KB)   │ 0x08004000 (494 KB, 当前仅用 67 KB)       │ 0x0807F800   │
│ USB CDC Bootloader   │ OpenND1 v3.7 主固件                        │ 掉电设置 (2K) │
└──────────────────────┴───────────────────────────────────────────┴──────────────┘

板载 8 MB 外部 SPI NOR Flash (SPI3 @ 30 MHz):
┌──────────────────────────────────────────────────────────┬──────────────────────┐
│ 0x000000 .. 0x5FFFFF (6 MB / 1,536 × 4KB 扇区)            │ 0x600000 .. 0x7FFFFF │
│ 30s 辐射循环黑匣子：393,216 条 × 16B = 136.5 天掉电保留      │ 预留扩展区 (2 MB)     │
└──────────────────────────────────────────────────────────┴──────────────────────┘
```

---

## 🔋 功耗与续航实测估算 (Power & Battery Mod)

| 运行状态 | 主频 / 屏幕 | 估算整机电流 | 原装 1000 mAh | 改 亿纬 50E (5000 mAh) |
| :--- | :--- | ---: | ---: | ---: |
| **插电桌搭 / 满亮** | 240 MHz / 100% 背光 | ~90–110 mA | ~10 小时 | ~2 天 |
| **拔线亮屏 (`20%`)** | 240 MHz + WFI / 20% | ~45–55 mA | ~20 小时 | ~4 天 |
| **拔线自动超低功耗** | **2 MHz 关 PLL / 息屏 Sleep-In / 50 ms 节拍** | **~6–9 mA** | **~5 天** | **~25–30 天** |

> 电池保护曲线默认针对单节 3.7 V 锂电及 **亿纬锂能 INR21700-50E (5000 mAh)** 优化：`< 3.40 V` 自动唤醒全屏闪红框提醒充电，连续 10 秒 `< 3.25 V` 自动关高压安全关机。

---

## 🎮 按键逻辑与交互式串口菜单

### 机身 5 键操作（100% 贴合面板丝印，所有额外功能收进菜单）

| 物理按键 | 主界面 / 测量页 | 设置菜单 (`MENU 1/2 & 2/2`) | 子工具页 (`CLCK` / `TRNG`) |
| :--- | :--- | :--- | :--- |
| **电源键 (`PA0`)** | 长按 1.2s 关机；短按切背光/息屏（息屏按任意键唤醒） | 长按关机 / 短按调亮度 | 长按关机 / 短按调亮度 |
| **上 / 下 (`PA15` / `PC1`)** | 切换 3 个纯盖格页（实时主屏 ↔ 136 天曲线 ↔ 剂量统计） | 光标上 / 下（12 项自动翻页） | — |
| **OK 键 (`PC2`)** | 一键进入 12 项主菜单 | 确认 / 切换选项 | 返回菜单 |
| **返回键 (`PC0`)** | 回主屏（**开机按住强制进 USB Bootloader 救砖**） | 退出菜单回主屏 | 返回菜单 |

### 交互式串口控制台（`115200 bps`，敲回车或发 `?` 弹出）

```text
======== OpenND1 v3.7 Serial Menu ========
 [1/H] 380V HV        : ON
 [2/M] Particle Sound : MUT
 [3]   Display Unit   : uSv/h
 [4]   Alarm Thresh   : 0.50
 [5]   Battery AOFF   : 30s
 [6]   BLE Telemetry  : OFF
 [7/F] Screen Rotate  : L-0
 [8/S] 1Hz JSON Stream: ON
 [9/R] Reset Session  | Flash Logs: 128
 [D]   16MB FAT16 U-Disk (RAD_LOG.CSV)
 [T]   Sync RTC       : T<unix_sec>
 [B]   BLE AT Bridge  : B<AT_cmd>
 [P]   Standby Power-Off
 [U]   Reboot to USB Bootloader
 [?]   Show this menu
==========================================
```

---

## 🛠️ 编译与刷机 (Build & Flash)

### 1. 编译源码（需安装 `arm-none-eabi-gcc`）
```bash
# 1) 编译 16 KB 防变砖 USB Bootloader (输出 bootloader/bootloader.bin, ~4.3 KB)
cd bootloader && make

# 2) 编译 OpenND1 主固件 (输出 firmware/opennd1.bin, ~67 KB)
cd ../firmware && make
```

### 2. 首次刷入 Bootloader（仅需一次 SWD 飞线）
通过 J-Link / ST-Link / AT-Link 将 `bootloader/bootloader.bin` 烧录至 `0x08000000`（如芯片存在原厂读保护 FAP，请先整片擦除解锁），刷完即可拆掉 SWD 飞线并合壳。

### 3. 日常纯 Type-C 免拆壳升级（1.6 秒完成）
```bash
pip install pyserial
python tools/flash_usb.py firmware/opennd1.bin
```
脚本会自动识别 `VID 2E3C` 串口、发送 `U` 重启进 Bootloader 并以 ~40 KB/s 刷入 `0x08004000`。任何时候只需**按住返回键（左）开机**即可强制进入 Bootloader 救砖。

---

## 📁 项目结构 (Repository Layout)

```text
open-nd1/
├── assets/hero.jpg                  # 实机运行头图
├── bootloader/                      # 16 KB 纯裸机 USB CDC 防变砖 Bootloader
├── firmware/                        # OpenND1 v3.7 主固件源码 (零 HAL / 零 RTOS)
│   ├── main.c                       # UI、高压/计数、6MB 黑匣子、2MHz 休眠、串口菜单
│   ├── usb_cdc.c / .h               # 纯寄存器 USB CDC 虚拟串口
│   ├── usb_msc.c / .h               # 纯寄存器 16MB 虚拟 FAT16 U 盘 (RAD_LOG.CSV)
│   ├── ext_flash.h                  # SPI3 30MHz 外部 8MB NOR Flash 驱动
│   ├── rad_log.h                    # 16B 带魔数/XOR 校验 Flash 日志格式
│   ├── hd_fonts.h                   # 4 尺寸 2-bit 抗锯齿 Consolas Bold 字库
│   └── dahai_splash.h               # 开机画面资源
├── tools/
│   ├── flash_usb.py                 # 跨平台 Type-C 一键刷机工具
│   └── nd1_dashboard.html           # 零依赖离线 WebSerial 实时辐射监控大屏
├── esp32_gateway/
│   └── esp32_nd1_gateway.ino        # ESP32 BLE-to-WiFi 局域网辐射网关
└── docs/HARDWARE.md                 # 详细硬件寄存器笔记与安全规范
```

---

<div align="center">
  <b>MIT License</b> · Made with ❤️ & Bare-Metal C
</div>
