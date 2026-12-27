# Guía de Bring-Up: Windows 8.1 RT en Samsung Galaxy Tab A 8.0 con S Pen (SM-P350)

> **Estado del proyecto y separación de evidencia:**
> Todos los artefactos de este repositorio (`lk2nd`, firmware EDK2 ARM32 UEFI `SM_P350Pkg`, tablas ACPI 5.0, aplicación de diagnóstico `SM_P350Diag.efi` e imagen ESP de prueba) han sido **compilados desde código fuente y verificados estáticamente / en QEMU ARM32 en el entorno host**.
> **Todavía no se han ejecutado en una tablet física SM-P350.** El comportamiento real frente al `aboot`/`tz.mbn` de Samsung, el refresco del panel MDP5 en modo BGRA32, la inicialización de `sdhc_2` y el arranque real del kernel de Windows 8.1 RT requieren pruebas físicas siguiendo el orden por fases descrito abajo.

---

## 0. Requisitos previos y advertencias críticas

1. **Modelo exacto:** Samsung Galaxy Tab A 8.0 (2015) con S Pen, Wi-Fi — **SM-P350** (`gt5note8wifi`, Qualcomm **APQ8016**, 2 GB LPDDR3, 768×1024 PLS LCD). No flashees estas imágenes en `SM-T350` (sin S-Pen / diferencias de DTB/GPIOs) ni en variantes LTE (`SM-P355`) sin revisar primero `board-id` y pines.
2. **Respaldo obligatorio (antes de tocar nada):**
   * Descarga el firmware stock oficial de tu región (`.tar.md5` de Odin con `AP`/`BL`/`CSC`) para poder restaurar el dispositivo en cualquier momento.
   * Si tienes TWRP instalado, haz un respaldo completo de `boot`, `recovery`, `efs` y `modem`/`persist` en una tarjeta microSD externa o PC.
3. **Knox:** Flashear `lk2nd` o imágenes personalizadas en `boot`/`recovery` activará permanentemente el fuse `KNOX Warranty Void (0x1)`.
4. **Archivos propietarios NO incluidos:** Este repositorio **no distribuye** imágenes de Windows 8.1 RT (`install.wim`, `bootmgfw.efi`) ni extensiones HAL/drivers firmados de Qualcomm (`HalExtQCTimer.dll`, `HalExtQCWdogTimer.dll`, `qcsdhc.sys`, `qcgpio.sys`, etc.). Debes extraerlos de tus propios medios legítimos usando los scripts en `winrt-toolkit/`.

---

## Fase 1 — Instalar `lk2nd` y validar cadena de arranque segura

Se recomienda instalar `lk2nd` inicialmente en la partición **`recovery`** (conservando Android en `boot` intacto para poder volver a Android simplemente reiniciando normal).

### 1.1 Flasheo con Heimdall (Linux/macOS) o Odin (Windows)

Pon la SM-P350 en **Download Mode** (`Power + Vol- + Home`, luego `Vol+` para confirmar):

* **Con Heimdall (recomendado en Ubuntu/Linux):**
  ```bash
  heimdall flash --RECOVERY prebuilt/lk2nd-sm-p350.img
  ```
* **Con Odin (Windows):**
  * Carga `prebuilt/lk2nd-sm-p350-odin-recovery.tar` en la casilla **AP** (desmarca *Auto Reboot* si deseas entrar directo a `lk2nd`).
  * *(Alternativa si deseas arrancar `lk2nd` por defecto: usa `prebuilt/lk2nd-sm-p350-odin-boot.tar` en **AP**).*

### 1.2 Entrar al menú `lk2nd` Fastboot

1. Mantén presionado `Power + Vol+ + Home` al encender (si flasheaste en `recovery`) o simplemente enciende normalmente (si flasheaste en `boot`).
2. Si `lk2nd` detectó correctamente el bootloader Samsung (`P350*`) y `qcom,board-id = <0xF708FF01 2>`, verás el menú de `lk2nd` en pantalla y el PC detectará un dispositivo `fastboot`:
   ```bash
   fastboot devices
   fastboot getvar all
   ```
   Verifica que `lk2nd` reconozca `samsung,gt5note8wifi` (SM-P350).

---

## Fase 2 — Arrancar UEFI ARM32 en RAM (sin flashear eMMC) y correr `SM_P350Diag.efi`

**Nunca flashees UEFI a `boot` antes de probarlo en RAM con `fastboot boot`.**

### 2.1 Grabar la microSD de diagnóstico ESP

Usa una tarjeta microSD dedicada (se borrará por completo):

