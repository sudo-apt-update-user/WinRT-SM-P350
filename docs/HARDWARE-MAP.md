# SM-P350 (`gt5note8wifi`) Hardware & Memory Map Specification

Verified from Samsung's official `msm8916-sec-gt5note8wifi-eur-r02.dts`,
`msm8916-sec-gt5note8lte-eur-r02.dtsi`, `msm8916-memory.dtsi`, mainline Linux
`msm8916.dtsi` + `msm8916-samsung-gt5-common.dtsi` + `msm8916-samsung-gt58.dts`,
and `msm8916-mainline/lk2nd`.

## 1. Platform Identity

| Property | Value |
|---|---|
| Commercial Model | Samsung Galaxy Tab A 8.0 (2015) with S Pen, Wi-Fi (`SM-P350`) |
| Codename | `gt5note8wifi` (family `gt58`) |
| SoC | Qualcomm Snapdragon 410 **APQ8016** (Wi-Fi-only variant of MSM8916) |
| CPU | 4× ARM Cortex-A53 @ 1.21 GHz (booted in **AArch32** by stock `aboot`/`tz`) |
| GPU | Qualcomm Adreno 306 @ 450 MHz |
| PMIC | Qualcomm PM8916 (SPMI slave 0/1) |
| Bootloader match | `P350*` |
| Qualcomm IDs | `qcom,msm-id = <QCOM_ID_APQ8016 0>`, `qcom,board-id = <0xF708FF01 2>` |
| RAM | **2 GB LPDDR3** (`0x80000000` – `0xFFFFFFFF`) |
| Display | 8.0" **768×1024** XGA (4:3) PLS TFT LCD, DSI0 (`samsung,lsl080al03`/`s6d7aa0` or BOE rev) |
| Storage | 16 GB eMMC (`sdhc_1`) + microSD (`sdhc_2`, CD `gpio38` active-low) |

## 2. Physical RAM Layout (`0x80000000` – `0xFFFFFFFF`, 2048 MB)

> **CRITICAL:** Samsung's `tz.mbn` + TIMA firmware reserve `0x85500000`–`0x86800000`
> (19 MB). Any read/write by EDK2 or Windows into `0x85500000`–`0x86800000` triggers
> an immediate TrustZone security violation and hard reset.

| Physical Range | Size | Purpose | UEFI Memory Type |
|---|---|---|---|
| `0x80000000` – `0x801FFFFF` | 2 MB | BootShim / early scratch / MP Parking | `EfiReservedMemoryType` / BootServices |
| `0x80200000` – `0x803FFFFF` | 2 MB | **UEFI FD (`SM_P350PKG_UEFI.fd`)** | `EfiBootServicesCode` |
| `0x80400000` – `0x82FFFFFF` | 44 MB | Usable System RAM (Low) | `EfiConventionalMemory` |
| `0x83000000` – `0x843FFFFF` | 20 MB | **`cont_splash_mem` (Framebuffer)** | `EfiReservedMemoryType` (Write-Through) |
| `0x84400000` – `0x854FFFFF` | 17 MB | Usable System RAM (Mid) | `EfiConventionalMemory` |
| `0x85500000` – `0x867FFFFF` | 19 MB | **Samsung TIMA + TZ Apps + SMEM + Hyp + TZ + RMTFS** | **NO-MAP / `EfiReservedMemoryType`** |
| `0x86800000` – `0x892FFFFF` | 43 MB | `modem_adsp_mem` (QDSP6/ADSP) | `EfiReservedMemoryType` |
| `0x89300000` – `0x898FFFFF` | 6 MB | `peripheral_mem` (WCNSS / Pronto) | `EfiReservedMemoryType` |
| `0x89900000` – `0x8C5FFFFF` | 45 MB | Usable System RAM | `EfiConventionalMemory` |
| `0x8C600000` – `0x8CAFFFFF` | 5 MB | `venus_mem` (Video codec) | `EfiReservedMemoryType` |
| `0x8CB00000` – `0x9FEFFFFF` | 308 MB | Usable System RAM | `EfiConventionalMemory` |
| `0x9FF00000` – `0x9FFFFFFF` | 1 MB | `pstore_reserve_mem` | `EfiReservedMemoryType` |
| `0xA0000000` – `0xFFFFFFFF` | 1536 MB | **Usable System RAM (High Bank)** | `EfiConventionalMemory` |

Total conventional RAM exposed to Windows 8.1 RT: **~1.90 GB** (safely clear of all Samsung TZ/TIMA/splash/DSP regions).

## 3. Core SoC MMIO & Interrupts (GICv2 GSIV = `SPI + 32`, `PPI + 16`)

