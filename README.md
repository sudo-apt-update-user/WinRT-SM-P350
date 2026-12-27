# WinRT-SM-P350 — Port de Windows 8.1 RT (ARM32) para Samsung Galaxy Tab A 8.0 con S Pen (`SM-P350` / `gt5note8wifi`)

Stack completo construido desde código fuente para llevar **Windows 8.1 RT (ARM32)** a la tablet **Samsung Galaxy Tab A 8.0 (2015) con S Pen, Wi-Fi (`SM-P350`, codename `gt5note8wifi`, Qualcomm Snapdragon 410 `APQ8016`)**.

> **Separación estricta de evidencia:**
> * **Verificado en hardware físico SM-P350 (`gt5note8wifi`):** `lk2nd` flasheado en `recovery` con Fastboot activo, transición live del pipe MDP5 (`RGB_0` -> `0x83000000`, `768×1024 BGRX32`), ejecución completa de EDK2 ARM32 UEFI con MMU ARMv7 (aislando Samsung TIMA/TZ), tablas ACPI 5.0 publicadas, botón físico **Home** operativo y **`Shell>` interactivo en pantalla real**.
> * **Verificado en host / compilación cruzada / QEMU ARM32:** compilación limpia de `lk2nd`, las 4 variantes UEFI (`UP/SMP × DEBUG/RELEASE`), `SM_P350Diag.efi` (incluyendo inspector `[5] BlockIO/GPT`), generador nativo de `BCD` (`tools/create_winrt_bcd.py` validado con `hivexml`/`hivexsh`), conversor sparse (`tools/raw2simg.py` validado byte a byte con `simg2img`) y scripts de respaldo/instalación directa en eMMC sin TWRP.
> * **Pendiente de validación en hardware físico SM-P350:** lectura de particiones/respaldo eMMC vía `lk2nd`, inspección `[5]` de GPT real de `userdata` (`BasicData`) en `SM_P350Diag.efi`, arranque real del kernel de Windows 8.1 RT desde eMMC interna y drivers KMDF de Fase 4 (táctil Zinitix, S-Pen Wacom EMR, batería MAX77849, Wi-Fi WCN3620, audio TFA9895).

---

## Inicio rápido en Ubuntu (Directo en la eMMC interna, SIN TWRP ni microSD)

Todos los binarios compilados ya vienen en `prebuilt/`. Desde tu PC con Ubuntu:

### Opción recomendada — Abrir el Instalador Guiado (**WinRT SM-P350 Studio**)
```bash
git clone https://github.com/sudo-apt-update-user/WinRT-SM-P350.git
cd WinRT-SM-P350
bash scripts/launch_gui.sh
```
*(No requiere instalar paquetes Python extra; incluye detección USB en vivo, respaldo eMMC sin TWRP vía `lk2nd`, instalación permanente directa en `cache` + `userdata`, flasheo permanente de UEFI en `boot` con rollback en 1 clic a Android, guía integrada de ISO/drivers, consola SSE en tiempo real y modo **Simulación Dry-Run**. Para añadir un icono al menú de Ubuntu: `bash scripts/launch_gui.sh --install-desktop`).*

---

### Opción manual por terminal (Sin TWRP, directo a eMMC)

### 1. Clonar y verificar archivos
```bash
git clone https://github.com/sudo-apt-update-user/WinRT-SM-P350.git
cd WinRT-SM-P350
(cd prebuilt && sha256sum -c SHA256SUMS.txt)
```

### 2. Instalar herramientas y reglas `udev` (una sola vez)
```bash
bash scripts/setup_ubuntu_host.sh
```

### 3. Fase 1 — Flashear `lk2nd` en `recovery` (sin tocar Android en `boot`)
Pon la SM-P350 en **Download Mode** (`Power + Vol- + Home`, luego `Vol+`) y conéctala por USB:
```bash
heimdall detect
heimdall flash --RECOVERY prebuilt/lk2nd-sm-p350.img
```
Luego entra a `lk2nd` manteniendo `Power + Vol+ + Home` y verifica Fastboot:
```bash
fastboot devices
fastboot getvar all
```

