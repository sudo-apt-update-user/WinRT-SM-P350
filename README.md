# WinRT-SM-P350 — Port de Windows 8.1 RT (ARM32) para Samsung Galaxy Tab A 8.0 con S Pen (`SM-P350` / `gt5note8wifi`)

Stack completo construido desde código fuente para llevar **Windows 8.1 RT (ARM32)** a la tablet **Samsung Galaxy Tab A 8.0 (2015) con S Pen, Wi-Fi (`SM-P350`, codename `gt5note8wifi`, Qualcomm Snapdragon 410 `APQ8016`)**.

> **Separación estricta de evidencia:**
> * **Verificado en host / compilación cruzada / QEMU ARM32:** compilación limpia desde cero de `lk2nd` (con soporte explícito `gt5note8wifi` / `P350*`), firmware EDK2 ARM32 UEFI `SM_P350Pkg` (4 variantes: UP/SMP × DEBUG/RELEASE), tablas ACPI 5.0 compiladas y desensambladas con `iasl -d`, empaquetado Android Boot Image + `SEANDROIDENFORCE` + archivos `.tar` para Odin, imagen microSD GPT FAT32 ESP de prueba y ejecución de `SM_P350Diag.efi` bajo UEFI ARM32 en QEMU (`qemu-system-arm` + `AAVMF32`).
> * **Pendiente de validación en hardware físico SM-P350:** ejecución real bajo `aboot`/`tz.mbn` de Samsung, verificación visual del cambio de formato MDP5 a BGRX32 (`768×1024`), enumeración real de `sdhc_2`/microSD y eMMC, arranque del kernel de Windows 8.1 RT y desarrollo/firma de drivers KMDF de Fase 4 (táctil Zinitix, S-Pen Wacom EMR, batería MAX77849, Wi-Fi WCN3620, audio TFA9895).

---

## Estructura del proyecto

```text
WinRT-SM-P350/
├── docs/
│   ├── HARDWARE-MAP.md          # Mapa de memoria 2 GB, MMIO APQ8016, GSIVs y GPIOs SM-P350
│   └── BRINGUP-GUIDE.md         # Guía paso a paso (Odin/Heimdall, fastboot, WinRT SD, rollback)
├── patches/
│   └── lk2nd/
│       └── 0001-add-samsung-gt5note8wifi-sm-p350.patch
├── scripts/
│   └── build_uefi.sh            # Compila BootShim + DTB + EDK2 ARM32 + boot.img + Odin .tar
├── tools/
│   └── mkbootimg_p350.py        # Empaquetador Android bootimg v0 + DTB + SEANDROIDENFORCE + Odin tar
├── uefi/
│   ├── BootShim/                # BootShim ARM32 (relocación segura a 0x80200000, 128 B)
│   ├── device_specific/         # Stub DTB APQ8016/SM-P350 (qcom,msm-id=247, board-id=0xF708FF01)
│   └── SM_P350Pkg/              # Paquete EDK2 ARM32 completo para APQ8016 / SM-P350
│       ├── AcpiTables/          # Tablas ACPI 5.0 desde fuente (FADT, MADT UP/SMP, GTDT, CSRT, DBG2, SPCR, DSDT)
│       ├── Application/SM_P350Diag/  # Utilidad UEFI pre-flight (GOP/MDP5, auditoría TZ/TIMA, ACPI, TLMM, FAT32)
│       ├── Devices/             # Perfiles DSC gt5note8wifi.dsc (UP) y gt5note8wifi_smp.dsc (SMP 4-core)
│       ├── Drivers/             # SimpleFbDxe (MDP5 BGRA32), SmbiosPlatformDxe, ClockDxe, SdhciMMCHSDxe, TLMM, SPMI, Keypad
│       ├── Include/             # DeviceMemoryMap.h (aislamiento TZ/TIMA NO-MAP), iomap.h, irqs.h, clock.h
│       ├── Library/             # SM_P350PkgMem.c, msm8916-clock.c, KeypadDeviceImplLib, ResetSystemLib (PS_HOLD)
│       └── PrePi/               # Inicialización temprana + reconfiguración live de pipe MDP5 a BGRA32
├── winrt-toolkit/
│   ├── create_esp_test_img.py   # Genera imagen microSD GPT FAT32 ESP de prueba con SM_P350Diag.efi
│   ├── extract_hal_drivers.ps1  # Extrae HalExtQCTimer.dll / HalExtQCWdogTimer.dll y drivers APQ8016 de WP8.1/DB410c
│   ├── prepare_winrt_sdcard.ps1 # Aplica WIM ARM32, inyecta HAL/drivers, configura BCD UP+SMP y startup.nsh
│   └── inf-templates/           # Plantillas INF Fase 4 (WCOM5000 S-Pen, ZNTX0532 Touch, PNP0C40 Botones)
├── prebuilt/                    # Artefactos precompilados listos para usar (lk2nd, UEFI UP/SMP, SM_P350Diag.efi, ESP .img.xz)
└── out/                         # Salida local de recompilación + SHA256SUMS.txt
```

---

## Artefactos compilados en `prebuilt/` (y regenerables en `out/`)