```bash
# En Ubuntu/Linux (descomprime y graba; reemplaza /dev/sdX por tu lector microSD — ¡verifica con lsblk!)
xz -dk prebuilt/sm-p350-esp-test.img.xz
sudo dd if=prebuilt/sm-p350-esp-test.img of=/dev/sdX bs=4M status=progress conv=fsync
```

Esta imagen GPT de 64 MB contiene una partición EFI FAT32 (`SMP350_ESP`) con:
* `\EFI\Boot\bootarm.efi` (copia de `SM_P350Diag.efi`)
* `\SM_P350Diag.efi`
* `\startup.nsh`

### 2.2 Arrancar `uefi-sm-p350-up-debug.img` vía `fastboot boot`

Con la microSD insertada en la SM-P350 (en modo `lk2nd` fastboot):

```bash
fastboot boot prebuilt/uefi-sm-p350-up-debug.img
```

### 2.3 Lista de verificación en pantalla (criterios de éxito de Fase 2)

1. **Salida gráfica / MDP5 BGRA32:** Aparecen los logs tempranos de `PrePi` (`USE_SCREEN_FOR_SERIAL_OUTPUT=1`) y luego la consola/UEFI Shell a **768×1024** con colores correctos (sin canales rojo/azul invertidos ni rayas de stride).
2. **Estabilidad TrustZone/TIMA:** La tablet **no se reinicia bruscamente** al activar la MMU ni al listar el mapa de memoria (confirma que `0x85500000`–`0x867FFFFF` quedó correctamente aislado como `HobOnlyNoCacheSetting` / `EfiReservedMemoryType`).
3. **Ejecución de `SM_P350Diag.efi`:** Al ejecutarse automáticamente desde `fs0:\startup.nsh` (o desde el UEFI Shell escribiendo `fs0:\SM_P350Diag.efi`), revisa los 5 bloques del reporte:
   * **[1] Display / GOP & MDP5:** Verifica `768 x 1024`, `PixelBlueGreenRedReserved8BitPerColor`, base `0x83000000`, `MDSS_GDSCR` activo.
   * **[2] Memory Map & TZ/TIMA Audit:** Verifica que **`0x85500000`–`0x867FFFFF` NO figure como `ConventionalMemory`** (debe decir `SAFE`).
   * **[3] ACPI 5.0 Tables:** Confirma `FACP` (268 B, Rev 5, HW-Reduced + Low-Power S0), `APIC` (UP: 1 GICC de 40 B), `GTDT`, `CSRT`, `DBG2`, `SPCR`, `DSDT`.
   * **[4] TLMM GPIO & Keys:** Verifica lectura de botones `Vol+` (GPIO 107), `Home` (GPIO 109), `Hall` (GPIO 52) y `SD_CD` (GPIO 38).
   * **[5] Storage / ESP:** Confirma enumeración de `sdhc_2` (microSD) y acceso FAT32 a `fs0:`.
4. **Prueba de botones físicos:** En UEFI UiApp / Shell, confirma navegación con `Vol+` (GPIO 107), `Vol-` (PM8916 RESIN) y `Home` (GPIO 109).

---

## Fase 3 — Preparar microSD con Windows 8.1 RT ARM32

### Opción A — Desde Ubuntu Linux (nativo con `wimtools`)

1. Instala las herramientas y reglas `udev` en tu PC Ubuntu (una sola vez):
   ```bash
   bash scripts/setup_ubuntu_host.sh
   ```
   *(Usa `--with-build-deps` si también deseas recompilar `lk2nd`/EDK2 localmente en tu PC).*

2. Extrae `HalExtQCTimer.dll` y `HalExtQCWdogTimer.dll` desde una imagen MainOS montada (por ejemplo en `/mnt/mainos`):
   ```bash
   bash winrt-toolkit/extract_hal_drivers_ubuntu.sh /mnt/mainos ./extracted_apq8016
   ```

3. Particiona la microSD en GPT, aplica el `.wim` ARM32 con `wimapply`, inyecta los HAL y prepara `bootmgfw.efi` / `bootarm.efi` / `SM_P350Diag.efi`:
   ```bash
   sudo bash winrt-toolkit/prepare_winrt_sdcard_ubuntu.sh \
     --device /dev/sdX \
     --wim ./install_win81rt_arm.wim \
     --wim-index 1 \
     --hal-dir ./extracted_apq8016/hal_ext \
     --diag-efi ./prebuilt/SM_P350Diag.efi
   ```
   > **Nota sobre BCD en Ubuntu:** El script realiza todo el particionado GPT, despliegue NTFS del WIM, inyección HAL y copia de `bootmgfw.efi`/`bootarm.efi`. Al finalizar te muestra los comandos exactos de `bcdboot`/`bcdedit` (para crear `\EFI\Microsoft\Boot\BCD` usando una VM ligera de Windows/WinPE en Ubuntu o un PC con Windows).

