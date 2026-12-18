# OpenND1 — Bare-Metal Open-Source Firmware for ALIENTEK ND1 Geiger Counter

<p align="center">
  <img src="assets/hero.jpg" alt="OpenND1 v3.7 running on ALIENTEK ND1" width="760">
</p>

<p align="center">
  <b>零 HAL 库 · 零 RTOS · 纯寄存器裸机固件 | 100% Clean-Room Bare-Metal Firmware for AT32F403ARGT7</b>
</p>

**OpenND1** 是为 **正点原子 ND1 (`ATK-POND1`) 核辐射检测仪**（`AT32F403ARGT7 @ 240 MHz` + `J321` 盖格管 + 8 MB SPI Flash + 蓝牙 + AHT20）从零手写的全裸机开源固件。仅约 **3,700 行纯 C/汇编**（编译后主固件仅 **67 KB**），即可榨干这块口袋开发板级的硬件潜力。

> ⚠️ **高压安全提示 / High-Voltage Warning**  
> 本设备内部存在 **~380 V 直流高压**（驱动 `J321` 盖格管）。请勿在通电开壳状态下触碰高压升压区域；修改 `PB7` PWM 代码时务必遵守 [docs/HARDWARE.md](docs/HARDWARE.md) 中的高压安全红线（`9.000 kHz`、占空比 `≤ 75%`、异常/关机/U 盘模式强制拉低 `0 V`）。

---

## ✨ 核心特性 (Features)

- **⚡ 防变砖 16 KB 纯 Type-C USB Bootloader（`0x08000000`）**：
  - 首次通过 SWD 刷入 Bootloader 后即可彻底拆线合壳；此后所有升级只需一根 Type-C 线 + `tools/flash_usb.py`，**1.6 秒完成刷机（~40 KB/s）**；
  - 开机按住 **返回键（左 / `PC0`）** 强制进入硬件救砖模式，永不变砖。
- **🖥️ 全面屏高密度抗锯齿 HUD（横屏 `320×240` / 180° / 竖屏 `240×320`）**：
  - 自研 4 套 2-bit 抗锯齿 Consolas Bold 字库（`10×18` / `13×24` / `28×48` / `36×64` 超大主数字 + 窄比例小数点）；
  - 分段式 LED 剂量条、**5 分钟平滑均值 (`AVG`)**、本次峰值 (`MAX`)、多单位切换（`μSv/h` / `μR/h` / `CPM`）、76 根实时 1 秒脉冲频谱。
- **💾 6 MB SPI Flash 136.5 天掉电循环黑匣子 + 免驱 16 MB 虚拟 FAT16 U 盘**：
  - 开机自动后台每 **30 秒** 将带完整 `YYYY-MM-DD HH:MM:SS` 时间戳的记录写入外部 8 MB SPI Flash 前 6 MB（`393,216` 条 = 连续 **136.5 天** 掉电不丢）；
  - 菜单点击 **`UDISK`** 瞬间在电脑弹出免驱 FAT16 U 盘（卷标 `OPENND1`，无需格式化），直接拖出实时生成的 **`RAD_LOG.CSV`** 和 **`README.TXT`**。
- **🔋 真·超低功耗电池常驻模式（`2 MHz` 关 PLL）**：
  - 自动通过 `USBD_FN` 心跳识别插电/拔线：插电脑保持 240 MHz 亮屏桌搭；**拔线后** 到 `AOFF` 时间自动息屏 + IPS 屏硬件 `Sleep-In` + **关 240 MHz PLL 降频至 2 MHz** + `SysTick` 降为 `50 ms` + 外设时钟门控（`TMR4` 同步无感切换保 `9.009 kHz / 73.4%` 高压）；
  - 辐射超标或低电（`< 3.40 V`）瞬间切回 240 MHz 唤醒并**全屏红框闪烁报警**；`< 3.25 V`（兼容原装锂电及亿纬 50E 21700）连续 10 秒安全关高压关机。
- **🎲 桌面赛博大时钟 & 量子衰变真随机数 (`Q-TRNG`)**：
  - 利用核衰变泊松过程相邻脉冲时间差做冯·诺依曼去偏，实时输出 64-bit 量子真随机数；
  - 内置 `36×64` 超大字号桌面时钟 HUD。