### 4. Fase 2 — Respaldar particiones críticas de la eMMC (SIN TWRP) y diagnosticar GPT
Con la tablet en `lk2nd` Fastboot, respalda `boot`, `efs`, `param`, `persist`, `fsg` y `recovery` a `./backups/`:
```bash
bash winrt-toolkit/backup_emmc_ubuntu.sh
```
Prueba el firmware UEFI limpio en RAM (sin escribir nada aún) y revisa la sección **`[5] eMMC / microSD BlockIO & GPT Inspector`** de `SM_P350Diag` (pulsa **Home** dentro de 3 s en el arranque para abrir el menú UEFI si quieres entrar a diagnóstico/Shell):
```bash
fastboot boot prebuilt/uefi-sm-p350-up-debug.img
```

### 5. Fase 3 — Instalar Windows 8.1 RT ARM32 directamente en la eMMC interna
Reutiliza las particiones GPT de fábrica **`cache`** (ESP FAT32 + BCD nativo generado en Ubuntu) y **`userdata`** (NTFS sparse flasheado por `lk2nd`), **sin modificar la tabla GPT ni tocar `sbl1`, `aboot`, `tz`, `efs` ni `recovery`**:
```bash
# Extraer HalExtQCTimer.dll y HalExtQCWdogTimer.dll directo desde un .ffu (sin sudo, ej. Lumia RM-1066 o DragonBoard 410c) o MainOS montado:
bash winrt-toolkit/extract_hal_drivers_ubuntu.sh ./RM1066_...ffu ./extracted_apq8016

# Generar ESP+BCD nativo + imagen NTFS sparse y flashear directo a cache + userdata vía lk2nd:
sudo bash winrt-toolkit/install_winrt_emmc_ubuntu.sh \
  --source ./win81rt_arm32.iso \
  --wim-index 1 \
  --hal-dir ./extracted_apq8016/hal_ext \
  --diag-efi ./prebuilt/SM_P350Diag.efi
```
*(También acepta `--wim /ruta/install.wim` o `.esd`; si prefieres instalar en microSD opcional en lugar de la eMMC, sigue estando disponible `winrt-toolkit/prepare_winrt_sdcard_ubuntu.sh` y la pestaña secundaria del Studio).*

### 6. Fase 4 — Probar arranque desde eMMC y hacer UEFI permanente en `boot`
1. Prueba primero en RAM sin sobrescribir `boot`:
   ```bash
   fastboot boot prebuilt/uefi-sm-p350-up-debug.img
   ```
   UEFI ahora detecta automáticamente `\EFI\Microsoft\Boot\bootmgfw.efi` en la partición ESP y lo arranca directo desde `BdsDxe` (evitando el bug `0x5C` del UEFI Shell).
2. Cuando confirme arranque estable, haz permanente UEFI en `boot` (conservando `lk2nd` en `recovery` para rescate):
   ```bash
   fastboot flash boot prebuilt/uefi-sm-p350-up-debug.img
   ```
   Rollback inmediato a Android en cualquier momento desde `lk2nd`:
   ```bash
   fastboot flash boot backups/<fecha>/boot.img
   ```

---

## Estructura del proyecto