| Archivo | Propósito |
|---|---|
| `lk2nd-sm-p350.img` | Bootloader secundario `lk2nd` con soporte `gt5note8wifi` (`SM-P350`, `P350*`) |
| `lk2nd-sm-p350-odin-recovery.tar` | Paquete Odin recomendado (flashea `lk2nd` en `recovery` sin tocar Android `boot`) |
| `lk2nd-sm-p350-odin-boot.tar` | Paquete Odin opcional para instalar `lk2nd` en `boot` |
| `uefi-sm-p350-up-debug.img` | **Imagen recomendada para primer bring-up** (`fastboot boot`), 1 núcleo, log temprano en pantalla |
| `uefi-sm-p350-up-release.img` | UEFI 1 núcleo optimizado (`RELEASE` `-O2`) |
| `uefi-sm-p350-smp-debug.img` | UEFI 4 núcleos con buzones Microsoft ARM MP Parking (`0x800F0000`–`0x800F3000`), `DEBUG` |
| `uefi-sm-p350-smp-release.img` | UEFI 4 núcleos MP Parking (`RELEASE`) |
| `uefi-sm-p350-*-odin-boot.tar` | Versiones Odin `.tar` (con `SEANDROIDENFORCE`) de las 4 variantes UEFI |
| `SM_P350PKG_UEFI-*.fd` | Volúmenes firmware UEFI ARM32 crudos (2 MB) |
| `SM_P350Diag.efi` | Aplicación UEFI ARM32 de diagnóstico pre-vuelo para SM-P350 |
| `sm-p350-esp-test.img` | Imagen microSD GPT FAT32 (64 MB) lista para `dd` con `SM_P350Diag.efi` y `startup.nsh` |
| `SHA256SUMS.txt` | Sumas SHA-256 de todos los binarios generados |

---

## Resumen técnico clave (por qué no sirve un UEFI genérico de MSM8909/MSM8916)

1. **Aislamiento obligatorio de Samsung TIMA / TrustZone (`0x85500000`–`0x867FFFFF`, 19 MB):** Marcado como `HobOnlyNoCacheSetting` en `DeviceMemoryMap.h` para impedir lecturas especulativas de la MMU Cortex-A53 hacia memoria protegida por XPU.
2. **MDP5 real (no MDP3):** `PrePi/Pi.c` y `SimpleFbDxe.c` sondean el pipe activo del `cont_splash` (`RGB_0`/`VIG_0`/`DMA_0`) en `0x01A00000` y lo reconfiguran de RGB888 (24-bit de Samsung `aboot`) a **BGRX32** (`0x83000000`, `768×1024`, stride `3072`), requisito obligatorio de `BasicDisplay.sys` en Windows 8.1 RT.
3. **Diferencias de silicio APQ8016/MSM8916 corregidas:** stride TLMM `0x1000`, `SDC1/2_HDRV_PULL_CTL` (`0x10A000`/`0x109000`), `MSM_SHARED_BASE = 0x86300000`, SPMI/PMIC Arbiter v2 (`0x02000000` / `0x0200F000`), QTimer `0x0B020000`/`0x0B021000` (GSIV 40/39) y KPSS Watchdog `0x0B017000` (GSIV 35, 32765 Hz, CSRT `QCOM`/`0x100B`).
4. **Tablas ACPI 5.0 estrictas para Windows 8.1 RT:** `FACP` Rev 5 (268 B, Tablet, `HW_REDUCED | LOW_POWER_S0_IDLE`, sin PSCI), `APIC` Rev 3 con estructuras `GICC` de 40 bytes (UP y SMP 4-core), `GTDT` Rev 2, `CSRT` compatible byte-a-byte con `HalExtQCWdogTimer.dll`, `DBG2`/`SPCR` (UART2 `0x078B0000`) y `DSDT` con todos los periféricos reales de la SM-P350 (incluido **Wacom G5SP EMR S-Pen** en `I2C3 0x56` y **Zinitix BT532** en `I2C5 0x20`).

---

## Cómo recompilar desde cero

Dependencias en Ubuntu 24.04:
```bash
sudo apt-get install -y crossbuild-essential-armel gcc-arm-none-eabi acpica-tools \
  device-tree-compiler nasm uuid-dev mtools dosfstools gdisk python3 build-essential
```

Recompilar las variantes UEFI ARM32 (asumiendo `../WinRT-SM-P350-deps/{edk2,edk2-platforms}`):
```bash
bash scripts/build_uefi.sh DEBUG up
bash scripts/build_uefi.sh RELEASE up
bash scripts/build_uefi.sh DEBUG smp
bash scripts/build_uefi.sh RELEASE smp
python3 winrt-toolkit/create_esp_test_img.py -o out/sm-p350-esp-test.img --diag-efi out/SM_P350Diag.efi
```

Consulta la guía completa de instalación, pruebas y rollback en [`docs/BRINGUP-GUIDE.md`](docs/BRINGUP-GUIDE.md) y el mapa de hardware en [`docs/HARDWARE-MAP.md`](docs/HARDWARE-MAP.md).

---

## Licencias y material propietario

* Los scripts, parches, tablas ACPI y código nuevo de `SM_P350Pkg` conservan las licencias BSD-2-Clause-Patent / BSD-3-Clause / GPLv2 de sus árboles base (`tianocore/edk2`, `msm8916-mainline/lk2nd`, `edk2-msm8916`/`edk2-msm8909`).
* **No se distribuye software propietario de Microsoft ni binarios firmados de Qualcomm/Samsung.** El usuario debe aportar su propia imagen de Windows 8.1 RT ARM32 y sus archivos HAL/drivers legítimos mediante `winrt-toolkit/`.
