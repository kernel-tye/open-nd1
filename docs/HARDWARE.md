# OpenND1 — ALIENTEK ND1 Hardware Map & Safety Redlines

## 1. Core Hardware
- **MCU**: Artery `AT32F403ARGT7` (ARM Cortex-M4F @ **240 MHz**, 1 MB Flash, 96 KB SRAM)
- **GM Tube**: `J321` Geiger-Müller tube (factory calibration: **`210.0 CPM / (μSv/h)`**, ~380 V bias)
- **Display**: 2.0" `320×240` IPS LCD driven via hardware **XMC** 8080 parallel bus
- **External Flash**: 8 MB SPI NOR Flash (`SPI3` @ 30 MHz, JEDEC `0x522217`)
- **RTC**: Hardware `32.768 kHz` LEXT crystal (battery-backed)
- **Sensor**: `AHT20` temperature & humidity sensor (software I2C)
- **BLE**: Onboard JieLi BLE UART transparent module (`UART5` @ `115200 bps`)

## 2. Verified Pinout Table

| Function | Pin(s) | Peripheral / Notes |
| :--- | :--- | :--- |
| **380V HV Boost PWM** | `PB7` | `TMR4_CH2` — **MUST stay at 9.000 kHz, duty ≤ 75%** |
| **GM Tube Pulse Input** | `PC7` | `TMR8_CH2` external hardware pulse counter (falling edge) |
| **Power Hold Latch** | `PB2`, `PC9` | Drive HIGH on boot; pull LOW before Standby |
| **Power Key** | `PA0` | Active HIGH (WKUP pin, wakes from Standby) |
| **Back Key (Left)** | `PC0` | Active HIGH (**Hold on power-on = USB Bootloader rescue**) |
| **Up Key** | `PA15` | Active HIGH (`IOMUX_REMAP = 0x02000000` SWJ-DP only) |
| **Down Key** | `PC1` | Active HIGH |
| **OK Key** | `PC2` | Active HIGH |
| **Buzzer** | `PA6` | `TMR3_CH1` PWM |
| **LCD Backlight** | `PB15` | `TMR12_CH2` PWM (`0%..100%`) |
| **LCD Reset** | `PB13` | Push-pull output |
| **LCD XMC Bus** | `PA2..5, PB14, PC3..6, PC11..12, PD2` | 8-bit 8080 parallel XMC Bank 1 Subbank 4 |
| **Battery ADC** | `PB0` | `ADC1_IN8` (`bat_mv = raw * 4950 / 4095`) |
| **AHT20 I2C** | `PB10` (SCL), `PB11` (SDA) | Software I2C (`0x38` 7-bit address) |
| **SPI NOR Flash (8 MB)** | `PB3` (SCK), `PB4` (MISO), `PB5` (MOSI), `PB6` (CS) | `SPI3` @ 30 MHz |
| **BLE UART** | `PB9` (TX), `PB8` (RX), `PC10` (WAKE) | **`UART5` remapped via `IOMUX_REMAP5[3:0] = 1` (`0x40010028`)!** |
| **USB Full-Speed** | `PA11` (DM), `PA12` (DP) | `USBD` (`VID 2E3C`, CDC `PID 5740`, MSC `PID 5741`) |

> **CRITICAL IOMUX WARNING (`UART5`)**: Never enable `UART5` before writing `REG32(0x40010028) = (REG32(0x40010028) & ~0xFu) | 0x1u` (`IOMUX_REMAP5`), otherwise `UART5` claims its default `PC12/PD2` pins and corrupts the XMC LCD bus.

## 3. High-Voltage Safety Redlines (NEVER VIOLATE)
1. **Frequency**: Keep `PB7` strictly at **`9.000 kHz`** (`240 MHz`: `DIV=5, PR=4443, C2DT=3277`; `2 MHz` sleep: `DIV=0, PR=221, C2DT=163`).
2. **Duty Hard Cap**: Never exceed **75.0%** duty cycle (nominal `73.75%` ≈ `380 V`). Never leave `PB7` stuck HIGH.
3. **Soft Start & Safe Stop**: Always ramp PWM duty up gradually on boot, and force `PB7` LOW (`0 V`) immediately before entering Bootloader, Standby Power-Off, or USB U-Disk mode.
4. **Flash Memory Map**:
   - `0x08000000 .. 0x08003FFF` (16 KB): Unbrickable USB CDC Bootloader
   - `0x08004000 .. 0x0807F7FF` (494 KB): OpenND1 Application Firmware
   - `0x0807F800 .. 0x0807FFFF` (2 KB): Persistent user settings (`CFG_MAGIC = 0x4E443135`)
   - External SPI Flash `0x000000 .. 0x5FFFFF` (6 MB): 30-second radiation ring-buffer logger (393,216 records = 136.5 days)