```text
WinRT-SM-P350/
├── docs/
│   ├── HARDWARE-MAP.md                  # Mapa de memoria 2 GB, MMIO APQ8016, GSIVs y GPIOs SM-P350
│   └── BRINGUP-GUIDE.md                 # Guía detallada por fases (Ubuntu + Windows, solución de problemas y rollback)
├── gui/
│   ├── smp350_installer.py              # Backend Python 3 stdlib (USB, respaldo eMMC sin TWRP, FFU, flash directo, SHA-256, SSE, Dry-Run)
│   └── static/                          # Interfaz Metro Lab + SVG interactivo SM-P350 (index.html, style.css, app.js, icon.svg)
├── patches/
│   └── lk2nd/
│       └── 0001-add-samsung-gt5note8wifi-sm-p350.patch
├── scripts/
│   ├── launch_gui.sh                    # Lanza el instalador guiado GUI (+ --install-desktop para menú Ubuntu)
│   ├── setup_ubuntu_host.sh             # Instala heimdall, fastboot, wimtools, p7zip-full, img2simg y reglas udev en Ubuntu
│   └── build_uefi.sh                    # Compila BootShim + DTB + EDK2 ARM32 + boot.img + Odin .tar
├── tools/
│   ├── mkbootimg_p350.py                # Empaquetador Android bootimg v0 + DTB + SEANDROIDENFORCE + Odin tar
│   ├── create_winrt_bcd.py              # Generador nativo en Python del registro UEFI BCD (locate / GPT + testsigning + onecpu)
│   ├── ffu_extract_mainos.py            # Lector puro en Python de Microsoft FFU v1/v2 (GPT + MainOS + HAL sin sudo)
│   └── raw2simg.py                      # Conversor raw -> Android sparse (.simg) compatible con lk2nd sin dependencias externas
├── uefi/
│   ├── BootShim/                        # BootShim ARM32 (relocación segura a 0x80200000 + cabecera zImage + DTB)
│   ├── device_specific/                 # Stub DTB APQ8016/SM-P350 (qcom,msm-id=247, board-id=0xF708FF01)
│   └── SM_P350Pkg/                      # Paquete EDK2 ARM32 completo para APQ8016 / SM-P350
│       ├── AcpiTables/                  # Tablas ACPI 5.0 desde fuente (FADT, MADT UP/SMP, GTDT, CSRT, DBG2, SPCR, DSDT)
│       ├── Application/SM_P350Diag/     # Utilidad UEFI pre-flight (GOP/MDP5, TZ/TIMA, ACPI, TLMM, BlockIO/GPT eMMC, FAT32)
│       ├── Devices/                     # Perfiles DSC gt5note8wifi.dsc (UP) y gt5note8wifi_smp.dsc (SMP 4-core)
│       ├── Drivers/                     # SimpleFbDxe (MDP5 BGRA32), SmbiosPlatformDxe, ClockDxe, SdhciMMCHSDxe, TLMM, SPMI, Keypad
│       ├── Include/                     # DeviceMemoryMap.h (aislamiento TZ/TIMA NO-MAP), iomap.h, irqs.h, clock.h
│       ├── Library/                     # PlatformBootManagerLib (auto-boot Windows BdsDxe), SM_P350PkgMem, clocks, Keypad, Reset
│       └── PrePi/                       # Inicialización temprana + reconfiguración live de pipe MDP5 a BGRA32
├── winrt-toolkit/
│   ├── backup_emmc_ubuntu.sh            # Respaldo de boot/efs/param/persist/fsg/recovery vía lk2nd SIN TWRP
│   ├── install_winrt_emmc_ubuntu.sh     # Instalador directo en eMMC interna (ESP en cache + NTFS sparse en userdata + BCD nativo)
│   ├── create_esp_test_img.py           # Genera imagen GPT FAT32 ESP de prueba con SM_P350Diag.efi
│   ├── extract_hal_drivers_ubuntu.sh    # Extrae HAL/drivers APQ8016 en Ubuntu Linux
│   ├── prepare_winrt_sdcard_ubuntu.sh   # Alternativa opcional: prepara microSD GPT + WIM ARM32 + HAL + EFI
│   ├── extract_hal_drivers.ps1          # Equivalente PowerShell para Windows
│   ├── prepare_winrt_sdcard.ps1         # Equivalente PowerShell para Windows (incluye bcdboot/bcdedit)
│   └── inf-templates/                   # Plantillas INF Fase 4 (WCOM5000 S-Pen, ZNTX0532 Touch, PNP0C40 Botones)
├── prebuilt/                            # Artefactos precompilados listos para usar (lk2nd, UEFI UP/SMP, SM_P350Diag.efi, ESP .img.xz)
└── out/                                 # Salida local de recompilación + SHA256SUMS.txt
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
