(() => {
  const SESSION_TOKEN = document.body.dataset.sessionToken || "";
  const TOTAL_STEPS = 6;

  let currentStep = 0;
  let selectedDiskStep2 = null;
  let selectedDiskStep4 = null;
  let lastDisks = [];
  let activeEventSource = null;
  let pendingConfirmCallback = null;
  let browseTargetInput = null;
  let browseMode = "any";
  let browseCurrentPath = "";

  const STEP_META = [
    {
      caption: "Paso 0 · Anfitrión Ubuntu y SHA-256",
      combo: "Instala heimdall/fastboot/wimtools/img2simg y verifica SHA-256 de prebuilt/.",
      highlights: [],
    },
    {
      caption: "Paso 1 · Samsung Download Mode",
      combo: "Combo físico resaltado: mantén Power + Vol− + Home y confirma con Vol+.",
      highlights: ["hw-btn-power", "hw-btn-voldown", "hw-btn-home"],
    },
    {
      caption: "Paso 2 · Respaldo eMMC sin TWRP",
      combo: "Combo físico: enciende con Power + Vol+ + Home para entrar a lk2nd y respaldar boot/efs.",
      highlights: ["hw-btn-power", "hw-btn-volup", "hw-btn-home"],
    },
    {
      caption: "Paso 3 · UEFI RAM + Diagnóstico eMMC",
      combo: "En lk2nd (Power + Vol+ + Home), arranca UEFI en RAM y audita eMMC/GPT sin tocar disco.",
      highlights: ["hw-btn-power", "hw-btn-volup", "hw-btn-home"],
    },
    {
      caption: "Paso 4 · Windows 8.1 RT en eMMC",
      combo: "Despliega Windows 8.1 RT + HAL Qualcomm + BCD nativo directo a cache + userdata vía lk2nd.",
      highlights: ["hw-btn-power", "hw-btn-volup", "hw-btn-home"],
    },
    {
      caption: "Paso 5 · Permanente BOOT y Rollback",
      combo: "Flashea UEFI en BOOT para arranque directo (lk2nd queda siempre en RECOVERY).",
      highlights: ["hw-btn-power", "hw-btn-volup", "hw-btn-home"],
    },
  ];

  // Helpers
  const $ = (sel) => document.querySelector(sel);
  const $$ = (sel) => Array.from(document.querySelectorAll(sel));

  function isDryRun() {
    return $("#dry-run-toggle").checked;
  }

  function setConsoleStatus(state, heading) {
    const dot = $("#console-status-dot");
    dot.className = `status-dot ${state}`;
    $("#console-heading").textContent = heading;
  }

  function appendLog(text) {
    const out = $("#console-output");
    out.textContent += (out.textContent ? "\n" : "") + text;
    out.scrollTop = out.scrollHeight;
  }

  function setStep(idx) {
    currentStep = Math.max(0, Math.min(TOTAL_STEPS - 1, idx));
    $$(".step-item").forEach((b) => b.classList.toggle("active", Number(b.dataset.step) === currentStep));
    $$(".step-panel").forEach((p, i) => p.classList.toggle("active", i === currentStep));
    $$(".screen-view").forEach((g, i) => g.classList.toggle("active", i === currentStep));

    const meta = STEP_META[currentStep];
    $("#stage-caption").textContent = meta.caption;
    $("#combo-banner").textContent = meta.combo;
    $$(".hw-control").forEach((el) => el.classList.toggle("highlight", meta.highlights.includes(el.id)));

    $("#btn-prev").disabled = currentStep === 0;
    $("#btn-next").disabled = currentStep === TOTAL_STEPS - 1;
    $("#step-counter").textContent = `Paso ${currentStep + 1} de ${TOTAL_STEPS}`;

    if (currentStep === 2 || currentStep === 4) {
      refreshDisks();
    }
  }

  async function fetchJson(url, opts) {
    const res = await fetch(url, opts);
    const text = await res.text();
    let parsed = null;
    try {
      parsed = text ? JSON.parse(text) : {};
    } catch {
      parsed = { error: text.slice(0, 220) || `HTTP ${res.status}` };
    }
    if (!res.ok) {
      throw new Error(parsed.error || `HTTP ${res.status}`);
    }
    return parsed;
  }

  function renderBackups(backups) {
    const list = $("#backup-list-2");
    const sel = $("#sel-restore-backup");
    const btnRestore = $("#btn-restore-boot");
    if (!backups || !backups.length) {
      if (list) {
        list.innerHTML = `<div class="backup-row"><span>Aún no hay respaldos guardados en backups/.</span></div>`;
      }
      if (sel) {
        sel.innerHTML = `<option value="">Sin respaldos con boot.img todavía</option>`;
      }
      if (btnRestore) btnRestore.disabled = !isDryRun();
      return;
    }

    if (list) {
      list.innerHTML = backups
        .map(
          (b) =>
            `<div class="backup-row"><strong>${b.name}</strong><span>${b.files.join(", ")}</span></div>`
        )
        .join("");
    }
    if (sel) {
      const prev = sel.value;
      const withBoot = backups.filter((b) => b.has_boot);
      if (!withBoot.length) {
        sel.innerHTML = `<option value="">Ningún respaldo contiene boot.img</option>`;
        if (btnRestore) btnRestore.disabled = !isDryRun();
      } else {
        sel.innerHTML = withBoot
          .map((b) => `<option value="${b.name}">${b.name} (${b.files.length} imgs)</option>`)
          .join("");
        if (prev && withBoot.some((b) => b.name === prev)) sel.value = prev;
        if (btnRestore) btnRestore.disabled = false;
      }
    }
  }

  // Polling de estado USB, herramientas y respaldos
  async function refreshStatus() {
    try {
      const data = await fetchJson("/api/status");

      // USB pill + cable color
      const pill = $("#usb-pill");
      pill.className = `usb-pill mode-${data.usb.mode}`;
      $("#usb-label").textContent = data.usb.label;
      pill.title = data.usb.detail || "";
      const cable = $("#usb-cable-line");
      if (cable) {
        cable.setAttribute(
          "stroke",
          data.usb.mode === "fastboot"
            ? "#10b981"
            : data.usb.mode === "download"
            ? "#38bdf8"
            : data.usb.mode === "edl"
            ? "#ef4444"
            : "#334155"
        );
      }

      // Tools badges
      const box = $("#tools-badges");
      const bins = data.tools.bins || {};
      const keys = ["heimdall", "fastboot", "sgdisk", "mkfs.vfat", "mkfs.ntfs", "wimapply", "img2simg"];
      box.innerHTML =
        keys
          .map((k) => `<span class="tool-badge ${bins[k] ? "ok" : "miss"}">${bins[k] ? "✓" : "✗"} ${k}</span>`)
          .join("") +
        `<span class="tool-badge ${data.tools.udev_installed ? "ok" : "miss"}">${
          data.tools.udev_installed ? "✓" : "✗"
        } udev-p350</span>`;

      if (data.artifacts && data.artifacts.dir) {
        $("#artifact-dir-label").textContent = data.artifacts.dir;
      }
      renderBackups(data.backups || []);
    } catch {
      // Silenciar fallo transitorio si el servidor se está cerrando
    }
  }

  async function refreshDisks() {
    try {
      const data = await fetchJson("/api/disks");
      lastDisks = data.disks || [];
      renderDiskList("#disk-list-2", 2);
      renderDiskList("#disk-list-4", 4);
    } catch (err) {
      appendLog(`[ERROR] No se pudieron listar discos: ${err.message || err}`);
    }
  }

  function renderDiskList(containerSel, stepNum) {
    const container = $(containerSel);
    if (!container) return;
    const currentSel = stepNum === 2 ? selectedDiskStep2 : selectedDiskStep4;
    if (!lastDisks.length) {
      container.innerHTML = `
        <div class="empty-disks">
          No se detectaron tarjetas microSD / unidades USB extraíbles.<br/>
          Inserta tu microSD en el lector y pulsa <strong>Refrescar</strong>.<br/>
          <small>(En modo <strong>Simulación</strong> puedes probar con un disco virtual <code>/dev/sdb</code>.)</small>
        </div>`;
      if (isDryRun()) {
        const fakeBtn = document.createElement("button");
        fakeBtn.className = "btn-mini";
        fakeBtn.style.marginTop = "8px";
        fakeBtn.textContent = "Usar /dev/sdb simulado (Dry-Run)";
        fakeBtn.onclick = () => {
          lastDisks = [
            {
              name: "sdb",
              path: "/dev/sdb",
              size_human: "32.0 GB",
              model: "microSD Simulada (Dry-Run)",
              tran: "usb",
              mounts: [],
            },
          ];
          renderDiskList("#disk-list-2", 2);
          renderDiskList("#disk-list-4", 4);
        };
        container.querySelector(".empty-disks").appendChild(document.createElement("br"));
        container.querySelector(".empty-disks").appendChild(fakeBtn);
      }
      updateDiskActionButtons();
      return;
    }

    container.innerHTML = "";
    lastDisks.forEach((d) => {
      const card = document.createElement("div");
      card.className = `disk-card ${currentSel && currentSel.path === d.path ? "selected" : ""}`;
      const mounts = d.mounts && d.mounts.length ? `Montado: ${d.mounts.join(", ")}` : "Sin montar";
      card.innerHTML = `
        <div><span class="disk-path">${d.path}</span><span class="disk-size">${d.size_human}</span></div>
        <div class="disk-meta">${d.model} · ${(d.tran || "usb").toUpperCase()}</div>
        <div class="disk-meta">${mounts}</div>
      `;
      card.onclick = () => {
        if (stepNum === 2) selectedDiskStep2 = d;
        else selectedDiskStep4 = d;
        renderDiskList(containerSel, stepNum);
      };
      container.appendChild(card);
    });
    updateDiskActionButtons();
  }

  function updateDiskActionButtons() {
    if ($("#btn-write-esp")) $("#btn-write-esp").disabled = !selectedDiskStep2;
    if ($("#btn-prepare-winrt")) $("#btn-prepare-winrt").disabled = !selectedDiskStep4;
  }

  // Ejecución con streaming SSE
  async function runAction(action, params = {}) {
    if (activeEventSource) {
      activeEventSource.close();
      activeEventSource = null;
    }

    setConsoleStatus("running", `Ejecutando ${action}${isDryRun() ? " (SIMULACIÓN)" : ""}...`);
    appendLog(`\n=== [${new Date().toLocaleTimeString()}] Acción: ${action}${isDryRun() ? " (DRY-RUN)" : ""} ===`);

    try {
      const data = await fetchJson("/api/run", {
        method: "POST",
        headers: {
          "Content-Type": "application/json",
          "X-Session-Token": SESSION_TOKEN,
        },
        body: JSON.stringify({ action, params, dry_run: isDryRun() }),
      });

      setConsoleStatus("running", data.title);
      const es = new EventSource(`/api/stream/${data.job_id}`);
      activeEventSource = es;

      es.onmessage = (ev) => {
        const msg = JSON.parse(ev.data);
        if (msg.line !== undefined) appendLog(msg.line);
      };

      es.addEventListener("done", (ev) => {
        const done = JSON.parse(ev.data);
        es.close();
        activeEventSource = null;
        if (done.status === "done") {
          setConsoleStatus("done", `Completado: ${data.title}`);
        } else {
          setConsoleStatus("error", `Error (código ${done.returncode}): ${data.title}`);
        }
        refreshStatus();
        refreshDisks();
      });

      es.onerror = () => {
        es.close();
        activeEventSource = null;
      };
    } catch (err) {
      setConsoleStatus("error", "Error al ejecutar acción");
      appendLog(`[ERROR] ${err.message || err}`);
    }
  }

  // Modal de confirmación destructiva genérico (microSD, eMMC, BOOT, RESTORE)
  function openConfirmTokenModal(targetBoxText, expectedToken, title, desc, onConfirm) {
    $("#confirm-title").textContent = title;
    $("#confirm-desc").textContent = desc;
    $("#confirm-target-box").textContent = targetBoxText;
    $("#confirm-expected").textContent = expectedToken;
    const inp = $("#confirm-input");
    inp.value = "";
    inp.placeholder = `Escribe ${expectedToken}...`;
    $("#confirm-ok").disabled = true;
    pendingConfirmCallback = () => onConfirm(expectedToken);
    $("#confirm-modal").classList.remove("hidden");
    inp.focus();
  }

  function openConfirmModal(disk, title, desc, onConfirm) {
    openConfirmTokenModal(
      `${disk.path} — ${disk.model} (${disk.size_human})`,
      disk.name,
      title,
      desc,
      onConfirm
    );
  }

  $("#confirm-input").addEventListener("input", () => {
    const expected = $("#confirm-expected").textContent;
    $("#confirm-ok").disabled = $("#confirm-input").value.trim() !== expected;
  });

  $("#confirm-cancel").onclick = () => {
    $("#confirm-modal").classList.add("hidden");
    pendingConfirmCallback = null;
  };

  $("#confirm-ok").onclick = () => {
    const cb = pendingConfirmCallback;
    $("#confirm-modal").classList.add("hidden");
    pendingConfirmCallback = null;
    if (cb) cb();
  };

  // Navegador de archivos/carpetas
  async function loadBrowse(path) {
    const list = $("#browse-entries");
    try {
      const data = await fetchJson(`/api/browse?path=${encodeURIComponent(path)}&mode=${encodeURIComponent(browseMode)}`);
      browseCurrentPath = data.path;
      $("#browse-path").value = data.path;
      $("#browse-up").onclick = () => loadBrowse(data.parent);

      if (data.error) {
        list.innerHTML = `<div class="browse-row">${data.error}</div>`;
        return;
      }
      if (!data.entries.length) {
        list.innerHTML = `<div class="browse-row">Carpeta vacía (o sin archivos compatibles).</div>`;
        return;
      }
      list.innerHTML = "";
      data.entries.forEach((e) => {
        const row = document.createElement("div");
        row.className = "browse-row";
        const sizeStr = e.is_dir ? "DIR" : `${(e.size / (1024 * 1024)).toFixed(1)} MB`;
        row.innerHTML = `<span>${e.is_dir ? "📁" : "💿"} ${e.name}</span><span class="b-size">${sizeStr}</span>`;
        row.onclick = () => {
          if (e.is_dir) {
            loadBrowse(e.path);
          } else {
            if (browseTargetInput) $(`#${browseTargetInput}`).value = e.path;
            $("#browse-modal").classList.add("hidden");
          }
        };
        list.appendChild(row);
      });
    } catch (err) {
      list.innerHTML = `<div class="browse-row">Error al explorar: ${err.message || err}</div>`;
    }
  }

  $$("[data-browse-target]").forEach((btn) => {
    btn.onclick = () => {
      browseTargetInput = btn.dataset.browseTarget;
      browseMode = btn.dataset.browseMode || "any";
      const titles = {
        dir: "Seleccionar carpeta en Ubuntu",
        ffu: "Seleccionar archivo .ffu / .img o carpeta MainOS",
        wim: "Seleccionar imagen ISO / WIM / ESD",
      };
      $("#browse-title").textContent = titles[browseMode] || "Seleccionar archivo o carpeta";
      $("#browse-select-dir").classList.toggle("hidden", browseMode !== "dir" && browseMode !== "ffu");
      $("#browse-modal").classList.remove("hidden");
      const curVal = $(`#${browseTargetInput}`).value.trim();
      loadBrowse(curVal || "");
    };
  });

  $("#browse-select-dir").onclick = () => {
    if (browseTargetInput && browseCurrentPath) {
      $(`#${browseTargetInput}`).value = browseCurrentPath;
    }
    $("#browse-modal").classList.add("hidden");
  };

  $("#browse-close").onclick = () => $("#browse-modal").classList.add("hidden");

  // Tabs eMMC vs microSD en Paso 4
  $$("[data-deploy-tab]").forEach((btn) => {
    btn.onclick = () => {
      const target = btn.dataset.deployTab;
      $$("[data-deploy-tab]").forEach((b) => b.classList.toggle("active", b === btn));
      $("#tab-emmc").classList.toggle("active", target === "emmc");
      $("#tab-sd").classList.toggle("active", target === "sd");
      if (target === "sd") refreshDisks();
    };
  });

  // Eventos de navegación y tarjetas
  $$(".step-item").forEach((b) => (b.onclick = () => setStep(Number(b.dataset.step))));
  $("#btn-prev").onclick = () => setStep(currentStep - 1);
  $("#btn-next").onclick = () => setStep(currentStep + 1);
  $("#btn-refresh").onclick = () => {
    refreshStatus();
    refreshDisks();
  };
  $("#dry-run-toggle").onchange = () => {
    appendLog(
      isDryRun()
        ? "[INFO] Modo Simulación (Dry-Run) ACTIVADO — ningún comando modificará la SM-P350 ni discos reales."
        : "[INFO] Modo Real ACTIVADO — las acciones ejecutarán comandos reales sobre tu hardware."
    );
    refreshStatus();
    refreshDisks();
  };

  // Radio / Variant visual selection
  $$('input[name="lk2nd-part"]').forEach((r) => {
    r.onchange = () => {
      $$(".radio-card").forEach((c) => c.classList.toggle("selected", c.querySelector("input").checked));
    };
  });
  $$('input[name="uefi-variant"]').forEach((r) => {
    r.onchange = () => {
      $$(".variant-card").forEach((c) => c.classList.toggle("selected", c.querySelector("input").checked));
    };
  });

  // Botones de acción por fase
  $("#btn-setup-host").onclick = () =>
    runAction("setup_host", { with_build_deps: $("#chk-build-deps").checked });

  $("#btn-verify-sha").onclick = async () => {
    const box = $("#sha-results");
    box.textContent = "Calculando hashes SHA-256...";
    try {
      const data = await fetchJson("/api/verify");
      box.innerHTML =
        `<div class="${data.ok ? "sha-ok" : "sha-fail"}" style="margin-bottom:4px;font-weight:700;">` +
        (data.ok ? `✓ Todos los archivos (${data.results.length}) íntegros` : "✗ Se detectaron errores de hash") +
        `</div>` +
        data.results
          .map((r) => `<div class="${r.ok ? "sha-ok" : "sha-fail"}">${r.ok ? "✓" : "✗"} ${r.file}</div>`)
          .join("");
      appendLog(`[SHA-256] Verificación en ${data.dir}: ${data.ok ? "OK" : "FALLO"} (${data.results.length} archivos).`);
    } catch (err) {
      box.innerHTML = `<div class="sha-fail">✗ ${err.message || err}</div>`;
      appendLog(`[ERROR] Verificación SHA-256 falló: ${err.message || err}`);
    }
  };

  $("#btn-heimdall-detect").onclick = () => runAction("heimdall_detect");

  $("#btn-flash-lk2nd").onclick = () => {
    const part = $('input[name="lk2nd-part"]:checked').value;
    runAction("flash_lk2nd", { partition: part });
  };

  $("#btn-emmc-partitions").onclick = () => runAction("emmc_partitions");
  $("#btn-backup-emmc").onclick = () => runAction("backup_emmc");

  $("#btn-reload-disks-2").onclick = refreshDisks;
  $("#btn-reload-disks-4").onclick = refreshDisks;

  $("#btn-write-esp").onclick = () => {
    if (!selectedDiskStep2) return;
    openConfirmModal(
      selectedDiskStep2,
      "Grabar imagen ESP de diagnóstico (64 MB)",
      "Esto sobrescribirá la tabla de particiones de la microSD seleccionada con sm-p350-esp-test.img.",
      (confirm) => runAction("write_esp_test", { device: selectedDiskStep2.path, confirm })
    );
  };

  $("#btn-fastboot-check").onclick = () => runAction("fastboot_check");

  $("#btn-boot-uefi").onclick = () => {
    const variant = $('input[name="uefi-variant"]:checked').value;
    runAction("fastboot_boot_uefi", { variant });
  };

  $("#btn-inspect-ffu").onclick = () => {
    const src = $("#inp-mainos").value.trim();
    if (!src) {
      appendLog("[WARN] Selecciona primero un archivo .ffu (ej. RM1066_...ffu) para inspeccionar.");
      return;
    }
    runAction("inspect_ffu", { ffu_path: src });
  };

  $("#btn-extract-hal").onclick = () => {
    const mainos = $("#inp-mainos").value.trim();
    if (!mainos) {
      appendLog("[WARN] Selecciona un archivo .ffu (ej. RM-1066 / DB410c), una imagen .img o una carpeta MainOS.");
      return;
    }
    runAction("extract_hal", { mainos_dir: mainos });
    if (!$("#inp-emmc-hal").value.trim()) {
      $("#inp-emmc-hal").value = "./extracted_apq8016/hal_ext";
    }
    if (!$("#inp-hal-dir").value.trim()) {
      $("#inp-hal-dir").value = "./extracted_apq8016/hal_ext";
    }
  };

  $("#btn-install-emmc").onclick = () => {
    const src = $("#inp-emmc-src").value.trim();
    if (!src) {
      appendLog("[WARN] Indica primero tu imagen Windows 8.1 RT ARM32 (.iso, .wim o .esd).");
      return;
    }
    const espPart = $("#sel-emmc-esp").value;
    const winPart = $("#sel-emmc-win").value;
    const smp = $("#sel-emmc-profile").value === "smp";
    const buildOnly = $("#chk-emmc-build-only").checked;
    const bootTest = $("#chk-emmc-boot-test").checked;
    const payload = {
      source_path: src,
      wim_index: $("#inp-emmc-idx").value || "1",
      hal_dir: $("#inp-emmc-hal").value.trim(),
      smp,
      build_only: buildOnly,
      boot_test: bootTest,
      esp_part: espPart,
      win_part: winPart,
    };

    if (buildOnly || isDryRun()) {
      runAction("install_winrt_emmc", { ...payload, confirm: "EMMC" });
      return;
    }

    openConfirmTokenModal(
      `eMMC interna SM-P350 → ${espPart} (ESP FAT32 + BCD) + ${winPart} (NTFS Windows 8.1 RT)`,
      "EMMC",
      "Instalar Windows 8.1 RT directo en la eMMC interna",
      `Se sobrescribirán las particiones '${espPart}' y '${winPart}' de tu SM-P350 vía lk2nd. sbl1/aboot/tz/efs/recovery/boot permanecen intactos.`,
      (confirm) => runAction("install_winrt_emmc", { ...payload, confirm })
    );
  };

  $("#btn-prepare-winrt").onclick = () => {
    if (!selectedDiskStep4) return;
    const wim = $("#inp-wim").value.trim();
    if (!wim) {
      appendLog("[WARN] Indica primero la ruta a tu archivo Windows 8.1 RT ARM32 (.wim).");
      return;
    }
    openConfirmModal(
      selectedDiskStep4,
      "Formatear microSD y desplegar Windows 8.1 RT ARM32",
      "Se borrará por completo la microSD seleccionada, se creará GPT (256 MiB FAT32 + NTFS) y se aplicará tu imagen WIM.",
      (confirm) =>
        runAction("prepare_winrt_sd", {
          device: selectedDiskStep4.path,
          confirm,
          wim_path: wim,
          wim_index: $("#inp-wim-index").value || "1",
          hal_dir: $("#inp-hal-dir").value.trim(),
        })
    );
  };

  $("#btn-test-ram-perm").onclick = () => {
    const variant = $("#sel-perm-variant").value;
    runAction("fastboot_boot_uefi", { variant });
  };

  $("#btn-flash-uefi-boot").onclick = () => {
    const variant = $("#sel-perm-variant").value;
    if (isDryRun()) {
      runAction("flash_uefi_boot", { variant, confirm: "BOOT" });
      return;
    }
    openConfirmTokenModal(
      `Partición BOOT de SM-P350 ← uefi-sm-p350-${variant}.img (RECOVERY/lk2nd queda intacto)`,
      "BOOT",
      "Hacer permanente el arranque UEFI en BOOT",
      "Al encender normalmente la tablet arrancará UEFI → Windows 8.1 RT en eMMC. Siempre podrás entrar a lk2nd con Power + Vol+ + Home y restaurar boot.img.",
      (confirm) => runAction("flash_uefi_boot", { variant, confirm })
    );
  };

  $("#btn-restore-boot").onclick = () => {
    const backupName = $("#sel-restore-backup").value || (isDryRun() ? "sm-p350-simulado" : "");
    if (!backupName) {
      appendLog("[WARN] No hay ningún respaldo con boot.img en backups/.");
      return;
    }
    if (isDryRun()) {
      runAction("restore_boot_backup", { backup_name: backupName, confirm: "RESTORE" });
      return;
    }
    openConfirmTokenModal(
      `Partición BOOT ← backups/${backupName}/boot.img`,
      "RESTORE",
      "Restaurar Android boot.img original",
      "Se flasheará tu boot.img respaldado de vuelta a BOOT vía lk2nd para volver a arrancar Android.",
      (confirm) => runAction("restore_boot_backup", { backup_name: backupName, confirm })
    );
  };

  // Consola controles y cierre limpio
  $("#btn-clear-log").onclick = () => ($("#console-output").textContent = "");
  $("#btn-copy-log").onclick = async () => {
    try {
      await navigator.clipboard.writeText($("#console-output").textContent);
      appendLog("[INFO] Log copiado al portapapeles.");
    } catch {
      appendLog("[WARN] No se pudo copiar automáticamente al portapapeles.");
    }
  };

  $("#btn-quit").onclick = async () => {
    try {
      await fetch("/api/shutdown", {
        method: "POST",
        headers: { "X-Session-Token": SESSION_TOKEN },
      });
    } catch {}
    document.body.innerHTML =
      '<div style="display:grid;place-items:center;height:100vh;color:#94a3b8;font-family:sans-serif;text-align:center;"><div><h2 style="color:#00b7f1;">WinRT SM-P350 Studio cerrado</h2><p>Ya puedes cerrar esta ventana.</p></div></div>';
  };

  // Inicialización
  setStep(0);
  refreshStatus();
  setInterval(refreshStatus, 2500);
})();