- **📡 交互式串口菜单 + 离线网页大屏 + BLE 蓝牙透传 + ESP32 WiFi 网关**：
  - `COM` 串口（115200）默认 1 Hz 输出 JSON，敲回车或发 `?` 弹出交互式数字控制台菜单；
  - 附带单文件离线 WebSerial 大屏 [tools/nd1_dashboard.html](tools/nd1_dashboard.html) 与 [esp32_gateway/esp32_nd1_gateway.ino](esp32_gateway/esp32_nd1_gateway.ino)。

---

## 🎮 按键说明 (Button Mapping)

| 物理按键 | 主界面 / 测量页 | 设置菜单 (`MENU 1/2 & 2/2`) | 子工具页 (`CLCK` / `TRNG`) |
| :--- | :--- | :--- | :--- |
| **电源键 (`PA0`)** | 长按 1.2s 关机；短按切换背光/息屏（息屏按任意键唤醒） | 长按关机 / 短按调亮度 | 长按关机 / 短按调亮度 |
| **上键 (`PA15`)** | 切换 3 个纯盖格页（实时主屏 ↔ 136 天曲线 ↔ 剂量统计） | 光标上移 | — |
| **下键 (`PC1`)** | 切换 3 个纯盖格页 | 光标下移 | — |
| **OK 键 (`PC2`)** | 一键进入 12 项主菜单 | 确认 / 切换选项 | 返回菜单 |
| **返回键 (`PC0`)** | 返回实时主屏（开机按住进入 USB Bootloader 救砖） | 退出菜单回主屏 | 返回菜单 |

---

## 🛠️ 编译与刷机 (Build & Flash)

### 1. 交叉编译（需要 `arm-none-eabi-gcc`）
```bash
# 编译 16 KB USB Bootloader (输出 bootloader/bootloader.bin, ~4.3 KB)
cd bootloader && make

# 编译 OpenND1 主固件 (输出 firmware/opennd1.bin, ~67 KB)
cd ../firmware && make
```

### 2. 首次刷入 Bootloader（仅需一次 SWD）
使用 J-Link / ST-Link / AT-Link 将 `bootloader/bootloader.bin` 烧录到 `0x08000000`（若芯片有原厂读保护 FAP，先解锁整片擦除）。

### 3. 日常纯 Type-C 免拆壳升级（1.6 秒）
```bash
pip install pyserial
python tools/flash_usb.py firmware/opennd1.bin
```
脚本会自动识别 `VID 2E3C` 串口、发 `U` 重启进 Bootloader 并高速刷入 `0x08004000`。若处于异常状态，按住机身 **返回键（左）** 开机即可强制进入 Bootloader。

---

## 📁 目录结构 (Project Structure)

```text
open-nd1/
├── assets/hero.jpg                  # 实机运行效果图
├── bootloader/                      # 16 KB 纯裸机 USB CDC 防变砖 Bootloader
├── firmware/                        # OpenND1 主固件源码 (纯寄存器裸机 C + 汇编)
│   ├── main.c                       # 核心 UI、高压/计数、6MB Flash 黑匣子、2MHz 休眠、串口菜单
│   ├── usb_cdc.c / .h               # 纯寄存器 USB CDC 虚拟串口
│   ├── usb_msc.c / .h               # 纯寄存器 16MB 虚拟 FAT16 U 盘 (RAD_LOG.CSV)
│   ├── ext_flash.h                  # SPI3 30MHz 外部 8MB NOR Flash 驱动
│   ├── rad_log.h                    # 16 字节带魔数/校验的 Flash 日志结构体
│   ├── hd_fonts.h                   # 4 尺寸 2-bit 抗锯齿 Consolas Bold 字库
│   └── dahai_splash.h               # 开机画面资源
├── tools/
│   ├── flash_usb.py                 # 跨平台 Type-C USB 一键刷机工具
│   └── nd1_dashboard.html           # 零依赖离线 WebSerial 实时辐射监控大屏
├── esp32_gateway/
│   └── esp32_nd1_gateway.ino        # ESP32 BLE-to-WiFi 局域网辐射网关
└── docs/HARDWARE.md                 # 完整引脚表、Flash 分区与高压安全红线
```

## 📄 License
[MIT License](LICENSE)