| Block | Physical Base | Size | Interrupts (GSIV) | Notes |
|---|---|---|---|---|
| `GICD` (Distributor) | `0x0B000000` | `0x1000` | — | ARM GICv2 |
| `GICC` (CPU Interface) | `0x0B002000` | `0x2000` | — | ARM GICv2 |
| `APCS` (KPSS Global) | `0x0B011000` | `0x1000` | — | CPU clocks / IPC |
| `WDOG` (KPSS Watchdog) | `0x0B017000` | `0x1000` | — | `HalExtQCWdogTimer.dll` |
| `QTMR` (Control) | `0x0B020000` | `0x1000` | — | 19.2 MHz (`HalExtQCTimer.dll`) |
| `QTMR` Frame 0 | `0x0B021000` | `0x1000` | GSIV 40 (SPI 8), 39 (SPI 7) | System timer |
| `QTMR` Frame 1 | `0x0B023000` | `0x1000` | GSIV 41 (SPI 9) | Secondary timer |
| ARM Arch Timer (PPIs) | CP15 | — | Sec 18, NS 19, Virt 20, Hyp 17 | `GTDT` active-low |
| `TLMM` (GPIO) | `0x01000000` | `0x300000` | GSIV 240 (SPI 208) | 122 GPIOs |
| `GCC` (Clocks) | `0x01800000` | `0x80000` | — | Clock controller |
| `MDSS / MDP5` | `0x01A00000` | `0x100000` | GSIV 104 (SPI 72) | Display controller + DSI0 (`0x01A98000`) |
| `SPMI / PMIC Arb` | `0x0200F000` | `0x1000` | GSIV 222 (SPI 190) | PM8916 RTC & regulators |
| `SDHC1` (eMMC) | `0x07824000` (`+0x900` HCI) | `0x1000` | GSIV 155 (SPI 123), 170 (SPI 138) | 8-bit non-removable |
| `SDHC2` (microSD) | `0x07864000` (`+0x900` HCI) | `0x1000` | GSIV 157 (SPI 125), 253 (SPI 221) | 4-bit removable, CD `gpio38` |
| `BLSP1 BAM DMA` | `0x07884000` | `0x23000` | GSIV 270 (SPI 238) | Shared BLSP1 DMA |
| `BLSP1 UART1` | `0x078AF000` | `0x1000` | GSIV 139 (SPI 107) | |
| `BLSP1 UART2` (Console) | `0x078B0000` | `0x1000` | GSIV 140 (SPI 108) | Serial debug console |
| `BLSP1 I2C2` (Sensors) | `0x078B6000` | `0x1000` | GSIV 128 (SPI 96) | `CM3323` (`0x10`), `LIS2HH12` (`0x1D`, IRQ `gpio115`) |
| `BLSP1 I2C3` (**Wacom**) | `0x078B7000` | `0x1000` | GSIV 129 (SPI 97) | **Wacom EMR S-Pen** (`0x56`) |
| `BLSP1 I2C4` (FuelGauge) | `0x078B8000` | `0x1000` | GSIV 130 (SPI 98) | `MAX77849` (`0x36`, IRQ `gpio121`) |
| `BLSP1 I2C5` (**Touch**) | `0x078B9000` | `0x1000` | GSIV 131 (SPI 99) | **Zinitix BT532/541** (`0x20`, IRQ `gpio13`) |
| `USB OTG` (ChipIdea) | `0x078D9000` | `0x1000` | GSIV 166 (SPI 134), 172 (SPI 140) | EHCI/ChipIdea HDRC |
| `IMEM` (Shared) | `0x08600000` | `0x1000` | — | Reboot reason `+0x65C` |

## 4. SM-P350-Specific Peripherals & GPIOs

* **Display & Backlight:**
  * Panel reset: `gpio97` (active-low)
  * LCD 5.4V boost enable: `gpio8` (active-high)
  * Framebuffer base: `0x83000000`, 768×1024, **32-bit BGRA/BGRX** (`0x300000` bytes)
* **Buttons & Switches:**
  * Volume Up: `gpio107` (active-low, pull-up)
  * Home: `gpio109` (active-low, pull-up)
  * Volume Down: PM8916 RESIN
  * Power: PM8916 KPDPWR
  * Hall sensor (cover): `gpio52` (active-low)
* **Capacitive Touchscreen (Zinitix BT532):**
  * `BLSP1 I2C5` (`0x078B9000`), slave `0x20`, SDA `gpio18`, SCL `gpio19`
  * IRQ: `gpio13` (falling edge), VDD enable: `gpio73`, Vendor ID: `gpio114`
  * Logical bounds: `768 × 1024`
* **S-Pen Digitizer (Wacom G5SP EMR — unique to SM-P350):**
  * `BLSP1 I2C3` (`0x078B7000`), slave `0x56`
  * IRQ: `gpio49`, Sense: `gpio31`, PDCT: `gpio101`, FWE1: `gpio106`, VDD enable: `gpio17`
  * Logical bounds: `0..12188` × `0..16250`, 2048 pressure levels (`0..2047`)
* **Audio Amplifier (NXP TFA9895):**
  * GPIO-bitbanged I2C: SDA `gpio55`, SCL `gpio56`, slave `0x34`
  * Quaternary MI2S SD line 1 (`MI2S_2_D1`)