### Opción B — Desde Windows 10/11 (PowerShell como Administrador)

### 3.1 Particionar la tarjeta microSD en GPT

Crea dos particiones en la microSD (mínimo 16 GB, recomendado 32 GB Clase 10/U1):
1. **ESP (EFI System Partition):** 256 MB, FAT32, asigna letra `S:`
2. **Windows RT (MainOS):** Resto de la tarjeta, NTFS, asigna letra `W:`

Ejemplo con `diskpart` (reemplaza `N` por el número de disco de la microSD):
```text
select disk N
clean
convert gpt
create partition efi size=256
format quick fs=fat32 label="SMP350_ESP"
assign letter=S
create partition primary
format quick fs=ntfs label="WinRT_P350"
assign letter=W
exit
```

### 3.2 Extraer extensiones HAL y drivers base Qualcomm APQ8016/MSM8916

Monta una imagen MainOS de un dispositivo ARM32 MSM8916/APQ8016 (por ejemplo, **Windows Phone 8.1** de LG Lancet VW820 / Lumia 640 o **Windows 10 IoT Core para DragonBoard 410c**) en una letra (ej. `M:\`) y ejecuta:

```powershell
.\winrt-toolkit\extract_hal_drivers.ps1 -SourceMainOS M:\ -OutDir .\extracted_apq8016
```

Verifica que `.\extracted_apq8016\hal_ext\` contenga como mínimo:
* `HalExtQCTimer.dll` (QTimer 19.2 MHz, `0x0B020000` / `0x0B021000`, GSIV 40/39)
* `HalExtQCWdogTimer.dll` (KPSS Watchdog `0x0B017000`, CSRT `QCOM` `0x100B`, GSIV 35)

### 3.3 Desplegar WIM, HAL, BCD y `SM_P350Diag.efi`

```powershell
.\winrt-toolkit\prepare_winrt_sdcard.ps1 `
    -EspDrive S: `
    -WinDrive W: `
    -WimPath .\install_win81rt_arm.wim `
    -WimIndex 1 `
    -HalDir .\extracted_apq8016\hal_ext `
    -DriversDir .\extracted_apq8016\drivers `
    -DiagEfi .\prebuilt\SM_P350Diag.efi
```

*(Agrega `-EnableSerialDebug` si tienes cableado UART2 `0x078B0000` a 1.8 V para depuración WinDbg).*

El script crea automáticamente:
* `\EFI\Microsoft\Boot\bootmgfw.efi` y fallback `\EFI\Boot\bootarm.efi`
* Entrada BCD predeterminada **1-Core UP** (`onecpu on`, `testsigning on`, `nointegritychecks on`, `sos on`, `bootlog yes`)
* Entrada BCD secundaria **4-Core SMP** (para probar luego con `uefi-sm-p350-smp-release.img`)

### 3.4 Primer intento de arranque de Windows 8.1 RT

1. Inserta la microSD preparada en la SM-P350.
2. Arranca primero en modo **UP DEBUG**:
   ```bash
   fastboot boot prebuilt/uefi-sm-p350-up-debug.img
   ```
3. Deja que `startup.nsh` ejecute `SM_P350Diag.efi` y luego lance `\EFI\Microsoft\Boot\bootmgfw.efi` (o ejecútalo manualmente desde el UEFI Shell).
4. Una vez estable en UP, prueba `uefi-sm-p350-up-release.img` y posteriormente el perfil **4-Core SMP** (`uefi-sm-p350-smp-release.img` + entrada BCD 4-Core SMP).

---

## Fase 4 — Traída de periféricos específicos de la SM-P350

Los siguientes periféricos ya están descritos con sus direcciones físicas, GSIVs y pines TLMM verificados en `uefi/SM_P350Pkg/AcpiTables/Dsdt.asl`, y cuentan con plantillas INF en `winrt-toolkit/inf-templates/`:

| Periférico | Bus / Base MMIO | Dirección / Pines | ACPI `_HID` / `_CID` | Plantilla / Driver esperado |
|---|---|---|---|---|
| Pantalla PLS 768×1024 | MDP5 `0x01A00000` | FB `0x83000000` BGRX32 | GOP (`BasicDisplay.sys`) | Activo desde Fase 3 vía framebuffer UEFI |
| eMMC / microSD | `SDHC1` `0x07824000` / `SDHC2` `0x07864000` | CD `GPIO 38` | `QCOM2466` / `PNP0D40` | Inbox `sdbus.sys` o Qualcomm `qcsdhc.sys` |
| USB 2.0 OTG | ChipIdea `0x078D9000` | GSIV 166 / 172 | `QCOM2488` / `PNP0D20` | Inbox EHCI / Qualcomm USB OTG |
| Botones físicos | TLMM `0x01000000` | Home `109`, Vol+ `107`, Hall `52` | `PNP0C40` | Inbox `msgpiowin32.sys` + `sm_p350_gpio_buttons.inf` |
| Táctil Zinitix BT532/541 | BLSP1 `I2C5` `0x078B9000` | I2C `0x20`, IRQ `GPIO 13`, VDD `73` | `ZNTX0532` | Requiere driver KMDF ARM32 (`sm_p350_zinitix_touch.inf`) |
| **S-Pen Wacom G5SP EMR** | BLSP1 `I2C3` `0x078B7000` | I2C `0x56`, IRQ `49`, VDD `17`, FWE1 `106`, Sense `31`, PDCT `101` | `WCOM5000` | Requiere driver KMDF/HID ARM32 (`sm_p350_wacom_spen.inf`) |
| Fuel Gauge MAX77849 | BLSP1 `I2C4` `0x078B8000` | I2C `0x36`, IRQ `GPIO 121` | `MAXM7849` | Requiere miniclass de batería KMDF |
| GPU Adreno 306 | `0x01C00000` | GSIV 65 / 104 | `QCOM243A` | Experimental (`qcdx` de WP8.1/DB410c) |
| Wi-Fi WCN3620 / Audio TFA9895 | WCNSS / MI2S + I2C bitbang (`55`/`56`) | `0x34` | Pendiente Fase 4 | Sin soporte en arranque inicial (usa adaptador USB OTG Wi-Fi/Ethernet + teclado/ratón USB) |

> **Consejo práctico de bring-up:** Durante Fase 3 y el inicio de Fase 4, conecta un **hub USB OTG alimentado** con teclado, ratón y adaptador USB-Ethernet/Wi-Fi compatibles con Windows 8.1 RT, ya que ni el táctil Zinitix ni el S-Pen Wacom tienen driver inbox en Windows 8.1 RT.

---

## Solución de problemas comunes y Rollback a Android

### Problemas conocidos de bring-up
* **Pantalla negra tras `fastboot boot`:** Prueba con `uefi-sm-p350-up-debug.img`; si tampoco imprime texto, el bootloader stock puede haber usado un pipe MDP5 distinto (`RGB_0` vs `VIG_0` vs `DMA_0`) o `cont_splash_mem` inactivo. Revisa `PrePi/Pi.c` y `SimpleFbDxe.c`.
* **Reinicio instantáneo antes de llegar a Shell:** Posible violación XPU en TrustZone/TIMA. Verifica que ningún driver acceda a `0x85500000`–`0x867FFFFF`.
* **BSOD `0x0000005C` (`HAL_INITIALIZATION_FAILED`):** Falta `HalExtQCTimer.dll` o `HalExtQCWdogTimer.dll` en `\Windows\System32`, o la firma de prueba no está habilitada (`testsigning on` + `nointegritychecks on`).
* **BSOD `0x000000A5` (`ACPI_BIOS_ERROR`):** Revisa el código de subparámetro en pantalla; compara `Fadt.aslc` / `MadtUp.aslc` / `Dsdt.asl` contra `iasl -d`.
* **BSOD `0x0000007B` (`INACCESSIBLE_BOOT_DEVICE`):** Verifica que `sdbus.sys` o `qcsdhc.sys` esté habilitado al inicio (`Start=0`) y que la partición NTFS de la microSD sea accesible por `SDC2`.

### Volver completamente a Android stock (Rollback)
1. Si solo usaste `lk2nd` en `recovery` y `fastboot boot` para UEFI: simplemente **reinicia normalmente** (mantén `Power` ~10 s) y arrancará tu Android stock sin cambios.
2. Si flasheaste `lk2nd` o UEFI en `boot`/`recovery` y quieres restaurar fábrica:
   * Entra en **Download Mode** (`Power + Vol- + Home`).
   * Flashea tu `boot.img` y `recovery.img` originales con `heimdall flash --BOOT stock-boot.img --RECOVERY stock-recovery.img` o flashea el paquete `AP_*.tar.md5` oficial de Samsung SM-P350 en Odin.
