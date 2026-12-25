(() => {
  "use strict";

  const state = {
    bootstrap: null,
    experience: "guided", // "guided" | "expert"
    wizStep: 1,
    selectedScenario: "compact_display",
    activePresetKey: "product:env_display_node",
    savedDraft: null,
    persistedDraftJson: null,
    draftStorageOk: true,
    pendingPersist: null,
    pendingAdopt: null,
    layout: {
      sidebarVisible: true,
      summaryVisible: true,
      consoleVisible: false, // Clean initial view; opens on toggle or when build/validate starts
      consoleMaximized: false,
      zenMode: false,
      preZenSnapshot: null,
      sidebarWidth: 416,
      consoleHeight: 185,
      collapsedSections: new Set(),
      userToggledSbGroups: new Map(), // owner -> boolean (true = collapsed)
    },
    dagView: {
      mode: "read", // "read" | "fit" | "manual"
      scale: 1.0,
      lastNaturalW: 1080,
      lastNaturalH: 480,
    },
    draft: {
      mode: "product",
      board: "rymcu_esp32s3_devkitc_1",
      product: "env_display_node",
      profile: "hybrid-aiot",
      device_name: "RodakOS Env Display Node",
      product_key: "rymcu-esp32s3-env-display-node",
      amend_dir: "",
      sources: ["main/app_main.cc"],
      extra_component_dirs: [],
      requires: [],
      extra_kconfig_lines: [],
      features: ["iot_kit", "ui"],
      capabilities: {
        status_led: true,
        temp_humidity_sensor: true,
        board_buttons: true,
        compact_display: true,
        battery: false,
        relay_actuator: false,
      },
      stage_b: {},
      module_spec: { flash_mb: 4, psram_mode: "none" },
      peripherals: null,
      peripherals_dirty: false,
    },
    evaluation: null,
    reviewing: false,
    evaluating: false,
    portEdited: false,
    evaluationVersion: 0,
    currentArtifact: null,
    serialPorts: [],
    flashConfig: {
      port: "",
      flashMode: "PreserveNvs",
      verifyBoot: true,
    },
    selectedDagNodeId: null,
    activeView: "dag",
    eventSource: null,
    lastLogSeq: 0,
    jobRunning: false,
    lastJobState: "idle",
  };

  const GUIDED_SCENARIOS = [
    {
      id: "minimal_sensor",
      icon: "🌡️",
      title: "极简传感器 / 继电器控制节点",
      desc: "采集温湿度、控制 GPIO 继电器与状态灯，零图形库开销（~1.4 MiB），适配全部 4MB 开发板。",
      tags: ["4MB 轻松装入", "支持 ESP32 / C3 / S3", "低内存占用"],
      recommendedBoards: ["rymcu_esp32c3_devkitm_1", "rymcu_esp32_devkitc", "rymcu_esp32s3_devkitc_1"],
      applyDraft: () => ({
        mode: "ephemeral",
        board: "rymcu_esp32c3_devkitm_1",
        product: "smart_sensor_node",
        profile: "headless-aiot",
        device_name: "RodakOS Smart Sensor Node",
        product_key: "rodakos-smart-sensor-node",
        features: ["iot_kit"],
        capabilities: {
          status_led: true,
          temp_humidity_sensor: true,
          board_buttons: true,
          compact_display: false,
          battery: false,
          relay_actuator: true,
        },
        stage_b: {
          CONFIG_RODAKOS_IOT_DRIVER_SSD1306: false,
          CONFIG_RODAKOS_IOT_DRIVER_RELAY: true,
          CONFIG_RODAKOS_IOT_ACTUATOR_HUB: true,
          CONFIG_RODAKOS_IOT_STATUS_LED: true,
        },
        module_spec: { flash_mb: 4, psram_mode: "none" },
        peripherals: {
          i2c_bus: { override_pins: false, port: 0, sda: 4, scl: 5, enable_internal_pullup: true },
          display: { kind: "none" },
          buttons: [],
          relays: [{ name: "relay_1", pin: 3, active_high: true, initial_on: false }],
          rgb_override: { enabled: false, pin: 8, max_leds: 1 },
          custom_gpios: [],
        },
        peripherals_dirty: true,
      }),
    },
    {
      id: "compact_display",
      icon: "🖥️",
      title: "紧凑小屏智能监控节点",
      desc: "集成跨芯片 LVGL 9.3 彩屏界面与温湿度传感，自动裁剪大字库、图标字库与闲置执行器路由以装入 4MB 闪存。",
      tags: ["LVGL 9.3 彩屏", "支持 ESP32 / C3 / S3", "4MB 闪存瘦身"],
      recommendedBoards: ["rymcu_esp32s3_devkitc_1", "rymcu_esp32_devkitc", "rymcu_esp32c3_devkitm_1"],
      applyDraft: () => ({
        mode: "ephemeral",
        board: "rymcu_esp32s3_devkitc_1",
        product: "compact_display_node",
        profile: "hybrid-aiot",
        device_name: "RodakOS Compact Display Node",
        product_key: "rodakos-compact-display-node",
        features: ["iot_kit", "ui"],
        capabilities: {
          status_led: true,
          temp_humidity_sensor: true,
          board_buttons: true,
          compact_display: true,
          battery: false,
          relay_actuator: false,
        },
        stage_b: {
          CONFIG_IOT_PLACEHOLDER: undefined,
          CONFIG_RODAKOS_UI_CJK_FONT: false,
          CONFIG_RODAKOS_UI_LUNAR_FONT: false,
          CONFIG_RODAKOS_UI_BOOT_LOGO_FONT: false,
          CONFIG_RODAKOS_UI_ICON_FONT: false,
          CONFIG_RODAKOS_UI_LARGE_ICON_FONT: false,
          CONFIG_RODAKOS_IOT_DRIVER_SSD1306: false,
          CONFIG_RODAKOS_IOT_DRIVER_RELAY: false,
          CONFIG_RODAKOS_IOT_ACTUATOR_HUB: false,
          CONFIG_RODAKOS_IOT_STATUS_LED: true,
          CONFIG_COMPILER_OPTIMIZATION_SIZE: true,
        },
        module_spec: { flash_mb: 4, psram_mode: "none" },
        peripherals: {
          i2c_bus: { override_pins: false, port: 0, sda: 8, scl: 9, enable_internal_pullup: true },
          display: {
            kind: "spi_lcd",
            spi_lcd: {
              spi_host: "SPI3_HOST",
              width: 240,
              height: 240,
              mosi: 11,
              sclk: 12,
              cs: 10,
              dc: 13,
              rst: 14,
              pclk_mhz: 40,
              invert_color: true,
              mirror_x: false,
              mirror_y: false,
              swap_xy: false,
              backlight_enabled: true,
              backlight_pin: 15,
              backlight_percent: 85,
              backlight_invert: false,
            },
          },
          buttons: [],
          relays: [],
          rgb_override: { enabled: false, pin: 38, max_leds: 1 },
          custom_gpios: [],
        },
        peripherals_dirty: true,
      }),
    },
    {
      id: "desktop_apps",
      icon: "📱",
      title: "触控手机桌面终端 (Phone OS)",
      desc: "启用跨芯片桌面 Shell、锁屏、控制中心与 14 款可独立裁剪的内置应用（默认剔除重型语音模型与摄像头）。",
      tags: ["手机桌面 Shell", "14 款自选 App", "ESP32 / C3 / S3"],
      recommendedBoards: ["rymcu_bigsmart", "rymcu_esp32s3_devkitc_1"],
      applyDraft: () => ({
        mode: "ephemeral",
        board: "rymcu_esp32s3_devkitc_1",
        product: "lite_phone_terminal",
        profile: "phone-os",
        device_name: "RodakOS Lite Phone Terminal",
        product_key: "rodakos-lite-phone",
        features: ["ui", "apps"],
        capabilities: {
          status_led: false,
          temp_humidity_sensor: false,
          board_buttons: true,
          compact_display: false,
          battery: false,
          relay_actuator: false,
        },
        stage_b: {
          CONFIG_RODAKOS_UI_LUNAR_FONT: false,
          CONFIG_RODAKOS_UI_BOOT_LOGO_FONT: false,
          CONFIG_SPIRAM: true,
          CONFIG_SPIRAM_MODE_OCT: false,
        },
        module_spec: { flash_mb: 8, psram_mode: "quad" },
      }),
    },
    {
      id: "flagship_voice_media",
      icon: "🎙️",
      title: "AI 语音与多媒体旗舰终端",
      desc: "完整启用“你好达克”本地唤醒、实时语音对话、相机扫码拍照、WebRTC 远程图传与 16 款桌面应用。",
      tags: ["本地语音唤醒", "相机 + WebRTC", "16MB BigSmart"],
      recommendedBoards: ["rymcu_bigsmart"],
      applyDraft: () => ({
        mode: "board",
        board: "rymcu_bigsmart",
        product: "rymcu_bigsmart",
        profile: "phone-os",
        device_name: "RodakOS RYMCU BigSmart",
        product_key: "rymcu-bigsmart",
        features: [
          "storage", "usb_msc", "jpeg_alloc", "ui", "appearance",
          "motion", "audio", "voice", "camera", "rtc", "apps",
        ],
        capabilities: { battery: true },
        stage_b: {},
        module_spec: { flash_mb: 16, psram_mode: "octal" },
      }),
    },
  ];

  // Plain-language functional cards for Wizard Step 2 (hides internal linker shims like jpeg_alloc)
  const WIZARD_USER_FEATURES = [
    {
      id: "iot_kit",
      title: "温湿度传感、继电器与 OLED",
      desc: "接入 AHT20/SHT3x 传感器、GPIO 继电器开关、状态灯或单色 SSD1306 小屏。",
      autoDepsText: "独立轻量模块",
    },
    {
      id: "ui",
      title: "LVGL 图形界面引擎",
      desc: "用于驱动 SPI 彩屏、主题排版与自定义字体渲染。",
      autoDepsText: "全芯片通用 (ESP32 / C3 / S3)",
    },
    {
      id: "apps",
      title: "手机桌面与内置应用集",
      desc: "提供多页桌面、锁屏、控制中心，并可在下方独立开关 14 款内置应用。",
      autoDepsText: "全芯片通用 · 自动启用 LVGL",
    },
    {
      id: "storage",
      title: "SD 卡存储与网页文件管理",
      desc: "支持读写 SD 卡媒体文件、网页传文件及 SD 卡暂存 OTA（均可细粒度裁剪）。",
      autoDepsText: "全芯片通用",
    },
    {
      id: "usb_msc",
      title: "开机 U 盘导出模式",
      desc: "重启进入早期 TinyUSB 大容量存储模式，通过数据线直接读写 SD 卡。",
      autoDepsText: "自动启用: SD 卡存储",
    },
    {
      id: "audio",
      title: "音频编解码与音乐/录音",
      desc: "驱动 ES8311/ES7210 音频芯片，WAV/MP3 播放器与麦克风录音可独立裁剪。",
      autoDepsText: "需 ESP32-S3 + PSRAM",
    },
    {
      id: "voice",
      title: "本地唤醒词与实时 AI 语音",
      desc: "支持 ~2.1MB MultiNet 本地唤醒模型（可关闭省空间）与 Opus 实时语音对话。",
      autoDepsText: "自动启用: 音频编解码",
    },
    {
      id: "camera",
      title: "摄像头拍照与二维码配网",
      desc: "支持 DVP 摄像头预览抓拍，二维码配网与光学标定服务可按需裁剪。",
      autoDepsText: "自动启用: JPEG 内存池 (无需音频)",
    },
    {
      id: "rtc",
      title: "WebRTC 远程屏幕/相机流",
      desc: "通过云端信令建立点对点远程屏幕共享控制或远程摄像头实时查看。",
      autoDepsText: "自动启用: 屏幕或摄像头编码链",
    },
    {
      id: "appearance",
      title: "签名主题包与开机动画",
      desc: "支持从 SD 卡加载经过发布者签名的壁纸、配色与开机动画资源。",
      autoDepsText: "支持 ESP32 / ESP32-S3 · 自动启用 LVGL",
    },
    {
      id: "motion",
      title: "六轴陀螺仪姿态传感",
      desc: "后台采集 QMI8658 六轴加速度与姿态角，供水平仪等应用使用。",
      autoDepsText: "全芯片通用 · 自动启用 LVGL",
    },
  ];

  const BOARD_FRIENDLY_DESC = {
    rymcu_bigsmart: "旗舰 16MB 闪存 + 8MB PSRAM · 自带触控屏/音频/相机/电池 ADC",
    rymcu_esp32s3_devkitc_1: "通用 ESP32-S3 双核 · 4MB A/B 分区 · 支持扩展全部多媒体与彩屏模块",
    rymcu_esp32_devkitc: "经典 ESP32 双核 · 4MB A/B 分区 · 支持传感/继电器/OLED/SD 存储与紧凑 LVGL 彩屏",
    rymcu_esp32c3_devkitm_1: "高性价比 ESP32-C3 (RISC-V) · 4MB A/B 分区 · 支持极简传感/开关与紧凑 SPI2 彩屏",
  };

  const $ = (id) => document.getElementById(id);

  function formatBytes(bytes) {
    const abs = Math.abs(Number(bytes) || 0);
    const sign = bytes < 0 ? "-" : "";
    if (abs >= 1024 * 1024) {
      return `${sign}${(abs / (1024 * 1024)).toFixed(2)} MiB`;
    }
    if (abs >= 1024) {
      return `${sign}${Math.round(abs / 1024)} KiB`;
    }
    return `${sign}${abs} B`;
  }

  function escapeHtml(str) {
    return String(str ?? "")
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;");
  }

  function truncateMiddle(str, maxLen) {
    const s = String(str ?? "");
    if (s.length <= maxLen) return s;
    const keep = Math.max(4, Math.floor((maxLen - 1) / 2));
    return s.slice(0, keep + 2) + "…" + s.slice(-(keep - 1));
  }

  function isStageAChipBlocked(meta, chip) {
    if (!meta) return false;
    if (meta.chip_only && meta.chip_only !== chip) return true;
    if (
      Array.isArray(meta.chips_allowed) &&
      meta.chips_allowed.length > 0 &&
      !meta.chips_allowed.includes(chip)
    ) {
      return true;
    }
    return false;
  }

  function formatStageAChipRestriction(meta) {
    if (!meta) return "";
    if (meta.chip_only) return meta.chip_only;
    if (Array.isArray(meta.chips_allowed) && meta.chips_allowed.length > 0) {
      return meta.chips_allowed.join("/");
    }
    return "";
  }

  function defaultSpiLcdForChip(chip) {
    if (chip === "esp32c3") {
      return {
        spi_host: "SPI2_HOST",
        width: 240,
        height: 240,
        mosi: 7,
        sclk: 6,
        cs: 10,
        dc: 2,
        rst: 3,
        pclk_mhz: 40,
        invert_color: true,
        mirror_x: false,
        mirror_y: false,
        swap_xy: false,
        backlight_enabled: true,
        backlight_pin: 1,
        backlight_percent: 85,
        backlight_invert: false,
      };
    }
    if (chip === "esp32") {
      return {
        spi_host: "SPI3_HOST",
        width: 240,
        height: 240,
        mosi: 23,
        sclk: 18,
        cs: 5,
        dc: 19,
        rst: 4,
        pclk_mhz: 40,
        invert_color: true,
        mirror_x: false,
        mirror_y: false,
        swap_xy: false,
        backlight_enabled: true,
        backlight_pin: 25,
        backlight_percent: 85,
        backlight_invert: false,
      };
    }
    return {
      spi_host: "SPI3_HOST",
      width: 240,
      height: 240,
      mosi: 11,
      sclk: 12,
      cs: 10,
      dc: 13,
      rst: 14,
      pclk_mhz: 40,
      invert_color: true,
      mirror_x: false,
      mirror_y: false,
      swap_xy: false,
      backlight_enabled: true,
      backlight_pin: 15,
      backlight_percent: 85,
      backlight_invert: false,
    };
  }

  let toastTimer = null;
  function showToast(msg) {
    const el = $("toast");
    el.textContent = msg;
    el.classList.remove("hidden");
    if (toastTimer) clearTimeout(toastTimer);
    toastTimer = setTimeout(() => el.classList.add("hidden"), 3200);
  }

  async function apiGet(url) {
    const res = await fetch(url);
    const data = await res.json();
    if (!res.ok) throw new Error(data.error || `HTTP ${res.status}`);
    return data;
  }

  async function apiPost(url, payload) {
    const res = await fetch(url, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(payload),
    });
    const data = await res.json();
    if (!res.ok) throw new Error(data.error || `HTTP ${res.status}`);
    return data;
  }

  function choice(card, group, value, selected, onChange) {
    const radio = document.createElement("input");
    radio.type = "radio";
    radio.className = "choice-input";
    radio.name = group;
    radio.value = value;
    radio.checked = selected;
    radio.addEventListener("change", onChange);
    card.prepend(radio);
  }

  function enableKeyboardButton(el) {
    el.setAttribute("role", "button");
    el.tabIndex = 0;
    el.addEventListener("keydown", event => {
      if (event.key !== " " && event.key !== "Enter") return;
      event.preventDefault();
      el.dispatchEvent(new MouseEvent("click", { bubbles: true }));
    });
  }

  // A change event can be followed by Tab before the server response arrives.
  function rememberFocus() {
    const active = document.activeElement;
    if (!active || active === document.body) return () => {};
    const root = active.parentElement?.closest("[id]") || document;
    const attributes = [...active.attributes].filter(a => a.name.startsWith("data-"));
    let selector = active.localName;
    if (active.id) selector = "#" + CSS.escape(active.id);
    else if (active.type === "radio") selector += `[name="${CSS.escape(active.name)}"][value="${CSS.escape(active.value)}"]`;
    else if (attributes.length) {
      for (const attr of attributes) selector += `[${attr.name}="${CSS.escape(attr.value)}"]`;
    } else return () => {};
    const selection = active.selectionStart == null ? null : [active.selectionStart, active.selectionEnd];
    const editing = active.matches("textarea, input[type=text], input[type=number]");
    const value = active.value;
    return () => {
      if (active.isConnected || !root.isConnected) return;
      const next = root.querySelector(selector);
      if (!next || next.disabled || !next.getClientRects().length) return;
      if (editing) next.value = value;
      next.focus({ preventScroll: true });
      if (selection) next.setSelectionRange(...selection);
    };
  }

  function labelFields(root) {
    root.querySelectorAll(".field > label:not([for])").forEach(label => {
      const input = label.parentElement.querySelector("input,select,textarea");
      if (input) input.setAttribute("aria-label", label.textContent.trim());
    });
  }

  // ================= Window Layout & Collapsible Regions =================
  function applyLayoutState() {
    const isGuided = state.experience === "guided";
    document.body.classList.toggle("guided", isGuided);
    $("btnModeGuided").setAttribute("aria-pressed", String(isGuided));
    $("btnModeExpert").setAttribute("aria-pressed", String(!isGuided));
    $("btnModeGuided").classList.toggle("active", isGuided);
    $("btnModeExpert").classList.toggle("active", !isGuided);
    $("guidedWorkspace").classList.toggle("hidden", !isGuided);
    $("expertWorkspace").classList.toggle("hidden", isGuided);

    // Sidebar & Summary toggles only apply in Expert Workbench
    $("btnToggleSidebar").classList.toggle("hidden", isGuided);
    $("btnToggleSummary").classList.toggle("hidden", isGuided);
    $("btnZenCanvas").classList.toggle("hidden", isGuided);

    const L = state.layout;
    document.documentElement.style.setProperty("--sidebar-w", `${L.sidebarWidth}px`);
    document.documentElement.style.setProperty("--console-h", `${L.consoleHeight}px`);

    // Left Sidebar visibility
    const showSidebar = !isGuided && L.sidebarVisible;
    $("configSidebar").classList.toggle("hidden", !showSidebar);
    $("sidebarResizer").classList.toggle("hidden", !showSidebar);
    $("sidebarCollapsedRail").classList.toggle("hidden", isGuided || L.sidebarVisible || L.zenMode);
    $("btnToggleSidebar").classList.toggle("active", L.sidebarVisible);

    // Top Summary Strip visibility
    const showSummary = !isGuided && L.summaryVisible;
    $("summaryStrip").classList.toggle("hidden", !showSummary);
    $("compactSummaryPill").classList.toggle("hidden", isGuided || L.summaryVisible);
    $("btnToggleSummary").classList.toggle("active", L.summaryVisible);

    // Bottom Build Console visibility (0px when hidden; status dot shown on topbar button!)
    $("consoleDrawer").classList.toggle("hidden", !L.consoleVisible);
    $("consoleResizer").classList.toggle("hidden", !L.consoleVisible);
    $("consoleDrawer").classList.toggle("maximized", L.consoleMaximized);
    $("btnMaxConsole").textContent = L.consoleMaximized ? "⤡ 还原" : "⤢ 最大化";
    $("btnToggleConsole").classList.toggle("active", L.consoleVisible);

    // Zen Canvas button highlight
    $("btnZenCanvas").classList.toggle("active", L.zenMode);
    $("zenLabel").textContent = L.zenMode ? "退出专注" : "专注";

    // Refit DAG smoothly after panel visibility changes
    if (!isGuided && state.activeView === "dag" && state.evaluation) {
      requestAnimationFrame(() => applyDagSizing());
    }
  }

  function setExperienceMode(mode) {
    state.experience = mode;
    if (mode === "expert" && matchMedia("(max-width: 920px)").matches) state.layout.sidebarVisible = false;
    applyLayoutState();
    if (state.evaluation) {
      if (mode === "guided") renderGuidedWizard(state.evaluation);
      else {
        renderPeripheralsWorkbench($("expertPeriphMount"), state.evaluation);
        renderDag(state.evaluation);
      }
    }
    syncBoard3DHost();
    persistDraft();
  }

  function toggleSidebar(forceVal) {
    state.layout.zenMode = false;
    state.layout.sidebarVisible =
      typeof forceVal === "boolean" ? forceVal : !state.layout.sidebarVisible;
    applyLayoutState();
  }

  function toggleSummary(forceVal) {
    state.layout.zenMode = false;
    state.layout.summaryVisible =
      typeof forceVal === "boolean" ? forceVal : !state.layout.summaryVisible;
    applyLayoutState();
  }

  function toggleConsole(forceVal) {
    state.layout.zenMode = false;
    state.layout.consoleVisible =
      typeof forceVal === "boolean" ? forceVal : !state.layout.consoleVisible;
    applyLayoutState();
  }

  function toggleZenCanvas() {
    const L = state.layout;
    if (!L.zenMode) {
      L.preZenSnapshot = {
        sidebarVisible: L.sidebarVisible,
        summaryVisible: L.summaryVisible,
        consoleVisible: L.consoleVisible,
      };
      L.zenMode = true;
      L.sidebarVisible = false;
      L.summaryVisible = false;
      L.consoleVisible = false;
    } else {
      const snap = L.preZenSnapshot || {
        sidebarVisible: true,
        summaryVisible: true,
        consoleVisible: false,
      };
      L.zenMode = false;
      L.sidebarVisible = snap.sidebarVisible;
      L.summaryVisible = snap.summaryVisible;
      L.consoleVisible = snap.consoleVisible;
    }
    applyLayoutState();
  }

  function bindResizers() {
    // Vertical Sidebar Resizer
    const vResizer = $("sidebarResizer");
    let vDragging = false;
    vResizer.addEventListener("mousedown", (e) => {
      e.preventDefault();
      vDragging = true;
      vResizer.classList.add("dragging");
    });
    vResizer.addEventListener("dblclick", () => toggleSidebar(false));

    // Horizontal Console Resizer
    const hResizer = $("consoleResizer");
    let hDragging = false;
    hResizer.addEventListener("mousedown", (e) => {
      e.preventDefault();
      hDragging = true;
      hResizer.classList.add("dragging");
    });
    hResizer.addEventListener("dblclick", () => toggleConsole(false));

    window.addEventListener("mousemove", (e) => {
      if (vDragging) {
        if (e.clientX < 150) {
          vDragging = false;
          vResizer.classList.remove("dragging");
          toggleSidebar(false);
          return;
        }
        state.layout.sidebarWidth = Math.min(620, Math.max(290, e.clientX));
        document.documentElement.style.setProperty("--sidebar-w", `${state.layout.sidebarWidth}px`);
        if (state.activeView === "dag") applyDagSizing();
      }
      if (hDragging) {
        const fromBottom = window.innerHeight - e.clientY;
        if (fromBottom < 55) {
          hDragging = false;
          hResizer.classList.remove("dragging");
          toggleConsole(false);
          return;
        }
        state.layout.consoleMaximized = false;
        state.layout.consoleHeight = Math.min(window.innerHeight * 0.72, Math.max(95, fromBottom));
        document.documentElement.style.setProperty("--console-h", `${state.layout.consoleHeight}px`);
        if (state.activeView === "dag") applyDagSizing();
      }
    });

    window.addEventListener("mouseup", () => {
      if (vDragging || hDragging) {
        vDragging = false;
        hDragging = false;
        vResizer.classList.remove("dragging");
        hResizer.classList.remove("dragging");
      }
    });
  }

  // ================= Presets & Draft Mutation =================
  function renderIdfBadge(idfEnv) {
    const badge = $("idfBadge");
    const text = $("idfBadgeText");
    badge.classList.remove("idf-checking", "idf-ok", "idf-err");
    if (idfEnv && idfEnv.ready) {
      badge.classList.add("idf-ok");
      text.textContent = `IDF v${idfEnv.required_version}`;
      badge.title = `ESP-IDF v${idfEnv.required_version} 已就绪\n路径: ${idfEnv.baseline_path}\nPowerShell: ${idfEnv.powershell_path}`;
    } else {
      badge.classList.add("idf-err");
      text.textContent = `无 IDF ${idfEnv?.required_version || "6.0.2"}`;
    }
  }

  function populatePresetSelect() {
    const sel = $("presetSelect");
    sel.innerHTML = "";

    const customOpt = document.createElement("option");
    customOpt.value = "__custom__";
    customOpt.textContent = "自定义草稿";
    customOpt.disabled = !state.savedDraft && state.activePresetKey !== "__custom__";
    sel.appendChild(customOpt);

    const prodGroup = document.createElement("optgroup");
    prodGroup.label = "仓库声明式产品 (products/*)";
    for (const p of state.bootstrap.products) {
      const opt = document.createElement("option");
      opt.value = `product:${p.product}`;
      opt.textContent = `${p.product} (${p.board})`;
      prodGroup.appendChild(opt);
    }
    sel.appendChild(prodGroup);

    const boardGroup = document.createElement("optgroup");
    boardGroup.label = "原厂硬件板标准固件 (boards/*)";
    for (const b of state.bootstrap.boards) {
      const opt = document.createElement("option");
      opt.value = `board:${b.board}`;
      opt.textContent = `${b.board} (${b.chip})`;
      boardGroup.appendChild(opt);
    }
    sel.appendChild(boardGroup);

    sel.value = state.activePresetKey || "__custom__";
  }

  function markCustomPresetIfChanged() {
    state.activePresetKey = "__custom__";
    state.selectedScenario = null;
    $("presetSelect").options[0].disabled = false;
    $("presetSelect").value = "__custom__";
  }

  // ================= Unsaved Draft Persistence =================
  // Each page load writes its own key, so tabs and the restore prompt never overwrite or
  // delete another page's backup.
  const DRAFT_KEY_PREFIX = "rodakos.studio.draft.v2:";
  const DRAFT_MAX_AGE_MS = 14 * 24 * 3600 * 1000;
  const draftKey = DRAFT_KEY_PREFIX + Date.now().toString(36) + Math.random().toString(36).slice(2, 8);

  function customDraftSnapshot() {
    if (state.activePresetKey === "__custom__") {
      return { draft: state.draft, selectedScenario: state.selectedScenario };
    }
    return state.savedDraft;
  }

  function hasUnsavedDraft() {
    const snap = customDraftSnapshot();
    return Boolean(snap) && JSON.stringify(snap.draft) !== state.persistedDraftJson;
  }

  function persistDraft() {
    if (!state.bootstrap) return false;
    try {
      if (!hasUnsavedDraft()) {
        localStorage.removeItem(draftKey);
        state.draftStorageOk = true;
        return true;
      }
      const snap = customDraftSnapshot();
      const payload = JSON.stringify({
        version: 2,
        savedAt: Date.now(),
        wizStep: state.wizStep,
        experience: state.experience,
        draft: snap.draft,
        selectedScenario: snap.selectedScenario,
      });
      localStorage.setItem(draftKey, payload);
      const ok = localStorage.getItem(draftKey) === payload;
      state.draftStorageOk = ok;
      return ok;
    } catch {
      state.draftStorageOk = false;
      return false;
    }
  }

  // A custom draft parked in savedDraft is stale once the custom draft itself is saved.
  function markDraftPersisted(draft, savedFromCustom) {
    state.persistedDraftJson = JSON.stringify(draft);
    if (
      savedFromCustom ||
      (state.savedDraft && JSON.stringify(state.savedDraft.draft) === state.persistedDraftJson)
    ) {
      state.savedDraft = null;
    }
    syncCustomPresetOption();
    persistDraft();
  }

  function adoptSavedProductPreset(savedDraft) {
    if (!savedDraft) return false;
    if (
      state.activePresetKey !== "__custom__" ||
      JSON.stringify(savedDraft) !== JSON.stringify(state.draft)
    ) {
      state.pendingAdopt = null;
      return false;
    }
    if (!state.bootstrap?.products?.some((p) => p.product === savedDraft.product)) {
      return false;
    }
    state.pendingAdopt = null;
    state.activePresetKey = "product:" + savedDraft.product;
    populatePresetSelect();
    syncActions();
    return true;
  }

  function refreshBootstrapProducts() {
    apiGet("/api/bootstrap")
      .then((boot) => {
        state.bootstrap.products = boot.products;
        if (!adoptSavedProductPreset(state.pendingAdopt)) {
          populatePresetSelect();
        }
      })
      .catch((err) => showToast(err.message));
  }

  function removeStoredDraft(key) {
    try {
      localStorage.removeItem(key);
      return true;
    } catch {
      state.draftStorageOk = false;
      return false;
    }
  }

  function formatStoredDraftLabel(stored) {
    const when = new Date(stored.savedAt).toLocaleString();
    return `${stored.draft.product || "未命名"} · ${stored.draft.board}（${when}）`;
  }

  function readStoredDrafts(boot) {
    const found = [];
    try {
      for (let i = 0; i < localStorage.length; i++) {
        const key = localStorage.key(i);
        if (key?.startsWith(DRAFT_KEY_PREFIX) && key !== draftKey) found.push(key);
      }
      localStorage.removeItem("rodakos.studio.draft.v1");
    } catch {
      state.draftStorageOk = false;
      return [];
    }
    const drafts = [];
    for (const key of found) {
      let raw = null;
      try {
        raw = localStorage.getItem(key);
      } catch {
        state.draftStorageOk = false;
        continue;
      }
      let stored = null;
      try {
        stored = JSON.parse(raw);
      } catch {
        stored = null;
      }
      const savedAt = Number(stored?.savedAt);
      const valid = stored?.version === 2 && stored.draft && typeof stored.draft === "object" &&
        boot.boards.some((b) => b.board === stored.draft.board) &&
        Number.isFinite(savedAt) && Date.now() - savedAt < DRAFT_MAX_AGE_MS;
      if (!valid) removeStoredDraft(key);
      else drafts.push({ ...stored, savedAt, key });
    }
    drafts.sort((a, b) => b.savedAt - a.savedAt);
    // Restoring a draft in a second tab while the first tab is open leaves two identical copies.
    const unique = [];
    const seen = new Map();
    for (const item of drafts) {
      const body = JSON.stringify([item.draft, item.selectedScenario ?? null]);
      const kept = seen.get(body);
      if (kept) {
        kept.duplicateKeys.push(item.key);
      } else {
        const entry = { ...item, duplicateKeys: [] };
        seen.set(body, entry);
        unique.push(entry);
      }
    }
    return unique;
  }

  function offerDraftRestore(initialDrafts) {
    const bar = $("draftRestore");
    const label = bar.querySelector("span");
    const select = $("draftRestoreSelect");
    const drafts = [...initialDrafts];

    const selectedDraft = () => {
      if (!drafts.length) return null;
      if (drafts.length === 1) return drafts[0];
      return drafts.find((item) => item.key === select.value) || drafts[0];
    };

    const renderBar = () => {
      if (!drafts.length) {
        bar.classList.add("hidden");
        select.classList.add("hidden");
        select.replaceChildren();
        return;
      }
      if (drafts.length === 1) {
        label.textContent = `发现未保存的草稿：${formatStoredDraftLabel(drafts[0])}`;
        select.classList.add("hidden");
        select.replaceChildren();
      } else {
        const prevKey = select.value;
        label.textContent = `发现 ${drafts.length} 份未保存的草稿：`;
        select.replaceChildren(
          ...drafts.map((item) => new Option(formatStoredDraftLabel(item), item.key))
        );
        select.value = drafts.some((item) => item.key === prevKey) ? prevKey : drafts[0].key;
        select.classList.remove("hidden");
      }
      bar.classList.remove("hidden");
    };

    renderBar();

    $("btnRestoreDraft").onclick = () => {
      const selected = selectedDraft();
      if (!selected) return;
      bar.classList.add("hidden");
      select.classList.add("hidden");
      select.replaceChildren();
      state.savedDraft = structuredClone({ draft: selected.draft, selectedScenario: selected.selectedScenario ?? null });
      // Switch views first: setWizardStep re-renders from the previous evaluation.
      const targetExp = selected.experience === "expert" ? "expert" : "guided";
      if (state.experience !== targetExp) setExperienceMode(targetExp);
      setWizardStep(Number(selected.wizStep) || 1);
      loadPresetValue("__custom__");
      populatePresetSelect();
      if (persistDraft()) {
        [selected.key, ...selected.duplicateKeys].forEach(removeStoredDraft);
        showToast("已恢复草稿");
      } else {
        showToast("已恢复草稿，但浏览器存储写入失败，已保留原备份");
      }
    };

    $("btnDiscardDraft").onclick = () => {
      const selected = selectedDraft();
      if (!selected) return;
      if (![selected.key, ...selected.duplicateKeys].map(removeStoredDraft).every(Boolean)) {
        showToast("浏览器存储操作失败，无法删除该草稿");
        return;
      }
      const idx = drafts.findIndex((item) => item.key === selected.key);
      if (idx >= 0) drafts.splice(idx, 1);
      renderBar();
    };
  }

  function loadPresetValue(val) {
    if (!val || !state.bootstrap) return;
    if (
      state.activePresetKey === "__custom__" &&
      val !== "__custom__" &&
      JSON.stringify(state.draft) !== state.persistedDraftJson
    ) {
      state.savedDraft = structuredClone({ draft: state.draft, selectedScenario: state.selectedScenario });
    }
    if (val === "__custom__" && state.savedDraft) {
      state.activePresetKey = val;
      Object.assign(state, structuredClone(state.savedDraft));
      syncInputsFromDraft();
      evaluateAndRender();
      return;
    }
    state.selectedScenario = val === "product:env_display_node" ? "compact_display" : null;
    const [kind, name] = val.split(":");
    if (kind === "product") {
      const p = state.bootstrap.products.find((item) => item.product === name);
      if (!p) return;
      state.activePresetKey = val;
      state.draft = {
        mode: "product",
        board: p.board,
        product: p.product,
        profile: p.profile,
        device_name: p.device_name,
        product_key: p.product_key,
        amend_dir: p.amend_dir || "",
        sources: [...(p.sources || ["main/app_main.cc"])],
        extra_component_dirs: [...(p.extra_component_dirs || [])],
        requires: [...(p.requires || [])],
        extra_kconfig_lines: [...(p.extra_kconfig_lines || [])],
        features: [...p.features],
        capabilities: { ...p.capabilities },
        stage_b: { ...p.stage_b },
        module_spec: p.module_spec
          ? { ...p.module_spec }
          : p.board === "rymcu_bigsmart"
          ? { flash_mb: 16, psram_mode: "octal" }
          : { flash_mb: 4, psram_mode: "none" },
        peripherals: p.peripherals ? JSON.parse(JSON.stringify(p.peripherals)) : null,
        peripherals_dirty: false,
      };
    } else if (kind === "board") {
      const b = state.bootstrap.boards.find((item) => item.board === name);
      if (!b) return;
      state.activePresetKey = val;
      state.draft = {
        mode: "board",
        board: b.board,
        product: b.board,
        profile: b.profile,
        device_name: b.device_name,
        product_key: b.product_key,
        amend_dir: "",
        sources: ["main/app_main.cc"],
        extra_component_dirs: [],
        requires: [],
        extra_kconfig_lines: [],
        features: [...b.effective_features],
        capabilities: b.headless
          ? {
              status_led: true,
              temp_humidity_sensor: true,
              board_buttons: true,
              compact_display: false,
              battery: false,
              relay_actuator: false,
            }
          : {
              status_led: false,
              temp_humidity_sensor: false,
              board_buttons: false,
              compact_display: false,
              battery: true,
              relay_actuator: false,
            },
        stage_b: {},
        module_spec: b.fixed_module_spec
          ? { flash_mb: 16, psram_mode: "octal" }
          : { flash_mb: 4, psram_mode: "none" },
        peripherals: null,
        peripherals_dirty: false,
      };
    }
    $("presetSelect").value = state.activePresetKey;
    syncCustomPresetOption();
    syncInputsFromDraft();
    evaluateAndRender();
  }

  // The custom entry is only selectable while a custom draft is active or parked in savedDraft.
  function syncCustomPresetOption() {
    const option = $("presetSelect").options[0];
    if (option?.value === "__custom__") {
      option.disabled = !state.savedDraft && state.activePresetKey !== "__custom__";
    }
  }

  function inferProfileFromFeatures(features = state.draft.features) {
    const set = new Set(features);
    if (set.has("ui") && set.has("apps")) return "phone-os";
    if (set.has("ui")) return "hybrid-aiot";
    return "headless-aiot";
  }

  function syncProfileFromFeatures() {
    const nextProfile = inferProfileFromFeatures(state.draft.features);
    state.draft.profile = nextProfile;
    if (nextProfile === "phone-os" || nextProfile === "headless-aiot") {
      state.draft.capabilities.compact_display = false;
    }
  }

  function applyAutoDependencies(featureId, enabled) {
    const set = new Set(state.draft.features);
    const hadUi = set.has("ui");
    if (enabled) {
      set.add(featureId);
      if (featureId === "usb_msc") set.add("storage");
      if (["appearance", "motion", "apps"].includes(featureId)) set.add("ui");
      if (featureId === "voice") set.add("audio");
      if (featureId === "camera") {
        set.add("jpeg_alloc");
      }
      if (featureId === "rtc") {
        if (set.has("ui")) {
          set.add("jpeg_alloc");
        } else if (!set.has("camera")) {
          set.add("ui");
          set.add("jpeg_alloc");
        }
      }
      if (set.has("rtc") && set.has("ui")) {
        set.add("jpeg_alloc");
      }
      if (featureId === "iot_kit") {
        state.draft.capabilities.status_led = true;
        state.draft.capabilities.temp_humidity_sensor = true;
        if (state.draft.stage_b.CONFIG_RODAKOS_IOT_STATUS_LED === false) {
          state.draft.stage_b.CONFIG_RODAKOS_IOT_STATUS_LED = true;
        }
      }
      if (set.has("apps")) {
        state.draft.capabilities.compact_display = false;
      } else if (!hadUi && set.has("ui")) {
        state.draft.capabilities.compact_display = true;
      }
    } else {
      set.delete(featureId);
      if (featureId === "storage") {
        set.delete("usb_msc");
        state.draft.capabilities.sd_storage = false;
      }
      if (featureId === "motion") {
        state.draft.capabilities.motion_sensor = false;
      }
      if (featureId === "apps" && set.has("ui")) {
        state.draft.capabilities.compact_display = true;
      }
      if (featureId === "ui") {
        set.delete("appearance");
        set.delete("motion");
        set.delete("apps");
        state.draft.capabilities.compact_display = false;
        state.draft.capabilities.motion_sensor = false;
        if (!set.has("camera")) set.delete("rtc");
        const curDispKind =
          state.draft.peripherals?.display?.kind ||
          state.evaluation?.peripherals?.normalized?.display?.kind;
        if (curDispKind === "spi_lcd") {
          const p = ensureDraftPeripherals(state.evaluation);
          if (p && p.display) {
            p.display.kind = "none";
            state.draft.peripherals_dirty = true;
          }
        }
      }
      if (featureId === "audio") {
        set.delete("voice");
        state.draft.capabilities.audio_output = false;
      }
      if (featureId === "jpeg_alloc") {
        set.delete("camera");
        if (set.has("ui")) set.delete("rtc");
      }
      if (featureId === "camera" && !set.has("ui")) {
        set.delete("rtc");
      }
      if (featureId === "iot_kit") {
        state.draft.capabilities.status_led = false;
        state.draft.capabilities.temp_humidity_sensor = false;
        state.draft.capabilities.relay_actuator = false;
      }
      // Clean up orphan jpeg_alloc if nothing needs it anymore
      if (
        featureId !== "jpeg_alloc" &&
        set.has("jpeg_alloc") &&
        !set.has("camera") &&
        !(set.has("ui") && set.has("rtc")) &&
        !(set.has("storage") && set.has("apps"))
      ) {
        set.delete("jpeg_alloc");
      }
      if (set.size === 0) {
        set.add("iot_kit");
        state.draft.capabilities.status_led = true;
        state.draft.capabilities.temp_humidity_sensor = true;
        if (state.draft.stage_b.CONFIG_RODAKOS_IOT_STATUS_LED === false) {
          state.draft.stage_b.CONFIG_RODAKOS_IOT_STATUS_LED = true;
        }
      }
    }
    state.draft.features = Array.from(set);
    syncProfileFromFeatures();
  }

  function applyProfileSmart(nextProfile) {
    markCustomPresetIfChanged();
    const prevFeatures = [...state.draft.features];
    state.draft.profile = nextProfile;
    const autoDeps = $("chkAutoDeps").checked || state.experience === "guided";
    if (autoDeps && state.draft.mode !== "board") {
      const curDispKind =
        state.draft.peripherals?.display?.kind ||
        state.evaluation?.peripherals?.normalized?.display?.kind;
      if (nextProfile === "headless-aiot") {
        if (state.draft.features.includes("ui")) {
          applyAutoDependencies("ui", false);
        }
        state.draft.capabilities.compact_display = false;
        if (curDispKind === "spi_lcd") {
          const p = ensureDraftPeripherals(state.evaluation);
          if (p && p.display) {
            p.display.kind = "none";
            state.draft.peripherals_dirty = true;
          }
        }
        if (state.draft.features.length === 0) {
          applyAutoDependencies("iot_kit", true);
        }
      } else if (nextProfile === "hybrid-aiot") {
        if (!state.draft.features.includes("ui")) {
          applyAutoDependencies("ui", true);
        }
        if (state.draft.features.includes("apps")) {
          applyAutoDependencies("apps", false);
        }
        state.draft.capabilities.compact_display = true;
        if (curDispKind === "ssd1306_oled") {
          const p = ensureDraftPeripherals(state.evaluation);
          if (p && p.display) {
            p.display.kind = "none";
            state.draft.peripherals_dirty = true;
          }
        }
      } else if (nextProfile === "phone-os") {
        if (!state.draft.features.includes("ui") || !state.draft.features.includes("apps")) {
          applyAutoDependencies("apps", true);
        }
        state.draft.capabilities.compact_display = false;
        if (curDispKind === "ssd1306_oled") {
          const p = ensureDraftPeripherals(state.evaluation);
          if (p && p.display) {
            p.display.kind = "none";
            state.draft.peripherals_dirty = true;
          }
        }
      }
      state.draft.profile = nextProfile;
      const changed =
        prevFeatures.length !== state.draft.features.length ||
        prevFeatures.some((f) => !state.draft.features.includes(f));
      if (changed) {
        const labels = {
          "headless-aiot": "已切换为 headless-aiot：自动裁剪 LVGL 界面栈",
          "hybrid-aiot": "已切换为 hybrid-aiot：自动联动启用 ui 与紧凑屏能力",
          "phone-os": "已切换为 phone-os：自动联动启用 ui + apps 桌面应用集",
        };
        if (labels[nextProfile]) showToast(labels[nextProfile]);
      }
    }
    evaluateAndRender();
  }

  function clampModuleSpecForBoard(boardObj, currentSpec) {
    if (boardObj.fixed_module_spec) {
      return { flash_mb: 16, psram_mode: "octal" };
    }
    const cap = state.bootstrap?.module_capabilities?.[boardObj.chip] || {
      flash_mb_options: [4, 8, 16],
      psram_modes: ["none", "quad", "octal"],
    };
    const curFlash = Number(currentSpec?.flash_mb || 4);
    const flash_mb = cap.flash_mb_options.includes(curFlash)
      ? curFlash
      : cap.flash_mb_options[cap.flash_mb_options.length - 1];
    let psram_mode = String(currentSpec?.psram_mode || "none");
    if (!cap.psram_modes.includes(psram_mode)) {
      psram_mode = cap.psram_modes.includes("quad") && psram_mode === "octal" ? "quad" : "none";
    }
    return { flash_mb, psram_mode };
  }

  function applyModuleSpec(flashMb, psramMode) {
    markCustomPresetIfChanged();
    const nextFlash = Number(flashMb);
    const nextPsram = String(psramMode);
    state.draft.module_spec = {
      flash_mb: nextFlash,
      psram_mode: nextPsram,
    };
    state.draft.stage_b.CONFIG_SPIRAM = nextPsram !== "none";
    state.draft.stage_b.CONFIG_SPIRAM_MODE_OCT = nextPsram === "octal";
    evaluateAndRender();
  }

  function renderModuleSpecPicker(mountEl, ev, compact = false) {
    if (!mountEl || !ev?.module_spec || !state.bootstrap) return;
    const ms = ev.module_spec;
    const chip = ev.board.chip;
    if (ms.fixed) {
      mountEl.innerHTML = `
        <div class="module-spec-locked">
          <span>🔒</span>
          <span>${escapeHtml(ms.zh_summary)}（单槽容量 ${formatBytes(ms.slot_capacity_bytes)}）</span>
        </div>
      `;
      return;
    }

    const cap = state.bootstrap.module_capabilities?.[chip] || {
      flash_mb_options: [4, 8],
      psram_modes: ["none"],
      presets: [],
    };
    const slotCapStr = formatBytes(ms.slot_capacity_bytes);
    const pillsHtml = cap.presets
      .map((pr) => {
        const isActive = ms.preset_id === pr.id;
        const badgeHtml = pr.badge ? `<span class="mod-preset-tag">${escapeHtml(pr.badge)}</span>` : "";
        const labelText = compact ? pr.code : pr.zh_label;
        return `<button type="button" class="mod-preset-pill${isActive ? " active" : ""}" data-mod-preset="${escapeHtml(pr.id)}" title="${escapeHtml(pr.note)}">${escapeHtml(labelText)}${badgeHtml}</button>`;
      })
      .join("");

    const flashSlotHint = { 4: "1.81 MiB", 8: "3.81 MiB", 16: "7.81 MiB" };
    const flashSlotShort = { 4: "1.81M", 8: "3.81M", 16: "7.81M" };
    const flashOptionsHtml = cap.flash_mb_options
      .map((mb) => {
        const optText = compact
          ? `${mb} MiB (单槽 ${flashSlotShort[mb] || ""} A/B)`
          : `${mb} MiB Flash (单槽 ${flashSlotHint[mb] || ""} A/B)`;
        return `<option value="${mb}" ${Number(ms.flash_mb) === mb ? "selected" : ""}>${optText}</option>`;
      })
      .join("");

    const psramLabels = compact
      ? {
          none: "无外部 PSRAM",
          quad: chip === "esp32s3" ? "四线 Quad (2MB R2)" : "四线 Quad (WROVER)",
          octal: "八线 Octal (8MB R8)",
        }
      : {
          none: "无外部 PSRAM",
          quad: chip === "esp32s3" ? "四线 Quad PSRAM (R2 · 2MB)" : "四线 Quad PSRAM (WROVER)",
          octal: "八线 Octal PSRAM (R8 · 锁 IO33..37)",
        };
    const psramOptionsHtml = cap.psram_modes
      .map(
        (pm) =>
          `<option value="${pm}" ${ms.psram_mode === pm ? "selected" : ""}>${escapeHtml(psramLabels[pm] || pm)}</option>`
      )
      .join("");

    const flashLabelText = compact
      ? `Flash 容量 (${ms.partition_file.replace("partitions_", "").replace(".csv", "")})`
      : `Flash 分区容量 (${ms.partition_file})`;

    mountEl.innerHTML = `
      <div class="module-spec-head">
        <div class="module-spec-title">
          <span>🧩 ${compact ? "核心板模组规格 (Flash / PSRAM)" : "选择核心板焊装的模组丝印规格 (自动联动分区表与四线/八线 PSRAM)"}</span>
        </div>
        <span class="module-spec-slot-pill">${escapeHtml(ms.code)} · 单槽 ${escapeHtml(slotCapStr)}</span>
      </div>
      <div class="module-preset-pills">${pillsHtml}</div>
      <div class="module-custom-row">
        <div class="field" title="分区表文件: ${escapeHtml(ms.partition_file)}">
          <label>${escapeHtml(flashLabelText)}</label>
          <select data-mod-field="flash_mb">${flashOptionsHtml}</select>
        </div>
        <div class="field">
          <label>${compact ? "外部 PSRAM 总线" : "外部 PSRAM 总线模式"}</label>
          <select data-mod-field="psram_mode" ${cap.psram_modes.length <= 1 ? "disabled" : ""}>${psramOptionsHtml}</select>
        </div>
      </div>
      <div class="module-spec-note">${escapeHtml(ms.zh_summary)}</div>
    `;

    labelFields(mountEl);
    mountEl.querySelectorAll("[data-mod-preset]").forEach((btn) => {
      btn.addEventListener("click", () => {
        const pid = btn.dataset.modPreset;
        const found = cap.presets.find((p) => p.id === pid);
        if (found) {
          applyModuleSpec(found.flash_mb, found.psram_mode);
        }
      });
    });

    mountEl.querySelectorAll("[data-mod-field]").forEach((sel) => {
      sel.addEventListener("change", () => {
        const field = sel.dataset.modField;
        const nextFlash = field === "flash_mb" ? Number(sel.value) : Number(ms.flash_mb);
        const nextPsram = field === "psram_mode" ? sel.value : ms.psram_mode;
        applyModuleSpec(nextFlash, nextPsram);
      });
    });
  }

  function selectBoardSmart(boardName) {
    const b = state.bootstrap.boards.find((item) => item.board === boardName);
    if (!b) return;
    const prevBoard = state.bootstrap.boards.find((item) => item.board === state.draft.board);
    const prevChip = prevBoard?.chip;
    const wasPrevFixed = Boolean(prevBoard?.fixed_module_spec);
    markCustomPresetIfChanged();
    state.draft.board = b.board;
    if (state.draft.mode === "board") {
      state.draft.features = [...b.effective_features];
      state.draft.product = b.board;
      state.draft.profile = b.profile;
      state.draft.stage_b = {};
      state.draft.module_spec = b.fixed_module_spec
        ? { flash_mb: 16, psram_mode: "octal" }
        : { flash_mb: 4, psram_mode: "none" };
      state.draft.peripherals = null;
      state.draft.peripherals_dirty = false;
      state.activePresetKey = `board:${b.board}`;
      $("presetSelect").value = state.activePresetKey;
    } else {
      const seedSpec = wasPrevFixed && !b.fixed_module_spec
        ? { flash_mb: 4, psram_mode: "none" }
        : state.draft.module_spec;
      const clampedSpec = clampModuleSpecForBoard(b, seedSpec);
      state.draft.module_spec = clampedSpec;
      state.draft.stage_b.CONFIG_SPIRAM = clampedSpec.psram_mode !== "none";
      state.draft.stage_b.CONFIG_SPIRAM_MODE_OCT = clampedSpec.psram_mode === "octal";
      // Reset non-overridden bus defaults and remap SPI LCD defaults across chip families
      if (state.draft.peripherals && b.base_hardware) {
        if (!state.draft.peripherals.i2c_bus?.override_pins && b.base_hardware.i2c_master) {
          state.draft.peripherals.i2c_bus = {
            override_pins: false,
            port: b.base_hardware.i2c_master.port ?? 0,
            sda: b.base_hardware.i2c_master.sda ?? 8,
            scl: b.base_hardware.i2c_master.scl ?? 9,
            enable_internal_pullup: b.base_hardware.i2c_master.pullup ?? true,
          };
        }
        if (!state.draft.peripherals.rgb_override?.enabled && b.base_hardware.rgb_pin != null) {
          state.draft.peripherals.rgb_override.pin = b.base_hardware.rgb_pin;
        }
        if (prevChip && prevChip !== b.chip && state.draft.peripherals.display?.spi_lcd) {
          state.draft.peripherals.display.spi_lcd = {
            ...state.draft.peripherals.display.spi_lcd,
            ...defaultSpiLcdForChip(b.chip),
          };
          if (state.draft.peripherals.display.kind === "spi_lcd") {
            state.draft.peripherals_dirty = true;
          }
        }
      }
      if ($("chkAutoDeps").checked || state.experience === "guided") {
        const catalogById = new Map(state.bootstrap.stage_a_catalog.map((m) => [m.id, m]));
        const nextSet = new Set(
          state.draft.features.filter((f) => !isStageAChipBlocked(catalogById.get(f), b.chip))
        );
        if (!nextSet.has("storage")) nextSet.delete("usb_msc");
        if (!nextSet.has("audio")) nextSet.delete("voice");
        if (!nextSet.has("jpeg_alloc")) {
          nextSet.delete("camera");
          if (nextSet.has("ui")) nextSet.delete("rtc");
        }
        if (!nextSet.has("ui")) {
          nextSet.delete("appearance");
          nextSet.delete("motion");
          nextSet.delete("apps");
          if (!nextSet.has("camera")) nextSet.delete("rtc");
        }
        if (nextSet.size === 0) {
          nextSet.add("iot_kit");
          state.draft.capabilities.status_led = true;
          state.draft.stage_b.CONFIG_RODAKOS_IOT_STATUS_LED = true;
        }
        state.draft.features = Array.from(nextSet);
        syncProfileFromFeatures();
        if (!nextSet.has("storage")) state.draft.capabilities.sd_storage = false;
        if (!nextSet.has("audio")) state.draft.capabilities.audio_output = false;
        if (!nextSet.has("motion")) state.draft.capabilities.motion_sensor = false;
        const hasAmendBatteryAdc = (state.draft.peripherals?.custom_buses || []).some(
          (bus) => bus.kind === "adc" && String(bus.name || "").trim() === "adc_battery_voltage"
        );
        if (!b.has_battery_voltage_adc && !hasAmendBatteryAdc) {
          state.draft.capabilities.battery = false;
        }
      }
    }
    evaluateAndRender();
  }

  function toggleStageAFeature(featureId, nextChecked, forceAuto = false) {
    if (state.draft.mode === "board") {
      if (state.experience === "guided") {
        // In Guided mode, seamlessly unlock from board mode into ephemeral custom mode!
        state.draft.mode = "ephemeral";
        if (state.draft.product === state.draft.board) {
          state.draft.product = "custom_smart_device";
        }
      } else {
        showToast("原厂 Board 模式下 Stage A 模块已锁定；切换至「声明式 Product」或「临时隔离配方」即可自由裁剪。");
        return;
      }
    }
    markCustomPresetIfChanged();
    const autoDeps = forceAuto || $("chkAutoDeps").checked;
    if (autoDeps) {
      applyAutoDependencies(featureId, nextChecked);
    } else {
      const set = new Set(state.draft.features);
      if (nextChecked) set.add(featureId);
      else set.delete(featureId);
      state.draft.features = Array.from(set);
    }
    evaluateAndRender();
  }

  // ================= PERIPHERALS & PINOUT EDITOR (Shared Guided + Expert) =================
  function ensureDraftPeripherals(ev) {
    if (!state.draft.peripherals && ev?.peripherals?.normalized) {
      state.draft.peripherals = JSON.parse(JSON.stringify(ev.peripherals.normalized));
    }
    return state.draft.peripherals;
  }

  function mutatePeripherals(ev, mutatorFn) {
    if (state.draft.mode === "board") {
      if (state.experience === "guided") {
        state.draft.mode = "ephemeral";
        if (state.draft.product === state.draft.board) {
          state.draft.product = "custom_periph_node";
        }
      } else {
        showToast("原厂 Board 模式使用固定板级硬件表；请先切换至「声明式 Product」或「临时隔离配方」以自定义外设引脚。");
        return;
      }
    }
    markCustomPresetIfChanged();
    const p = ensureDraftPeripherals(ev);
    state.draft.peripherals_dirty = true;
    mutatorFn(p);
    evaluateAndRender();
  }

  function pickFirstFreeGpio(ev, preferPins = [4, 5, 6, 7, 16, 18, 19, 23, 25, 26, 27, 32, 33]) {
    const matrix = ev?.peripherals?.pin_matrix || [];
    const freeSet = new Set(matrix.filter((m) => m.state === "free").map((m) => m.pin));
    for (const cand of preferPins) {
      if (freeSet.has(cand)) return cand;
    }
    const first = matrix.find((m) => m.state === "free");
    return first ? first.pin : 4;
  }

  function pickMultipleFreeGpios(ev, count = 2, preferPins = [16, 17, 4, 5, 6, 7, 18, 21, 22, 23, 25, 26, 27, 32, 33]) {
    const matrix = ev?.peripherals?.pin_matrix || [];
    const freeList = matrix.filter((m) => m.state === "free").map((m) => m.pin);
    const freeSet = new Set(freeList);
    const chosen = [];
    for (const cand of preferPins) {
      if (freeSet.has(cand) && !chosen.includes(cand)) {
        chosen.push(cand);
        if (chosen.length >= count) return chosen;
      }
    }
    for (const p of freeList) {
      if (!chosen.includes(p)) {
        chosen.push(p);
        if (chosen.length >= count) return chosen;
      }
    }
    while (chosen.length < count) chosen.push(4 + chosen.length);
    return chosen;
  }

  function pickFirstFreeAdcGpio(ev) {
    const adcList = ev?.peripherals?.adc_pins || [];
    const matrix = ev?.peripherals?.pin_matrix || [];
    const freeOrInputSet = new Set(
      matrix.filter((m) => m.state === "free" || m.state === "input_only").map((m) => m.pin)
    );
    const freeAdc1 = adcList.find((a) => a.unit_id === "ADC_UNIT_1" && freeOrInputSet.has(a.pin));
    if (freeAdc1) return freeAdc1.pin;
    const freeAny = adcList.find((a) => freeOrInputSet.has(a.pin));
    if (freeAny) return freeAny.pin;
    return adcList.length > 0 ? adcList[0].pin : 1;
  }

  function pickNextFreeLedcChannel(p) {
    const used = new Set();
    if (p.display?.kind === "spi_lcd" && p.display?.spi_lcd?.backlight_enabled) used.add(0);
    for (const b of p.custom_buses || []) {
      if (b.kind === "ledc") used.add(Number(b.channel));
    }
    for (let ch = 1; ch <= 7; ch++) {
      if (!used.has(ch)) return ch;
    }
    return 0;
  }

  function pickNextFreeUartPort(p, chip) {
    const maxPorts = chip === "esp32c3" ? 2 : 3;
    const used = new Set((p.custom_buses || []).filter((b) => b.kind === "uart").map((b) => Number(b.uart_num)));
    for (const cand of [1, 2, 0]) {
      if (cand < maxPorts && !used.has(cand)) return cand;
    }
    return 1;
  }

  function renderCustomBusFieldsHtml(bus, idx, ev, disAttr) {
    const chip = ev.board.chip;
    const kind = bus.kind || "uart";
    if (kind === "uart") {
      const maxUart = chip === "esp32c3" ? 2 : 3;
      const portOpts = [];
      for (let u = 0; u < maxUart; u++) {
        const note = u === 0 ? " (共享串口日志)" : "";
        portOpts.push(
          `<option value="${u}" ${Number(bus.uart_num) === u ? "selected" : ""}>UART_NUM_${u}${note}</option>`
        );
      }
      return `
        <div class="field">
          <label>外设句柄名 (name)</label>
          <input type="text" value="${escapeHtml(bus.name)}" data-cbus-idx="${idx}" data-cbus-field="name" ${disAttr} />
        </div>
        <div class="field">
          <label>UART 控制器</label>
          <select data-cbus-idx="${idx}" data-cbus-field="uart_num" ${disAttr}>${portOpts.join("")}</select>
        </div>
        <div class="field">
          <label>TX 引脚 (-1 不用)</label>
          <input type="number" value="${Number(bus.tx_pin)}" data-cbus-idx="${idx}" data-cbus-field="tx_pin" ${disAttr} />
        </div>
        <div class="field">
          <label>RX 引脚 (-1 不用)</label>
          <input type="number" value="${Number(bus.rx_pin)}" data-cbus-idx="${idx}" data-cbus-field="rx_pin" ${disAttr} />
        </div>
        <div class="field">
          <label>波特率 (bps)</label>
          <input type="number" min="300" max="5000000" value="${Number(bus.baud_rate || 9600)}" data-cbus-idx="${idx}" data-cbus-field="baud_rate" ${disAttr} />
        </div>
        <div class="field">
          <label>模式</label>
          <select data-cbus-idx="${idx}" data-cbus-field="uart_mode" ${disAttr}>
            <option value="UART_MODE_UART" ${bus.uart_mode !== "UART_MODE_RS485_HALF_DUPLEX" ? "selected" : ""}>标准全双工 UART</option>
            <option value="UART_MODE_RS485_HALF_DUPLEX" ${bus.uart_mode === "UART_MODE_RS485_HALF_DUPLEX" ? "selected" : ""}>RS485 半双工</option>
          </select>
        </div>
      `;
    }
    if (kind === "adc") {
      const adcPins = ev.peripherals.adc_pins || [];
      const hasCurrentInCatalog = adcPins.some((a) => a.pin === Number(bus.pin));
      const pinOptions = [
        ...(!hasCurrentInCatalog
          ? [`<option value="${Number(bus.pin)}" selected>GPIO${Number(bus.pin)} (非法 ADC 引脚!)</option>`]
          : []),
        ...adcPins.map(
          (a) => `<option value="${a.pin}" ${a.pin === Number(bus.pin) ? "selected" : ""}>${escapeHtml(a.label)}</option>`
        ),
      ].join("");
      return `
        <div class="field">
          <label>外设句柄名 (name)</label>
          <input type="text" value="${escapeHtml(bus.name)}" data-cbus-idx="${idx}" data-cbus-field="name" ${disAttr} />
        </div>
        <div class="field" style="grid-column: span 2">
          <label>模拟采样引脚 (自动映射 ADC Unit/Channel)</label>
          <select data-cbus-idx="${idx}" data-cbus-field="pin" ${disAttr}>${pinOptions}</select>
        </div>
        <div class="field">
          <label>衰减量程 (Attenuation)</label>
          <select data-cbus-idx="${idx}" data-cbus-field="atten" ${disAttr}>
            <option value="ADC_ATTEN_DB_12" ${bus.atten === "ADC_ATTEN_DB_12" ? "selected" : ""}>12 dB (~0–3.1V 全量程)</option>
            <option value="ADC_ATTEN_DB_6" ${bus.atten === "ADC_ATTEN_DB_6" ? "selected" : ""}>6 dB (~0–1.75V)</option>
            <option value="ADC_ATTEN_DB_2_5" ${bus.atten === "ADC_ATTEN_DB_2_5" ? "selected" : ""}>2.5 dB (~0–1.25V)</option>
            <option value="ADC_ATTEN_DB_0" ${bus.atten === "ADC_ATTEN_DB_0" ? "selected" : ""}>0 dB (~0–0.95V 高精度)</option>
          </select>
        </div>
      `;
    }
    if (kind === "ledc") {
      const maxCh = chip === "esp32c3" ? 6 : 8;
      const chOpts = Array.from({ length: maxCh }, (_, c) =>
        `<option value="${c}" ${Number(bus.channel) === c ? "selected" : ""}>LEDC_CHANNEL_${c}</option>`
      ).join("");
      const tmOpts = [0, 1, 2, 3]
        .map((t) => `<option value="${t}" ${Number(bus.timer) === t ? "selected" : ""}>LEDC_TIMER_${t}</option>`)
        .join("");
      return `
        <div class="field">
          <label>外设句柄名 (name)</label>
          <input type="text" value="${escapeHtml(bus.name)}" data-cbus-idx="${idx}" data-cbus-field="name" ${disAttr} />
        </div>
        <div class="field">
          <label>PWM 输出 GPIO</label>
          <input type="number" value="${Number(bus.pin)}" data-cbus-idx="${idx}" data-cbus-field="pin" ${disAttr} />
        </div>
        <div class="field">
          <label>频率 (Hz, 舵机50/调光5k)</label>
          <input type="number" min="1" max="40000000" value="${Number(bus.freq_hz || 5000)}" data-cbus-idx="${idx}" data-cbus-field="freq_hz" ${disAttr} />
        </div>
        <div class="field">
          <label>LEDC 通道</label>
          <select data-cbus-idx="${idx}" data-cbus-field="channel" ${disAttr}>${chOpts}</select>
        </div>
        <div class="field">
          <label>定时器</label>
          <select data-cbus-idx="${idx}" data-cbus-field="timer" ${disAttr}>${tmOpts}</select>
        </div>
        <div class="field">
          <label>占空比位宽</label>
          <select data-cbus-idx="${idx}" data-cbus-field="duty_resolution" ${disAttr}>
            <option value="LEDC_TIMER_10_BIT" ${bus.duty_resolution === "LEDC_TIMER_10_BIT" ? "selected" : ""}>10-bit (0..1023)</option>
            <option value="LEDC_TIMER_12_BIT" ${bus.duty_resolution === "LEDC_TIMER_12_BIT" ? "selected" : ""}>12-bit (0..4095)</option>
            <option value="LEDC_TIMER_13_BIT" ${bus.duty_resolution === "LEDC_TIMER_13_BIT" ? "selected" : ""}>13-bit (0..8191)</option>
            <option value="LEDC_TIMER_14_BIT" ${bus.duty_resolution === "LEDC_TIMER_14_BIT" ? "selected" : ""}>14-bit (0..16383)</option>
          </select>
        </div>
      `;
    }
    if (kind === "i2c") {
      return `
        <div class="field">
          <label>总线句柄名 (name)</label>
          <input type="text" value="${escapeHtml(bus.name)}" data-cbus-idx="${idx}" data-cbus-field="name" ${disAttr} />
        </div>
        <div class="field">
          <label>I²C Port</label>
          <select data-cbus-idx="${idx}" data-cbus-field="port" ${disAttr}>
            <option value="0" ${Number(bus.port) === 0 ? "selected" : ""}>Port 0</option>
            ${chip !== "esp32c3" ? `<option value="1" ${Number(bus.port) === 1 ? "selected" : ""}>Port 1</option>` : ""}
          </select>
        </div>
        <div class="field">
          <label>SDA 数据 GPIO</label>
          <input type="number" value="${Number(bus.sda)}" data-cbus-idx="${idx}" data-cbus-field="sda" ${disAttr} />
        </div>
        <div class="field">
          <label>SCL 时钟 GPIO</label>
          <input type="number" value="${Number(bus.scl)}" data-cbus-idx="${idx}" data-cbus-field="scl" ${disAttr} />
        </div>
      `;
    }
    // spi
    return `
      <div class="field">
        <label>总线句柄名 (name)</label>
        <input type="text" value="${escapeHtml(bus.name)}" data-cbus-idx="${idx}" data-cbus-field="name" ${disAttr} />
      </div>
      <div class="field">
        <label>SPI 控制器</label>
        <select data-cbus-idx="${idx}" data-cbus-field="spi_host" ${disAttr}>
          <option value="SPI2_HOST" ${bus.spi_host === "SPI2_HOST" ? "selected" : ""}>SPI2_HOST</option>
          ${chip !== "esp32c3" ? `<option value="SPI3_HOST" ${bus.spi_host === "SPI3_HOST" ? "selected" : ""}>SPI3_HOST</option>` : ""}
        </select>
      </div>
      <div class="field">
        <label>SCLK 时钟 GPIO</label>
        <input type="number" value="${Number(bus.sclk)}" data-cbus-idx="${idx}" data-cbus-field="sclk" ${disAttr} />
      </div>
      <div class="field">
        <label>MOSI (-1 不用)</label>
        <input type="number" value="${Number(bus.mosi)}" data-cbus-idx="${idx}" data-cbus-field="mosi" ${disAttr} />
      </div>
      <div class="field">
        <label>MISO (-1 不用)</label>
        <input type="number" value="${Number(bus.miso)}" data-cbus-idx="${idx}" data-cbus-field="miso" ${disAttr} />
      </div>
    `;
  }

  function summarizePeripheralsBadge(ev) {
    const pe = ev?.peripherals;
    if (!pe || !pe.has_amend || ev.mode === "board") return "板载默认";
    const p = pe.normalized;
    let count = 0;
    if (p.i2c_bus?.override_pins) count += 1;
    if (p.display?.kind !== "none") count += 1;
    count +=
      (p.buttons?.length || 0) +
      (p.relays?.length || 0) +
      (p.custom_gpios?.length || 0) +
      (p.custom_buses?.length || 0) +
      (p.custom_devices?.length || 0);
    if (p.rgb_override?.enabled) count += 1;
    if ((p.extra_peripherals_yaml || "").trim()) count += 1;
    if ((p.extra_devices_yaml || "").trim()) count += 1;
    return `${count} 项自定义`;
  }

  const ISSUE_TRANSLATIONS = [
    [/^(.+): GPIO(\d+) is wired to internal SPI Flash on (\w+) and cannot be used$/,
      (m) => `${m[1]}：GPIO${m[2]} 连接 ${m[3]} 内部 SPI Flash，不能使用。请换一个引脚。`],
    [/^(.+): GPIO(\d+) is occupied by Octal SPI PSRAM on (\w+)$/,
      (m) => `${m[1]}：GPIO${m[2]} 被八线 PSRAM 占用。请换一个引脚，或在第 1 步更换模组规格。`],
    [/^(.+): GPIO(\d+) is occupied by SPI PSRAM on (\w+)$/,
      (m) => `${m[1]}：GPIO${m[2]} 被 PSRAM 占用。请换一个引脚，或在第 1 步更换模组规格。`],
    [/^(.+): GPIO(\d+) on (\w+) is input-only and cannot drive outputs$/,
      (m) => `${m[1]}：GPIO${m[2]} 只能输入，不能用作输出。`],
    [/^(.+): GPIO(\d+) does not exist on (.+)$/, (m) => `${m[1]}：${m[3]} 没有 GPIO${m[2]}。`],
    [/^(.+): invalid GPIO number (.+)$/, (m) => `${m[1]}：GPIO 编号 ${m[2]} 无效。`],
    [/^(.+) requires? Stage A feature '(\w+)'.*$/, (m) => `${m[1]} 需要在第 2 步启用功能模块 ${m[2]}。`],
    [/^(.+) requires? Stage B (CONFIG_\w+)=y$/, (m) => `${m[1]} 需要开启 ${m[2]}。`],
    [/^I2C 7-bit address (\S+) on '(.+)' is shared by multiple devices: (.+)$/,
      (m) => `I2C 总线 ${m[2]} 上的地址 ${m[1]} 被多个设备共用：${m[3]}。`],
    [/^(.+) name '(.+)' must be lowercase snake_case$/, (m) => `${m[1]} 的名称 ${m[2]} 须为小写字母加下划线。`],
    [/^Duplicate (?:or colliding )?(?:[\w/ ]+ )?name '(.+)'$/, (m) => `名称 ${m[1]} 重复。`],
  ];

  function describeIssue(issue) {
    if (issue.message.startsWith("Both LAN onboarding")) {
      return "两种首次配网通道均已关闭。请启用局域网或串口配网，除非设备已有凭据或支持扫码配网。";
    }
    if (issue.message.startsWith("Product ID")) return "产品标识须以小写字母开头，只能包含小写字母、数字和下划线。";
    const match = issue.message.match(/^GPIO(\d+) is assigned to multiple peripherals: (.+)$/);
    if (match) return "GPIO" + match[1] + " 重复分配给 " + match[2].split(" vs ").join(" 和 ") + "，请更换其中一个引脚。";
    for (const [pattern, render] of ISSUE_TRANSLATIONS) {
      const m = issue.message.match(pattern);
      if (m) return render(m);
    }
    return issue.message;
  }

  // Stage names come from model.py and peripherals.py; unknown stages fall back to step 2.
  const ISSUE_STEP_BY_STAGE = {
    "Board": 1, "Module Flash Spec": 1, "Module PSRAM Spec": 1, "WROVER PSRAM Pin Note": 1,
    "Flash Slot Overflow Risk": 4, "Tight Flash Headroom": 4, "4 MiB UI Recommendation": 4,
    "Provisioning Channel Warning": 4, "PSRAM Runtime Warning": 4,
    "Product Manifest": 5, "Profile Mismatch": 5,
    "External Driver Requires": 3, "Stage A Guarded Requires": 3, "Extra Component Dirs": 3,
  };
  const PERIPHERAL_STAGE = /GPIO|Peripheral|PSRAM Pin|Electrical|I2C|SPI LCD|OLED|Relay|Custom|UART|ADC2|Display Override|YAML|Chip Reserved Pin/;

  function issueStep(issue) {
    if (ISSUE_STEP_BY_STAGE[issue.stage]) return ISSUE_STEP_BY_STAGE[issue.stage];
    return PERIPHERAL_STAGE.test(issue.stage || "") ? 3 : 2;
  }

  function issuesByStep(ev) {
    const steps = {};
    for (const [kind, list] of [["errors", ev.errors], ["warnings", ev.warnings]]) {
      for (const issue of list) {
        const s = issueStep(issue);
        steps[s] ??= { errors: 0, warnings: 0 };
        steps[s][kind] += 1;
      }
    }
    return steps;
  }

  function wiringFieldFor(issue) {
    const pin = issue.message.match(/GPIO(\d+)/)?.[1];
    if (pin == null) return null;
    return [...$("wizPeriphMount").querySelectorAll('[aria-invalid="true"]')].find((el) => el.value === pin) || null;
  }

  function focusWiringField(issue) {
    const field = wiringFieldFor(issue) ||
      (issue.message ? null : $("wizPeriphMount").querySelector('[aria-invalid="true"]'));
    if (!field) return;
    const group = field.closest("details");
    if (group) group.open = true;
    field.focus({ preventScroll: true });
    field.scrollIntoView({ block: "center" });
  }

  function showWiringIssues(root, issues) {
    root.replaceChildren(...issues.map((issue) => {
      const linked = Boolean(wiringFieldFor(issue));
      const row = document.createElement(linked ? "button" : "div");
      row.className = "msg-item msg-err" + (linked ? " issue-link" : "");
      row.textContent = describeIssue(issue);
      if (linked) {
        row.type = "button";
        row.title = "定位到出错字段";
        row.addEventListener("click", () => focusWiringField(issue));
      }
      return row;
    }));
  }

  function showIssues(root, issues, style) {
    root.replaceChildren(...issues.map(issue => {
      const row = document.createElement("div");
      row.className = "msg-item " + style;
      row.textContent = describeIssue(issue);
      return row;
    }));
  }

  function markPinConflicts(mount, matrix) {
    const conflicts = new Map(matrix.filter(cell => cell.state === "conflict").map(cell => [cell.pin, cell.owners]));
    for (const el of mount.querySelectorAll("input[type=number], select[data-cbus-field]")) {
      const field = Object.entries(el.dataset).find(([name]) => name.endsWith("Field"))?.[1];
      if (!/^(pin|mosi|miso|sclk|cs|dc|rst|sda|scl|backlight_pin|rx_pin|tx_pin)$/.test(field)) continue;
      const owners = conflicts.get(Number(el.value));
      if (!owners) continue;
      const note = document.createElement("span");
      note.className = "field-error";
      note.id = mount.id + "-pin-" + mount.querySelectorAll(".field-error").length;
      note.textContent = owners.length > 1
        ? "GPIO" + el.value + " 冲突 · " + owners.map(name => name.split(".").pop()).join(" / ")
        : "GPIO" + el.value + " 已被 Flash 或 PSRAM 占用";
      el.setAttribute("aria-invalid", "true");
      el.setAttribute("aria-describedby", note.id);
      el.after(note);
    }
  }

  function locateIssue() {
    const ev = state.evaluation;
    if (!ev) return;
    const first = ev.errors[0] || ev.warnings[0];
    const wiring = ev.peripherals.pin_matrix.some(pin => pin.state === "conflict") || (first && issueStep(first) === 3);
    if (!wiring) {
      const target = first ? issueStep(first) : 4;
      setWizardStep(target);
      if (target === 5 && ev.errors.some(issue => issue.message.startsWith("Product ID"))) $("wizInputProductId").focus();
      return;
    }
    setWizardStep(3);
    focusWiringField(ev.errors.find(issue => issueStep(issue) === 3) || { message: "" });
  }

  function renderPeripheralsWorkbench(mountEl, ev) {
    if (!mountEl || !ev?.peripherals) return;
    const pe = ev.peripherals;
    const p = pe.normalized;
    const locked = ev.mode === "board" && state.experience !== "guided";
    const disAttr = locked ? "disabled" : "";

    const pinCellsHtml = pe.pin_matrix
      .map((cell) => {
        const ownerText = cell.owners.length > 0 ? cell.owners.join(" / ") : (cell.state === "input_only" ? "仅输入" : "空闲");
        const tip = `GPIO${cell.pin} [${cell.state}]\n占用: ${ownerText}${cell.note ? "\n说明: " + cell.note : ""}`;
        return `
          <div class="pin-cell pin-${escapeHtml(cell.state)}" data-pin-num="${cell.pin}" title="${escapeHtml(tip)}">
            <span class="pin-num">GPIO${cell.pin}</span>
            <span class="pin-owner">${escapeHtml(ownerText.replace("板载:", ""))}</span>
          </div>
        `;
      })
      .join("");

    const i2cChipsHtml = pe.i2c_devices.length
      ? pe.i2c_devices
          .map((d) => `<span class="dep-chip dep-on">${escapeHtml(d.name)} @ ${escapeHtml(d.addr)}</span>`)
          .join("")
      : '<span class="muted">当前总线上未挂载 I²C 外设</span>';

    const oled = p.display.oled;
    const lcd = p.display.spi_lcd;

    mountEl.innerHTML = `
      <div class="periph-layout">
        ${locked ? `
        <div class="notice-banner" style="margin:0">
          当前为「原厂 Board」模式，展示开发板固有引脚分配（只读）。切换到 <strong>声明式 Product</strong> 或 <strong>临时隔离配方</strong> 即可增删外接屏幕、按键、继电器并生成 <code>amend/</code> 硬件覆盖配置。
        </div>` : ""}

        <!-- Visual Chip GPIO Matrix & I2C Bus Map -->
        <div class="pinout-card">
          <div class="card-header">
            <h3>${escapeHtml(pe.chip_label)} 引脚占用与冲突体检矩阵 (${escapeHtml(ev.board.board)})</h3>
            <span class="badge">${pe.has_amend ? "已生成 Board Manager amend/" : "复用核心板默认引脚"}</span>
          </div>
          <div class="pinout-legend">
            <span class="legend-item"><i class="swatch" style="background:#38bdf8"></i>自定义外设占用</span>
            <span class="legend-item"><i class="swatch" style="background:#a78bfa"></i>核心板板载占用</span>
            <span class="legend-item"><i class="swatch" style="background:#1e293b;border:1px solid #475569"></i>空闲可用 GPIO</span>
            <span class="legend-item"><i class="swatch" style="border:1px dashed #f59e0b"></i>仅输入(无内部上拉)</span>
            <span class="legend-item"><i class="swatch" style="background:#7f1d1d"></i>Flash/PSRAM 禁区或冲突</span>
          </div>
          <div class="pin-grid">${pinCellsHtml}</div>
          <div class="i2c-bus-strip">
            <strong style="color:var(--accent)">I²C 总线 (Port ${pe.effective_i2c.port} · SDA=GPIO${pe.effective_i2c.sda}, SCL=GPIO${pe.effective_i2c.scl})：</strong>
            ${i2cChipsHtml}
          </div>
        </div>

        <div class="periph-cards-grid">
          <!-- Card 1: Display Peripheral (None / SSD1306 I2C OLED / ST7789 SPI LCD) -->
          <div class="card">
            <div class="card-header">
              <h3>1. 外接显示屏幕配置</h3>
              <span class="muted amend-file-tag" style="font-size:11px">devices_amend.yaml</span>
            </div>
            <div class="display-mode-pills">
              <div class="disp-pill ${p.display.kind === "none" ? "active" : ""}" data-disp-kind="none">无外接扩展屏</div>
              <div class="disp-pill ${p.display.kind === "ssd1306_oled" ? "active" : ""}" data-disp-kind="ssd1306_oled">I²C 单色屏 (OLED)</div>
              <div class="disp-pill ${p.display.kind === "spi_lcd" ? "active" : ""}" data-disp-kind="spi_lcd">SPI 彩屏 (ST7789)</div>
            </div>

            ${p.display.kind === "ssd1306_oled" ? `
            <div class="periph-form-grid">
              <div class="field">
                <label>控制器型号</label>
                <select data-oled-field="controller" ${disAttr}>
                  <option value="ssd1306" ${oled.controller === "ssd1306" ? "selected" : ""}>SSD1306 (0.96")</option>
                  <option value="sh1106" ${oled.controller === "sh1106" ? "selected" : ""}>SH1106 (1.3" 偏移2列)</option>
                </select>
              </div>
              <div class="field">
                <label>I²C 7-bit 地址</label>
                <select data-oled-field="i2c_addr" ${disAttr}>
                  <option value="0x3C" ${oled.i2c_addr.toUpperCase() === "0X3C" ? "selected" : ""}>0x3C (默认)</option>
                  <option value="0x3D" ${oled.i2c_addr.toUpperCase() === "0X3D" ? "selected" : ""}>0x3D (备选焊点)</option>
                </select>
              </div>
              <div class="field">
                <label>分辨率</label>
                <select data-oled-field="height" ${disAttr}>
                  <option value="64" ${Number(oled.height) === 64 ? "selected" : ""}>128 × 64</option>
                  <option value="32" ${Number(oled.height) === 32 ? "selected" : ""}>128 × 32</option>
                </select>
              </div>
              <div class="field">
                <label>列偏移 (column_offset)</label>
                <input type="number" min="0" max="8" value="${Number(oled.column_offset)}" data-oled-field="column_offset" ${disAttr} />
              </div>
              <div class="field">
                <label>I²C 速率</label>
                <select data-oled-field="scl_speed_hz" ${disAttr}>
                  <option value="400000" ${Number(oled.scl_speed_hz) === 400000 ? "selected" : ""}>400 kHz (高速)</option>
                  <option value="100000" ${Number(oled.scl_speed_hz) === 100000 ? "selected" : ""}>100 kHz (长线兼容)</option>
                </select>
              </div>
              <div class="field">
                <label>屏幕翻转</label>
                <label class="inline-toggle" style="margin-top:6px">
                  <input type="checkbox" ${oled.flip_horizontal && oled.flip_vertical ? "checked" : ""} data-oled-field="flip180" ${disAttr} />
                  <span>旋转 180°</span>
                </label>
              </div>
            </div>` : ""}

            ${p.display.kind === "spi_lcd" ? `
            <div class="periph-form-grid">
              <div class="field">
                <label>SPI 总线主机</label>
                <select data-lcd-field="spi_host" ${disAttr}>
                  ${ev.board.chip !== "esp32c3" ? `<option value="SPI3_HOST" ${lcd.spi_host === "SPI3_HOST" ? "selected" : ""}>SPI3_HOST</option>` : ""}
                  <option value="SPI2_HOST" ${lcd.spi_host === "SPI2_HOST" ? "selected" : ""}>SPI2_HOST</option>
                </select>
              </div>
              <div class="field">
                <label>宽度 (px)</label>
                <input type="number" min="80" max="480" value="${Number(lcd.width)}" data-lcd-field="width" ${disAttr} />
              </div>
              <div class="field">
                <label>高度 (px)</label>
                <input type="number" min="80" max="480" value="${Number(lcd.height)}" data-lcd-field="height" ${disAttr} />
              </div>
              <div class="field">
                <label>MOSI (SDA) GPIO</label>
                <input type="number" value="${Number(lcd.mosi)}" data-lcd-field="mosi" ${disAttr} />
              </div>
              <div class="field">
                <label>SCLK (SCL) GPIO</label>
                <input type="number" value="${Number(lcd.sclk)}" data-lcd-field="sclk" ${disAttr} />
              </div>
              <div class="field">
                <label>CS 片选 (-1 悬空)</label>
                <input type="number" value="${Number(lcd.cs)}" data-lcd-field="cs" ${disAttr} />
              </div>
              <div class="field">
                <label>DC 数据/命令 GPIO</label>
                <input type="number" value="${Number(lcd.dc)}" data-lcd-field="dc" ${disAttr} />
              </div>
              <div class="field">
                <label>RST 复位 (-1 无)</label>
                <input type="number" value="${Number(lcd.rst)}" data-lcd-field="rst" ${disAttr} />
              </div>
              <div class="field">
                <label>SPI 时钟 (MHz)</label>
                <select data-lcd-field="pclk_mhz" ${disAttr}>
                  <option value="20" ${Number(lcd.pclk_mhz) === 20 ? "selected" : ""}>20 MHz</option>
                  <option value="40" ${Number(lcd.pclk_mhz) === 40 ? "selected" : ""}>40 MHz</option>
                  <option value="80" ${Number(lcd.pclk_mhz) === 80 ? "selected" : ""}>80 MHz</option>
                </select>
              </div>
              <div class="field">
                <label>PWM 背光引脚</label>
                <input type="number" value="${Number(lcd.backlight_pin)}" data-lcd-field="backlight_pin" ${!lcd.backlight_enabled || locked ? "disabled" : ""} />
              </div>
              <div class="field">
                <label>默认亮度 (%)</label>
                <input type="number" min="5" max="100" value="${Number(lcd.backlight_percent)}" data-lcd-field="backlight_percent" ${!lcd.backlight_enabled || locked ? "disabled" : ""} />
              </div>
              <div class="field">
                <label>选项</label>
                <div style="display:flex;gap:8px;margin-top:5px">
                  <label class="inline-toggle"><input type="checkbox" ${lcd.backlight_enabled ? "checked" : ""} data-lcd-field="backlight_enabled" ${disAttr} /><span>背光</span></label>
                  <label class="inline-toggle"><input type="checkbox" ${lcd.invert_color ? "checked" : ""} data-lcd-field="invert_color" ${disAttr} /><span>反色</span></label>
                </div>
              </div>
            </div>` : ""}

            ${p.display.kind === "none" ? `
            <p class="muted" style="margin:10px 0 0;font-size:11.5px">
              ${ev.board.board === "rymcu_bigsmart"
                ? "使用 BigSmart 板载 320×240 ST7789 触控彩屏，无需额外 amend 屏幕定义。"
                : "当前为无屏模式；如需在面包板上接入 SSD1306 单色屏或 ST7789 SPI 彩屏，请点击上方对应卡片。"}
            </p>` : ""}
          </div>

          <!-- Card 2: I2C Master Bus & WS2812 RGB Pin Override -->
          <div class="card">
            <div class="card-header">
              <h3>2. I²C 主总线与板载 RGB 灯引脚重映射</h3>
              <span class="muted amend-file-tag" style="font-size:11px">peripherals_amend.yaml</span>
            </div>
            <label class="wiz-switch-row" style="margin-bottom:8px">
              <div>
                <div style="font-weight:600;font-size:12px">自定义改接 I²C 总线 (i2c_master) 引脚</div>
                <div class="muted" style="font-size:11px">供 AHT20/SHT3x 温湿度与 SSD1306 OLED 共线使用</div>
              </div>
              <input type="checkbox" data-i2c-field="override_pins" ${p.i2c_bus.override_pins ? "checked" : ""} ${disAttr} />
            </label>
            ${p.i2c_bus.override_pins ? `
            <div class="periph-form-grid" style="margin-bottom:10px">
              <div class="field">
                <label>I²C 控制器 Port</label>
                <select data-i2c-field="port" ${disAttr}>
                  <option value="0" ${Number(p.i2c_bus.port) === 0 ? "selected" : ""}>Port 0</option>
                  ${ev.board.chip !== "esp32c3" ? `<option value="1" ${Number(p.i2c_bus.port) === 1 ? "selected" : ""}>Port 1</option>` : ""}
                </select>
              </div>
              <div class="field">
                <label>SDA 数据引脚</label>
                <input type="number" value="${Number(p.i2c_bus.sda)}" data-i2c-field="sda" ${disAttr} />
              </div>
              <div class="field">
                <label>SCL 时钟引脚</label>
                <input type="number" value="${Number(p.i2c_bus.scl)}" data-i2c-field="scl" ${disAttr} />
              </div>
            </div>` : ""}

            <label class="wiz-switch-row">
              <div>
                <div style="font-weight:600;font-size:12px">重映射 WS2812 状态彩灯 (rgb_light) 引脚</div>
                <div class="muted" style="font-size:11px">自制 PCB 将状态灯改接到其他 GPIO 时启用</div>
              </div>
              <input type="checkbox" data-rgb-field="enabled" ${p.rgb_override.enabled ? "checked" : ""} ${disAttr} />
            </label>
            ${p.rgb_override.enabled ? `
            <div class="periph-form-grid">
              <div class="field">
                <label>WS2812 数据 GPIO</label>
                <input type="number" value="${Number(p.rgb_override.pin)}" data-rgb-field="pin" ${disAttr} />
              </div>
              <div class="field">
                <label>串联灯珠数</label>
                <input type="number" min="1" max="64" value="${Number(p.rgb_override.max_leds)}" data-rgb-field="max_leds" ${disAttr} />
              </div>
            </div>` : ""}
          </div>

          <!-- Card 3: External GPIO Buttons -->
          <div class="card">
            <div class="card-header">
              <h3>3. 外接 GPIO 功能按键 (${p.buttons.length} 个)</h3>
              <button class="btn btn-xs btn-secondary" data-action="add-button" ${disAttr}>+ 添加按键</button>
            </div>
            <p class="card-desc">板载 BOOT 键固定为 <code>source_id=0</code>（长按 5 秒恢复出厂）；外接按键按顺序分配 <code>source_id=1, 2...</code>，支持单击/双击/长按回调。</p>
            <div class="periph-row-list">
              ${p.buttons.length === 0 ? '<div class="muted" style="font-size:11.5px">暂未添加外接功能按键</div>' : ""}
              ${p.buttons
                .map(
                  (btn, idx) => `
                <div class="periph-item-row">
                  <div class="field">
                    <label>名称 (source_id=${idx + 1})</label>
                    <input type="text" value="${escapeHtml(btn.name)}" data-btn-idx="${idx}" data-btn-field="name" ${disAttr} />
                  </div>
                  <div class="field">
                    <label>GPIO 引脚</label>
                    <input type="number" value="${Number(btn.pin)}" data-btn-idx="${idx}" data-btn-field="pin" ${disAttr} />
                  </div>
                  <div class="field">
                    <label>触发电平</label>
                    <select data-btn-idx="${idx}" data-btn-field="active_level" ${disAttr}>
                      <option value="0" ${Number(btn.active_level) === 0 ? "selected" : ""}>按下接地 (0)</option>
                      <option value="1" ${Number(btn.active_level) === 1 ? "selected" : ""}>按下接高 (1)</option>
                    </select>
                  </div>
                  <div class="field">
                    <label>长按阈值 (ms)</label>
                    <input type="number" min="300" max="10000" value="${Number(btn.long_press_ms)}" data-btn-idx="${idx}" data-btn-field="long_press_ms" ${disAttr} />
                  </div>
                  <button class="btn-pane-close" data-action="del-button" data-idx="${idx}" title="删除该按键" ${disAttr}>×</button>
                </div>`
                )
                .join("")}
            </div>
          </div>

          <!-- Card 4: GPIO Relay Channels & Custom GPIOs -->
          <div class="card">
            <div class="card-header">
              <h3>4. GPIO 继电器与扩展 IO (${p.relays.length + p.custom_gpios.length} 个)</h3>
              <div style="display:flex;gap:5px">
                <button class="btn btn-xs btn-secondary" data-action="add-relay" ${disAttr}>+ 继电器</button>
                <button class="btn btn-xs btn-ghost" data-action="add-gpio" ${disAttr}>+ 通用 GPIO</button>
              </div>
            </div>
            <p class="card-desc">继电器通道自动生成上电防抖预锁存电平与 <code>GpioRelayDriver</code> 绑定代码，对接 <code>ActuatorHub</code>。</p>
            <div class="periph-row-list">
              ${p.relays.length === 0 && p.custom_gpios.length === 0
                ? '<div class="muted" style="font-size:11.5px">暂未添加继电器或自定义扩展 GPIO</div>'
                : ""}
              ${p.relays
                .map(
                  (rel, idx) => `
                <div class="periph-item-row">
                  <div class="field">
                    <label>继电器标识</label>
                    <input type="text" value="${escapeHtml(rel.name)}" data-rel-idx="${idx}" data-rel-field="name" ${disAttr} />
                  </div>
                  <div class="field">
                    <label>GPIO 引脚</label>
                    <input type="number" value="${Number(rel.pin)}" data-rel-idx="${idx}" data-rel-field="pin" ${disAttr} />
                  </div>
                  <div class="field">
                    <label>吸合极性</label>
                    <select data-rel-idx="${idx}" data-rel-field="active_high" ${disAttr}>
                      <option value="true" ${rel.active_high ? "selected" : ""}>高电平吸合</option>
                      <option value="false" ${!rel.active_high ? "selected" : ""}>低电平光耦吸合</option>
                    </select>
                  </div>
                  <div class="field">
                    <label>上电初始状态</label>
                    <select data-rel-idx="${idx}" data-rel-field="initial_on" ${disAttr}>
                      <option value="false" ${!rel.initial_on ? "selected" : ""}>默认断开 (安全)</option>
                      <option value="true" ${rel.initial_on ? "selected" : ""}>默认闭合</option>
                    </select>
                  </div>
                  <button class="btn-pane-close" data-action="del-relay" data-idx="${idx}" title="删除该继电器" ${disAttr}>×</button>
                </div>`
                )
                .join("")}
              ${p.custom_gpios
                .map(
                  (cg, idx) => `
                <div class="periph-item-row">
                  <div class="field">
                    <label>自定义 IO 名称</label>
                    <input type="text" value="${escapeHtml(cg.name)}" data-cg-idx="${idx}" data-cg-field="name" ${disAttr} />
                  </div>
                  <div class="field">
                    <label>GPIO 引脚</label>
                    <input type="number" value="${Number(cg.pin)}" data-cg-idx="${idx}" data-cg-field="pin" ${disAttr} />
                  </div>
                  <div class="field">
                    <label>方向模式</label>
                    <select data-cg-idx="${idx}" data-cg-field="mode" ${disAttr}>
                      <option value="OUTPUT" ${cg.mode === "OUTPUT" ? "selected" : ""}>OUTPUT 输出</option>
                      <option value="INPUT" ${cg.mode === "INPUT" ? "selected" : ""}>INPUT 输入</option>
                    </select>
                  </div>
                  <div class="field">
                    <label>默认电平</label>
                    <select data-cg-idx="${idx}" data-cg-field="default_level" ${disAttr}>
                      <option value="0" ${Number(cg.default_level) === 0 ? "selected" : ""}>低电平 (0)</option>
                      <option value="1" ${Number(cg.default_level) === 1 ? "selected" : ""}>高电平 (1)</option>
                    </select>
                  </div>
                  <button class="btn-pane-close" data-action="del-gpio" data-idx="${idx}" title="删除该 GPIO" ${disAttr}>×</button>
                </div>`
                )
                .join("")}
            </div>
          </div>

          <!-- Card 5: Generic Hardware Bus Builder (UART / ADC / LEDC PWM / I2C / SPI) -->
          <div class="card card-span-full">
            <div class="card-header">
              <h3>5. 通用底层外设总线构建器 (${(p.custom_buses || []).length} 路)</h3>
              <div class="bus-toolbar">
                <button class="btn btn-xs btn-secondary" data-action="add-bus" data-bus-kind="uart" ${disAttr}>+ UART 串口</button>
                <button class="btn btn-xs btn-secondary" data-action="add-bus" data-bus-kind="adc" ${disAttr}>+ ADC 模拟采样</button>
                <button class="btn btn-xs btn-secondary" data-action="add-bus" data-bus-kind="ledc" ${disAttr}>+ LEDC PWM</button>
                <button class="btn btn-xs btn-ghost" data-action="add-bus" data-bus-kind="i2c" ${disAttr}>+ 扩展 I²C</button>
                <button class="btn btn-xs btn-ghost" data-action="add-bus" data-bus-kind="spi" ${disAttr}>+ 扩展 SPI</button>
              </div>
            </div>
            <p class="card-desc">声明串口传感器、模拟电压采样、舵机/调光 PWM 或第二路 I²C/SPI 总线，自动校验芯片控制器端口与 ADC1/ADC2 合法模拟引脚，并纳入上方 GPIO 矩阵冲突体检。</p>
            <div class="periph-row-list">
              ${(p.custom_buses || []).length === 0
                ? '<div class="muted" style="font-size:11.5px">暂未添加自定义底层总线（点击右上角按钮可一键添加 UART / ADC / PWM / I²C / SPI）</div>'
                : ""}
              ${(p.custom_buses || [])
                .map(
                  (bus, idx) => `
                <div class="custom-bus-box">
                  <div class="custom-box-head">
                    <div style="display:flex;align-items:center;gap:8px">
                      <span class="bus-kind-tag">${escapeHtml((bus.kind || "uart").toUpperCase())}</span>
                      <span class="muted" style="font-size:11px">通过 <code>esp_board_manager_get_periph_handle("${escapeHtml(bus.name)}", &amp;h)</code> 获取句柄</span>
                    </div>
                    <button class="btn-pane-close" data-action="del-bus" data-idx="${idx}" title="删除该总线" ${disAttr}>×</button>
                  </div>
                  <div class="custom-bus-grid">
                    ${renderCustomBusFieldsHtml(bus, idx, ev, disAttr)}
                  </div>
                </div>`
                )
                .join("")}
            </div>
          </div>

          <!-- Card 6: Generic Custom Device Builder -->
          <div class="card card-span-full">
            <div class="card-header">
              <h3>6. 通用 <code>type: custom</code> 自定义设备构建器 (${(p.custom_devices || []).length} 个)</h3>
              <div class="bus-toolbar">
                <button class="btn btn-xs btn-secondary" data-action="add-cdev" data-tpl="i2c" ${disAttr}>+ I²C 自定义设备</button>
                <button class="btn btn-xs btn-secondary" data-action="add-cdev" data-tpl="uart" ${disAttr}>+ UART 串口设备</button>
                <button class="btn btn-xs btn-secondary" data-action="add-cdev" data-tpl="adc" ${disAttr}>+ ADC/PWM 设备</button>
                <button class="btn btn-xs btn-ghost" data-action="add-cdev" data-tpl="blank" ${disAttr}>+ 空设备定义</button>
              </div>
            </div>
            <p class="card-desc">在 <code>devices_amend.yaml</code> 中定义任意外设芯片参数与绑定总线；Board Manager 将自动生成强类型 C 结构体 <code>dev_custom_&lt;name&gt;_config_t</code>（<code>gen_board_device_custom.h</code>），让业务 C++ 代码彻底告别硬编码引脚与地址。</p>
            <div class="periph-row-list">
              ${(p.custom_devices || []).length === 0
                ? '<div class="muted" style="font-size:11.5px">暂未定义通用自定义设备（可一键创建 BME280/BH1750 I²C 传感器、PMS7003/Modbus 串口设备或 ADC/PWM 执行器描述）</div>'
                : ""}
              ${(p.custom_devices || [])
                .map((cdev, idx) => {
                  const summary = (pe.custom_device_summaries || [])[idx] || {};
                  const structName = summary.c_struct_name || `dev_custom_${cdev.name || "device"}_config_t`;
                  const boundSet = new Set(cdev.peripherals || []);
                  const availPills = (pe.available_peripherals || [])
                    .map((ap) => {
                      const on = boundSet.has(ap.name);
                      return `<span class="bind-pill ${on ? "active" : ""}" data-action="toggle-cdev-periph" data-dev-idx="${idx}" data-periph="${escapeHtml(ap.name)}" title="点击绑定/解绑底层外设 ${escapeHtml(ap.name)} (${escapeHtml(ap.type)})">${on ? "✓" : "+"} ${escapeHtml(ap.name)} <small style="opacity:0.7">[${escapeHtml(ap.type)}]</small></span>`;
                    })
                    .join("");
                  const paramsHtml = (cdev.params || [])
                    .map(
                      (prm, pidx) => `
                    <div class="param-row">
                      <input type="text" placeholder="参数名 (如 sample_ms)" value="${escapeHtml(prm.key)}" data-cprm-dev="${idx}" data-cprm-idx="${pidx}" data-cprm-field="key" ${disAttr} />
                      <select data-cprm-dev="${idx}" data-cprm-idx="${pidx}" data-cprm-field="type" ${disAttr}>
                        <option value="int" ${prm.type === "int" ? "selected" : ""}>int 整数</option>
                        <option value="hex" ${prm.type === "hex" ? "selected" : ""}>hex 十六进制</option>
                        <option value="float" ${prm.type === "float" ? "selected" : ""}>float 浮点</option>
                        <option value="bool" ${prm.type === "bool" ? "selected" : ""}>bool 布尔</option>
                        <option value="string" ${prm.type === "string" ? "selected" : ""}>string 字符串</option>
                      </select>
                      ${prm.type === "bool" ? `
                      <select data-cprm-dev="${idx}" data-cprm-idx="${pidx}" data-cprm-field="value" ${disAttr}>
                        <option value="true" ${String(prm.value) === "true" ? "selected" : ""}>true</option>
                        <option value="false" ${String(prm.value) !== "true" ? "selected" : ""}>false</option>
                      </select>` : `
                      <input type="text" placeholder="参数值" value="${escapeHtml(String(prm.value ?? ""))}" data-cprm-dev="${idx}" data-cprm-idx="${pidx}" data-cprm-field="value" ${disAttr} />`}
                      <button class="btn-pane-close" data-action="del-cdev-param" data-dev-idx="${idx}" data-param-idx="${pidx}" title="删除该配置项" ${disAttr}>×</button>
                    </div>`
                    )
                    .join("");
                  return `
                  <div class="custom-dev-box">
                    <div class="custom-box-head">
                      <div style="display:flex;align-items:center;gap:8px;flex-wrap:wrap">
                        <span class="struct-tag">生成 C 结构体: ${escapeHtml(structName)}</span>
                        ${(summary.c_fields || []).length ? `<span class="muted" style="font-size:10.5px;font-family:var(--font-mono)">{ ${escapeHtml(summary.c_fields.join(" "))} }</span>` : ""}
                      </div>
                      <button class="btn-pane-close" data-action="del-cdev" data-idx="${idx}" title="删除该自定义设备" ${disAttr}>×</button>
                    </div>
                    <div class="custom-bus-grid">
                      <div class="field">
                        <label>设备名称 (name)</label>
                        <input type="text" value="${escapeHtml(cdev.name)}" data-cdev-idx="${idx}" data-cdev-field="name" ${disAttr} />
                      </div>
                      <div class="field">
                        <label>芯片型号标识 (chip)</label>
                        <input type="text" value="${escapeHtml(cdev.chip || "custom")}" data-cdev-idx="${idx}" data-cdev-field="chip" ${disAttr} />
                      </div>
                      <div class="field">
                        <label>I²C 7-bit 地址 (选填，参与地址冲突体检)</label>
                        <input type="text" placeholder="如 0x76 (非 I²C 设备留空)" value="${escapeHtml(cdev.i2c_addr || "")}" data-cdev-idx="${idx}" data-cdev-field="i2c_addr" ${disAttr} />
                      </div>
                      <div class="field">
                        <label>初始化时机</label>
                        <label class="inline-toggle" style="margin-top:6px">
                          <input type="checkbox" ${cdev.init_skip !== false ? "checked" : ""} data-cdev-idx="${idx}" data-cdev-field="init_skip" ${disAttr} />
                          <span>init_skip (C++ 按需初始化)</span>
                        </label>
                      </div>
                    </div>
                    <div class="bind-periph-strip">
                      <span class="muted" style="font-size:11px">绑定外设句柄 (peripherals)：</span>
                      ${availPills || '<span class="muted" style="font-size:11px">无可用外设</span>'}
                    </div>
                    <div class="param-table">
                      <div style="display:flex;align-items:center;justify-content:space-between">
                        <span class="muted" style="font-size:11px">自定义 <code>config:</code> 强类型键值表 (${(cdev.params || []).length} 项)：</span>
                        <button class="btn btn-xs btn-ghost" data-action="add-cdev-param" data-dev-idx="${idx}" ${disAttr}>+ 添加配置参数</button>
                      </div>
                      ${paramsHtml}
                    </div>
                  </div>`;
                })
                .join("")}
            </div>

            ${pe.custom_cpp_preview ? `
            <details class="cpp-preview-details">
              <summary>
                <span>📄 查看自动生成的 C++20 零硬编码配置与句柄读取代码 (gen_board_device_custom.h)</span>
                <button type="button" class="btn btn-xs btn-ghost" data-action="copy-custom-cpp">复制 C++ 代码</button>
              </summary>
              <pre class="code-block" style="margin-top:7px;max-height:210px">${escapeHtml(pe.custom_cpp_preview)}</pre>
            </details>` : ""}
          </div>

          <!-- Card 7: External Driver Dependencies (product.json) & Lossless Raw YAML Pass-Through -->
          <div class="card card-span-full">
            <div class="card-header">
              <h3>7. 外部驱动依赖 (<code>product.json</code>) 与原生 YAML 无损透传</h3>
              <span class="muted" style="font-size:11px">requires / extra_component_dirs / raw amend</span>
            </div>
            <div class="custom-ext-grid">
              <div>
                <div class="field" style="margin-bottom:8px">
                  <label>外部 ESP-IDF / 自定义驱动组件依赖 (<code>requires</code>，逗号分隔)</label>
                  <input type="text" placeholder="如: esp_adc, bme280_driver" value="${escapeHtml((state.draft.requires || []).join(", "))}" data-ext-manifest="requires" ${disAttr} />
                  <div class="quick-req-chips">
                    ${["esp_adc", "esp_driver_uart", "esp_driver_i2c", "esp_driver_ledc", "esp_driver_spi", "esp_timer"].map((comp) => {
                      const has = (state.draft.requires || []).includes(comp);
                      return `<span class="quick-req-chip ${has ? "active" : ""}" data-action="toggle-req-chip" data-comp="${comp}">${has ? "✓" : "+"} ${comp}</span>`;
                    }).join("")}
                  </div>
                </div>
                <div class="field">
                  <label>产品专有组件搜索目录 (<code>extra_component_dirs</code>，仓库相对路径，逗号分隔)</label>
                  <input type="text" placeholder="如: products/${escapeHtml(state.draft.product || "my_node")}/components" value="${escapeHtml((state.draft.extra_component_dirs || []).join(", "))}" data-ext-manifest="extra_component_dirs" ${disAttr} />
                </div>
              </div>
              <div>
                <div class="field" style="margin-bottom:7px">
                  <label><code>peripherals_amend.yaml</code> 原生附加块（如 RMT / MCPWM / PCNT / I2S，反向解析与保存时无损保留）</label>
                  <textarea class="yaml-textarea" placeholder="- name: rmt_ir_tx&#10;  type: rmt&#10;  config: ..." data-raw-yaml="extra_peripherals_yaml" spellcheck="false" ${disAttr}>${escapeHtml(p.extra_peripherals_yaml || "")}</textarea>
                </div>
                <div class="field">
                  <label><code>devices_amend.yaml</code> 原生附加块（如复杂嵌套配置设备，无损透传合并）</label>
                  <textarea class="yaml-textarea" placeholder="- name: custom_complex_dev&#10;  type: custom&#10;  config: ..." data-raw-yaml="extra_devices_yaml" spellcheck="false" ${disAttr}>${escapeHtml(p.extra_devices_yaml || "")}</textarea>
                </div>
              </div>
            </div>
          </div>
        </div>
      </div>
    `;

    labelFields(mountEl);
    markPinConflicts(mountEl, pe.pin_matrix);
    if (mountEl === $("wizPeriphMount")) {
      $("wizPinMatrix").replaceChildren(mountEl.querySelector(".pinout-card"));
      const grid = mountEl.querySelector(".periph-cards-grid");
      const advanced = document.createElement("details");
      advanced.className = "disclosure card-span-full";
      advanced.innerHTML = "<summary>高级设置 · 总线、自定义设备、驱动与 YAML</summary>";
      advanced.open = Boolean(state.advancedOpen);
      advanced.addEventListener("toggle", () => {
        if (advanced.isConnected) state.advancedOpen = advanced.open;
      });
      advanced.append(...grid.querySelectorAll(":scope > .card-span-full"));
      grid.append(advanced);
      showWiringIssues($("wizWiringErrors"), ev.errors.filter((issue) => issueStep(issue) === 3));
    }

    // Bidirectional hover sync between 2D GPIO Matrix tiles and 3D PCB pins
    const pins = mountEl === $("wizPeriphMount") ? $("wizPinMatrix") : mountEl;
    pins.querySelectorAll(".pin-cell[data-pin-num]").forEach((tile) => {
      const pnum = Number(tile.dataset.pinNum);
      tile.addEventListener("mouseenter", () => window.RodakBoard3D?.highlightGpio(pnum));
      tile.addEventListener("mouseleave", () => window.RodakBoard3D?.highlightGpio(null));
    });

    // Bind Display Mode Pills
    mountEl.querySelectorAll("[data-disp-kind]").forEach((el) => {
      if (!locked) enableKeyboardButton(el);
      el.setAttribute("aria-pressed", String(el.classList.contains("active")));
      el.addEventListener("click", () => {
        if (locked) return;
        const nextKind = el.dataset.dispKind;
        const autoDeps = $("chkAutoDeps").checked || state.experience === "guided";
        mutatePeripherals(ev, (targetP) => {
          const prevKind = targetP.display.kind;
          targetP.display.kind = nextKind;
          if (nextKind === "ssd1306_oled") {
            if (autoDeps && !state.draft.features.includes("iot_kit")) applyAutoDependencies("iot_kit", true);
            state.draft.stage_b.CONFIG_RODAKOS_IOT_DRIVER_SSD1306 = true;
            state.draft.capabilities.compact_display = false;
            if (
              autoDeps &&
              prevKind === "spi_lcd" &&
              !ev.board.base_hardware?.has_builtin_display &&
              !["apps", "appearance", "motion", "rtc"].some((f) => state.draft.features.includes(f))
            ) {
              applyAutoDependencies("ui", false);
            } else if (autoDeps) {
              syncProfileFromFeatures();
            }
          } else if (nextKind === "spi_lcd") {
            if (autoDeps && !state.draft.features.includes("ui")) applyAutoDependencies("ui", true);
            if (
              (ev.board.chip === "esp32c3" && targetP.display.spi_lcd.spi_host === "SPI3_HOST") ||
              (prevKind !== "spi_lcd" &&
                ev.board.chip !== "esp32s3" &&
                targetP.display.spi_lcd.mosi === 11 &&
                targetP.display.spi_lcd.sclk === 12)
            ) {
              targetP.display.spi_lcd = {
                ...targetP.display.spi_lcd,
                ...defaultSpiLcdForChip(ev.board.chip),
              };
            }
            if (!state.draft.features.includes("apps")) {
              state.draft.capabilities.compact_display = true;
              if (autoDeps) state.draft.profile = "hybrid-aiot";
            } else if (autoDeps) {
              syncProfileFromFeatures();
            }
          } else {
            state.draft.capabilities.compact_display = false;
            if (
              autoDeps &&
              prevKind === "spi_lcd" &&
              !ev.board.base_hardware?.has_builtin_display &&
              !["apps", "appearance", "motion", "rtc"].some((f) => state.draft.features.includes(f))
            ) {
              applyAutoDependencies("ui", false);
            } else if (autoDeps) {
              syncProfileFromFeatures();
            }
          }
        });
      });
    });

    // Bind OLED fields
    mountEl.querySelectorAll("[data-oled-field]").forEach((el) => {
      el.addEventListener("change", () => {
        const f = el.dataset.oledField;
        mutatePeripherals(ev, (targetP) => {
          if (f === "controller") {
            targetP.display.oled.controller = el.value;
            targetP.display.oled.column_offset = el.value === "sh1106" ? 2 : 0;
          } else if (f === "flip180") {
            targetP.display.oled.flip_horizontal = el.checked;
            targetP.display.oled.flip_vertical = el.checked;
          } else if (["height", "column_offset", "scl_speed_hz"].includes(f)) {
            targetP.display.oled[f] = Number(el.value);
          } else {
            targetP.display.oled[f] = el.value;
          }
        });
      });
    });

    // Bind SPI LCD fields
    mountEl.querySelectorAll("[data-lcd-field]").forEach((el) => {
      el.addEventListener("change", () => {
        const f = el.dataset.lcdField;
        mutatePeripherals(ev, (targetP) => {
          if (el.type === "checkbox") targetP.display.spi_lcd[f] = el.checked;
          else if (f === "spi_host") targetP.display.spi_lcd[f] = el.value;
          else targetP.display.spi_lcd[f] = Number(el.value);
        });
      });
    });

    // Bind I2C bus fields
    mountEl.querySelectorAll("[data-i2c-field]").forEach((el) => {
      el.addEventListener("change", () => {
        const f = el.dataset.i2cField;
        mutatePeripherals(ev, (targetP) => {
          if (el.type === "checkbox") targetP.i2c_bus[f] = el.checked;
          else targetP.i2c_bus[f] = Number(el.value);
        });
      });
    });

    // Bind RGB override fields
    mountEl.querySelectorAll("[data-rgb-field]").forEach((el) => {
      el.addEventListener("change", () => {
        const f = el.dataset.rgbField;
        mutatePeripherals(ev, (targetP) => {
          if (el.type === "checkbox") targetP.rgb_override[f] = el.checked;
          else targetP.rgb_override[f] = Number(el.value);
        });
      });
    });

    // Bind Add / Delete actions for Buttons, Relays, Custom GPIOs
    mountEl.querySelector("[data-action='add-button']")?.addEventListener("click", () => {
      const freePin = pickFirstFreeGpio(ev);
      mutatePeripherals(ev, (targetP) => {
        const idx = targetP.buttons.length + 1;
        targetP.buttons.push({
          name: idx === 1 ? "user_button" : `user_button_${idx}`,
          pin: freePin,
          active_level: 0,
          pull_up: true,
          short_press_ms: 180,
          long_press_ms: 1500,
        });
        state.draft.capabilities.board_buttons = true;
      });
    });
    mountEl.querySelectorAll("[data-action='del-button']").forEach((btn) => {
      btn.addEventListener("click", () => {
        const idx = Number(btn.dataset.idx);
        mutatePeripherals(ev, (targetP) => targetP.buttons.splice(idx, 1));
      });
    });
    mountEl.querySelectorAll("[data-btn-field]").forEach((el) => {
      el.addEventListener("change", () => {
        const idx = Number(el.dataset.btnIdx);
        const f = el.dataset.btnField;
        mutatePeripherals(ev, (targetP) => {
          if (!targetP.buttons[idx]) return;
          if (f === "name") targetP.buttons[idx].name = el.value.trim();
          else if (f === "active_level") {
            const lvl = Number(el.value);
            targetP.buttons[idx].active_level = lvl;
            targetP.buttons[idx].pull_up = lvl === 0;
          } else targetP.buttons[idx][f] = Number(el.value);
        });
      });
    });

    mountEl.querySelector("[data-action='add-relay']")?.addEventListener("click", () => {
      const freePin = pickFirstFreeGpio(ev, [5, 6, 7, 16, 18, 23, 25, 26, 27, 32, 33, 4]);
      mutatePeripherals(ev, (targetP) => {
        const idx = targetP.relays.length + 1;
        targetP.relays.push({
          name: `relay_${idx}`,
          pin: freePin,
          active_high: true,
          initial_on: false,
        });
        if (!state.draft.features.includes("iot_kit")) applyAutoDependencies("iot_kit", true);
        state.draft.stage_b.CONFIG_RODAKOS_IOT_DRIVER_RELAY = true;
        state.draft.stage_b.CONFIG_RODAKOS_IOT_ACTUATOR_HUB = true;
        state.draft.capabilities.relay_actuator = true;
      });
    });
    mountEl.querySelectorAll("[data-action='del-relay']").forEach((btn) => {
      btn.addEventListener("click", () => {
        const idx = Number(btn.dataset.idx);
        mutatePeripherals(ev, (targetP) => {
          targetP.relays.splice(idx, 1);
          if (targetP.relays.length === 0) state.draft.capabilities.relay_actuator = false;
        });
      });
    });
    mountEl.querySelectorAll("[data-rel-field]").forEach((el) => {
      el.addEventListener("change", () => {
        const idx = Number(el.dataset.relIdx);
        const f = el.dataset.relField;
        mutatePeripherals(ev, (targetP) => {
          if (!targetP.relays[idx]) return;
          if (f === "name") targetP.relays[idx].name = el.value.trim();
          else if (f === "pin") targetP.relays[idx].pin = Number(el.value);
          else targetP.relays[idx][f] = el.value === "true";
        });
      });
    });

    mountEl.querySelector("[data-action='add-gpio']")?.addEventListener("click", () => {
      const freePin = pickFirstFreeGpio(ev);
      mutatePeripherals(ev, (targetP) => {
        const idx = targetP.custom_gpios.length + 1;
        targetP.custom_gpios.push({
          name: `gpio_ext_${idx}`,
          pin: freePin,
          mode: "OUTPUT",
          pull_up: false,
          pull_down: false,
          default_level: 0,
        });
      });
    });
    mountEl.querySelectorAll("[data-action='del-gpio']").forEach((btn) => {
      btn.addEventListener("click", () => {
        const idx = Number(btn.dataset.idx);
        mutatePeripherals(ev, (targetP) => targetP.custom_gpios.splice(idx, 1));
      });
    });
    mountEl.querySelectorAll("[data-cg-field]").forEach((el) => {
      el.addEventListener("change", () => {
        const idx = Number(el.dataset.cgIdx);
        const f = el.dataset.cgField;
        mutatePeripherals(ev, (targetP) => {
          if (!targetP.custom_gpios[idx]) return;
          if (f === "name" || f === "mode") targetP.custom_gpios[idx][f] = el.value.trim();
          else targetP.custom_gpios[idx][f] = Number(el.value);
        });
      });
    });

    // Bind Card 5: Generic Custom Buses (UART / ADC / LEDC / I2C / SPI)
    mountEl.querySelectorAll("[data-action='add-bus']").forEach((btn) => {
      btn.addEventListener("click", () => {
        if (locked) return;
        const bkind = btn.dataset.busKind;
        const chip = ev.board.chip;
        if (bkind === "i2c" && chip === "esp32c3") {
          showToast("ESP32-C3 仅内置 1 个 I²C 控制器 (Port 0，已由 i2c_master 使用)；多传感器可直接挂载在 i2c_master 共线上。");
          return;
        }
        mutatePeripherals(ev, (targetP) => {
          if (!Array.isArray(targetP.custom_buses)) targetP.custom_buses = [];
          const n = targetP.custom_buses.filter((b) => b.kind === bkind).length + 1;
          if (bkind === "uart") {
            const [txPin, rxPin] = pickMultipleFreeGpios(ev, 2);
            targetP.custom_buses.push({
              kind: "uart",
              name: n === 1 ? "uart_sensor" : `uart_sensor_${n}`,
              uart_num: pickNextFreeUartPort(targetP, chip),
              tx_pin: txPin,
              rx_pin: rxPin,
              rts_pin: -1,
              cts_pin: -1,
              baud_rate: 9600,
              uart_mode: "UART_MODE_UART",
              rx_buffer_size: 1024,
              tx_buffer_size: 256,
            });
          } else if (bkind === "adc") {
            const adcPin = pickFirstFreeAdcGpio(ev);
            targetP.custom_buses.push({
              kind: "adc",
              name: n === 1 ? "adc_sensor" : `adc_sensor_${n}`,
              pin: adcPin,
              atten: "ADC_ATTEN_DB_12",
              bit_width: "ADC_BITWIDTH_DEFAULT",
            });
          } else if (bkind === "ledc") {
            const pwmPin = pickFirstFreeGpio(ev);
            const ch = pickNextFreeLedcChannel(targetP);
            targetP.custom_buses.push({
              kind: "ledc",
              name: n === 1 ? "pwm_out" : `pwm_out_${n}`,
              pin: pwmPin,
              freq_hz: 5000,
              channel: ch,
              timer: Math.min(3, ch),
              duty_resolution: "LEDC_TIMER_10_BIT",
              duty: 0,
              output_invert: false,
            });
          } else if (bkind === "i2c") {
            const [sdaPin, sclPin] = pickMultipleFreeGpios(ev, 2);
            targetP.custom_buses.push({
              kind: "i2c",
              name: n === 1 ? "i2c_ext" : `i2c_ext_${n}`,
              port: 1,
              sda: sdaPin,
              scl: sclPin,
              enable_internal_pullup: true,
            });
          } else if (bkind === "spi") {
            const [sclkPin, mosiPin, misoPin] = pickMultipleFreeGpios(ev, 3);
            const usedSpi3 = targetP.display?.kind === "spi_lcd" && targetP.display?.spi_lcd?.spi_host === "SPI3_HOST";
            targetP.custom_buses.push({
              kind: "spi",
              name: n === 1 ? "spi_ext" : `spi_ext_${n}`,
              spi_host: usedSpi3 || chip === "esp32c3" ? "SPI2_HOST" : "SPI3_HOST",
              sclk: sclkPin,
              mosi: mosiPin,
              miso: misoPin,
              max_transfer_sz: 4092,
            });
          }
        });
      });
    });

    mountEl.querySelectorAll("[data-action='del-bus']").forEach((btn) => {
      btn.addEventListener("click", () => {
        const idx = Number(btn.dataset.idx);
        mutatePeripherals(ev, (targetP) => targetP.custom_buses?.splice(idx, 1));
      });
    });

    mountEl.querySelectorAll("[data-cbus-field]").forEach((el) => {
      el.addEventListener("change", () => {
        const idx = Number(el.dataset.cbusIdx);
        const f = el.dataset.cbusField;
        mutatePeripherals(ev, (targetP) => {
          const bus = targetP.custom_buses?.[idx];
          if (!bus) return;
          if (["name", "uart_mode", "atten", "duty_resolution", "spi_host"].includes(f)) {
            bus[f] = el.value.trim();
          } else {
            bus[f] = Number(el.value);
          }
        });
      });
    });

    // Bind Card 6: Generic `type: custom` Devices
    mountEl.querySelectorAll("[data-action='add-cdev']").forEach((btn) => {
      btn.addEventListener("click", () => {
        if (locked) return;
        const tpl = btn.dataset.tpl;
        mutatePeripherals(ev, (targetP) => {
          if (!Array.isArray(targetP.custom_devices)) targetP.custom_devices = [];
          const idx = targetP.custom_devices.length + 1;
          if (tpl === "i2c") {
            const usedAddrs = new Set((ev.peripherals.i2c_devices || []).map((d) => d.addr.toUpperCase()));
            const candAddr = ["0x76", "0x23", "0x48", "0x68", "0x5A"].find((a) => !usedAddrs.has(a)) || "0x76";
            targetP.custom_devices.push({
              name: idx === 1 ? "env_bme280" : `i2c_sensor_${idx}`,
              chip: "bme280",
              init_skip: true,
              i2c_addr: candAddr,
              peripherals: ["i2c_master"],
              params: [
                { key: "sample_interval_ms", type: "int", value: 2000 },
                { key: "oversampling", type: "int", value: 4 },
              ],
            });
          } else if (tpl === "uart") {
            if (!Array.isArray(targetP.custom_buses)) targetP.custom_buses = [];
            let uartBus = targetP.custom_buses.find((b) => b.kind === "uart");
            if (!uartBus) {
              const [txPin, rxPin] = pickMultipleFreeGpios(ev, 2);
              uartBus = {
                kind: "uart",
                name: "uart_sensor",
                uart_num: pickNextFreeUartPort(targetP, ev.board.chip),
                tx_pin: txPin,
                rx_pin: rxPin,
                rts_pin: -1,
                cts_pin: -1,
                baud_rate: 9600,
                uart_mode: "UART_MODE_UART",
                rx_buffer_size: 1024,
                tx_buffer_size: 256,
              };
              targetP.custom_buses.push(uartBus);
            }
            targetP.custom_devices.push({
              name: idx === 1 ? "pm25_sensor" : `uart_device_${idx}`,
              chip: "pms7003",
              init_skip: true,
              i2c_addr: "",
              peripherals: [uartBus.name],
              params: [
                { key: "frame_timeout_ms", type: "int", value: 1500 },
                { key: "passive_mode", type: "bool", value: false },
              ],
            });
          } else if (tpl === "adc") {
            if (!Array.isArray(targetP.custom_buses)) targetP.custom_buses = [];
            let adcBus = targetP.custom_buses.find((b) => b.kind === "adc");
            if (!adcBus) {
              adcBus = {
                kind: "adc",
                name: "adc_sensor",
                pin: pickFirstFreeAdcGpio(ev),
                atten: "ADC_ATTEN_DB_12",
                bit_width: "ADC_BITWIDTH_DEFAULT",
              };
              targetP.custom_buses.push(adcBus);
            }
            targetP.custom_devices.push({
              name: idx === 1 ? "analog_probe" : `analog_dev_${idx}`,
              chip: "ntc_thermistor",
              init_skip: true,
              i2c_addr: "",
              peripherals: [adcBus.name],
              params: [
                { key: "pullup_ohms", type: "int", value: 10000 },
                { key: "beta_coeff", type: "float", value: 3950.0 },
              ],
            });
          } else {
            targetP.custom_devices.push({
              name: `custom_dev_${idx}`,
              chip: "custom",
              init_skip: true,
              i2c_addr: "",
              peripherals: [],
              params: [{ key: "poll_ms", type: "int", value: 1000 }],
            });
          }
        });
      });
    });

    mountEl.querySelectorAll("[data-action='del-cdev']").forEach((btn) => {
      btn.addEventListener("click", () => {
        const idx = Number(btn.dataset.idx);
        mutatePeripherals(ev, (targetP) => targetP.custom_devices?.splice(idx, 1));
      });
    });

    mountEl.querySelectorAll("[data-cdev-field]").forEach((el) => {
      el.addEventListener("change", () => {
        const idx = Number(el.dataset.cdevIdx);
        const f = el.dataset.cdevField;
        mutatePeripherals(ev, (targetP) => {
          const cdev = targetP.custom_devices?.[idx];
          if (!cdev) return;
          if (f === "init_skip") cdev.init_skip = el.checked;
          else cdev[f] = el.value.trim();
        });
      });
    });

    mountEl.querySelectorAll("[data-action='toggle-cdev-periph']").forEach((pill) => {
      pill.addEventListener("click", () => {
        if (locked) return;
        const idx = Number(pill.dataset.devIdx);
        const pname = pill.dataset.periph;
        mutatePeripherals(ev, (targetP) => {
          const cdev = targetP.custom_devices?.[idx];
          if (!cdev) return;
          const set = new Set(cdev.peripherals || []);
          if (set.has(pname)) set.delete(pname);
          else set.add(pname);
          cdev.peripherals = Array.from(set);
        });
      });
    });

    mountEl.querySelectorAll("[data-action='add-cdev-param']").forEach((btn) => {
      btn.addEventListener("click", () => {
        const idx = Number(btn.dataset.devIdx);
        mutatePeripherals(ev, (targetP) => {
          const cdev = targetP.custom_devices?.[idx];
          if (!cdev) return;
          if (!Array.isArray(cdev.params)) cdev.params = [];
          const pnum = cdev.params.length + 1;
          cdev.params.push({ key: `param_${pnum}`, type: "int", value: 100 });
        });
      });
    });

    mountEl.querySelectorAll("[data-action='del-cdev-param']").forEach((btn) => {
      btn.addEventListener("click", () => {
        const didx = Number(btn.dataset.devIdx);
        const pidx = Number(btn.dataset.paramIdx);
        mutatePeripherals(ev, (targetP) => {
          targetP.custom_devices?.[didx]?.params?.splice(pidx, 1);
        });
      });
    });

    mountEl.querySelectorAll("[data-cprm-field]").forEach((el) => {
      el.addEventListener("change", () => {
        const didx = Number(el.dataset.cprmDev);
        const pidx = Number(el.dataset.cprmIdx);
        const f = el.dataset.cprmField;
        mutatePeripherals(ev, (targetP) => {
          const prm = targetP.custom_devices?.[didx]?.params?.[pidx];
          if (!prm) return;
          if (f === "type") {
            prm.type = el.value;
            if (el.value === "bool") prm.value = true;
            else if (el.value === "hex") prm.value = "0x01";
            else if (el.value === "float") prm.value = 1.0;
            else if (el.value === "int") prm.value = 100;
            else prm.value = "default";
          } else if (f === "key") {
            prm.key = el.value.trim();
          } else {
            if (prm.type === "bool") prm.value = el.value === "true";
            else prm.value = el.value;
          }
        });
      });
    });

    mountEl.querySelector("[data-action='copy-custom-cpp']")?.addEventListener("click", async (e) => {
      e.preventDefault();
      e.stopPropagation();
      try {
        await navigator.clipboard.writeText(pe.custom_cpp_preview || "");
        showToast("已复制 C++20 自定义外设读取代码");
      } catch (_err) {
        showToast("复制失败，请展开代码框手动复制");
      }
    });

    // Bind Card 7: External Driver Dependencies & Raw YAML Pass-Through
    mountEl.querySelectorAll("[data-ext-manifest]").forEach((el) => {
      el.addEventListener("change", () => {
        if (locked) return;
        markCustomPresetIfChanged();
        const key = el.dataset.extManifest;
        state.draft[key] = el.value
          .split(",")
          .map((s) => s.trim())
          .filter(Boolean);
        evaluateAndRender();
      });
    });

    mountEl.querySelectorAll("[data-action='toggle-req-chip']").forEach((chipEl) => {
      chipEl.addEventListener("click", () => {
        if (locked) return;
        markCustomPresetIfChanged();
        const comp = chipEl.dataset.comp;
        const set = new Set(state.draft.requires || []);
        if (set.has(comp)) set.delete(comp);
        else set.add(comp);
        state.draft.requires = Array.from(set);
        evaluateAndRender();
      });
    });

    mountEl.querySelectorAll("[data-raw-yaml]").forEach((ta) => {
      ta.addEventListener("change", () => {
        const ykey = ta.dataset.rawYaml;
        mutatePeripherals(ev, (targetP) => {
          targetP[ykey] = ta.value;
        });
      });
    });
  }

  // ================= GUIDED WIZARD RENDERING =================
  function setWizardStep(step) {
    state.wizStep = Math.min(5, Math.max(1, step));
    document.body.dataset.step = state.wizStep;
    document.querySelector(".wizard-stage").scrollTop = 0;
    document.querySelectorAll(".wiz-step").forEach((btn) => {
      const s = Number(btn.dataset.step);
      btn.classList.toggle("active", s === state.wizStep);
      if (s === state.wizStep) {
        btn.setAttribute("aria-current", "step");
        $("compactStep").textContent = s + " / 5　" + btn.querySelector(".wiz-label").textContent;
      } else btn.removeAttribute("aria-current");
      btn.classList.toggle("done", s < state.wizStep);
    });
    for (let i = 1; i <= 5; i++) {
      $(`wizPane${i}`).classList.toggle("active", i === state.wizStep);
    }
    $("btnWizPrev").disabled = state.wizStep === 1;
    $("btnWizNext").classList.toggle("hidden", state.wizStep === 5);
    $("btnWizCompile").classList.toggle("hidden", state.wizStep !== 5);
    if ($("btnWizBuildAndFlash")) {
      $("btnWizBuildAndFlash").classList.toggle("hidden", state.wizStep !== 5);
    }
    if (state.evaluation) renderGuidedWizard(state.evaluation);
    syncBoard3DHost();
    persistDraft();
  }

  function syncBoard3DHost() {
    if (!window.RodakBoard3D || !state.evaluation) return;
    window.RodakBoard3D.setBoardSelectHandler((bid) => selectBoardSmart(bid));
    const has3dModel = state.evaluation.board?.board !== "rymcu_bigsmart";
    for (const hid of ["wizStep1Board3dHost", "wizStep3Board3dHost", "expertBoard3dHost"]) {
      const el = $(hid);
      if (el) el.classList.toggle("hidden", !has3dModel);
    }
    $("wiringPreview").querySelector("summary").textContent = has3dModel ? "查看 3D 板卡与 GPIO 占用图" : "查看 GPIO 占用图";
    if (!has3dModel) {
      window.RodakBoard3D.unmount();
      return;
    }
    let host = null;
    if (state.experience === "guided") {
      if (state.wizStep === 1) host = $("wizStep1Board3dHost");
      else if (state.wizStep === 3 && $("wiringPreview").open) host = $("wizStep3Board3dHost");
    } else if (state.activeView === "periph") {
      host = $("expertBoard3dHost");
    }
    if (host) {
      window.RodakBoard3D.mountInto(host, state.evaluation);
    }
  }

  function applySmart4MbSlimming() {
    markCustomPresetIfChanged();
    state.draft.stage_b.CONFIG_RODAKOS_UI_CJK_FONT = false;
    state.draft.stage_b.CONFIG_RODAKOS_UI_LUNAR_FONT = false;
    state.draft.stage_b.CONFIG_RODAKOS_UI_BOOT_LOGO_FONT = false;
    state.draft.stage_b.CONFIG_RODAKOS_UI_ICON_FONT = false;
    state.draft.stage_b.CONFIG_RODAKOS_UI_LARGE_ICON_FONT = false;
    state.draft.stage_b.CONFIG_COMPILER_OPTIMIZATION_SIZE = true;
    if (!state.draft.capabilities.relay_actuator) {
      state.draft.stage_b.CONFIG_RODAKOS_IOT_DRIVER_RELAY = false;
      state.draft.stage_b.CONFIG_RODAKOS_IOT_ACTUATOR_HUB = false;
    }
    if (state.draft.peripherals?.display?.kind !== "ssd1306_oled") {
      state.draft.stage_b.CONFIG_RODAKOS_IOT_DRIVER_SSD1306 = false;
    }
    showToast("✨ 已应用 V2.3 细粒度 4MB 闪存智能瘦身配置！");
    evaluateAndRender();
  }

  function renderGuidedWizard(ev) {
    if (!ev || !state.bootstrap) return;

    // Top Wizard Health & Flash Meter
    const dot = $("wizValidDot");
    dot.className = "mini-status-pill";
    if (!ev.valid) {
      dot.classList.add("err");
      dot.textContent = `✖ ${ev.errors.length} 项冲突`;
    } else if (ev.budget.estimated_remaining_bytes < 0) {
      dot.classList.add("warn");
      dot.textContent = "⚠ 容量超限";
    } else {
      dot.classList.add("ok");
      dot.textContent = "● 配置就绪";
    }
    $("wizFlashText").textContent =
      `Flash ~${formatBytes(ev.budget.estimated_image_bytes)} / ${formatBytes(ev.budget.slot_capacity_bytes)} (${ev.budget.usage_percent}%)`;
    const wFill = $("wizFlashFill");
    wFill.style.width = `${Math.min(100, Math.max(3, ev.budget.usage_percent))}%`;
    wFill.className = "wiz-mini-fill";
    if (ev.budget.estimated_remaining_bytes < 0) wFill.classList.add("err");
    else if (ev.budget.usage_percent >= 90) wFill.classList.add("warn");

    if (ev.valid && ev.warnings.length && ev.budget.estimated_remaining_bytes >= 0) {
      dot.className = "mini-status-pill warn";
      dot.textContent = "⚠ " + ev.warnings.length + " 项提示";
    }
    dot.disabled = ev.valid && !ev.warnings.length && ev.budget.estimated_remaining_bytes >= 0;
    dot.title = dot.disabled ? "配置就绪" : "定位问题";
    const stepIssues = issuesByStep(ev);
    document.querySelectorAll(".wiz-step").forEach((btn) => {
      const found = stepIssues[Number(btn.dataset.step)];
      btn.classList.toggle("has-error", Boolean(found?.errors));
      btn.classList.toggle("has-warning", Boolean(found && !found.errors && found.warnings));
      const label = btn.querySelector(".wiz-label").textContent;
      btn.setAttribute("aria-label", found?.errors ? `${label}（${found.errors} 项冲突）`
        : found?.warnings ? `${label}（${found.warnings} 项提示）` : label);
    });
    showIssues($("wizWarnings"), ev.warnings, "msg-warn");
    $("scenarioHint").textContent = state.selectedScenario ? "" : "当前为自定义配置或板级预设。选择模板将替换当前配置。";

    // STEP 1: Scenarios & Boards
    const scenGrid = $("wizScenarioCards");
    scenGrid.innerHTML = "";
    for (const sc of GUIDED_SCENARIOS) {
      const card = document.createElement("label");
      card.className = `scenario-card${state.selectedScenario === sc.id ? " selected" : ""}`;
      card.innerHTML = `
        <div class="scenario-icon">${sc.icon}</div>
        <div>
          <div class="scenario-title">${escapeHtml(sc.title)}</div>
          <div class="scenario-desc">${escapeHtml(sc.desc)}</div>
          <div class="scenario-tags">
            ${sc.tags.map((t) => `<span class="mini-pill">${escapeHtml(t)}</span>`).join("")}
          </div>
        </div>
      `;
      choice(card, "scenario", sc.id, state.selectedScenario === sc.id, () => {
        markCustomPresetIfChanged();
        state.selectedScenario = sc.id;
        const next = sc.applyDraft();
        delete next.stage_b.CONFIG_IOT_PLACEHOLDER;
        state.draft = {
          ...next,
          amend_dir: "",
          sources: ["main/app_main.cc"],
          extra_component_dirs: [],
          requires: [],
          extra_kconfig_lines: [],
        };
        if (next.mode === "board") {
          state.activePresetKey = `board:${next.board}`;
          $("presetSelect").value = state.activePresetKey;
        }
        syncInputsFromDraft();
        evaluateAndRender();
      });
      scenGrid.appendChild(card);
    }

    const activeScenario = GUIDED_SCENARIOS.find((s) => s.id === state.selectedScenario);
    const wBoards = $("wizBoardCards");
    wBoards.innerHTML = "";
    for (const b of state.bootstrap.boards) {
      const isRec = activeScenario?.recommendedBoards.includes(b.board);
      const isSel = b.board === state.draft.board;
      const partBadge = b.fixed_module_spec
        ? "16MB"
        : isSel && ev.module_spec
        ? `${ev.module_spec.flash_mb}MB A/B · ${ev.module_spec.code}`
        : b.chip === "esp32c3"
        ? "4/8MB A/B"
        : "4/8/16MB A/B";
      const card = document.createElement("label");
      card.className = `wiz-board-card${isSel ? " selected" : ""}`;
      card.innerHTML = `
        <div class="wiz-board-title">${escapeHtml(b.board)}</div>
        <div class="board-card-meta">
          <span class="mini-pill">${escapeHtml(b.chip.toUpperCase())}</span>
          <span class="mini-pill">${escapeHtml(partBadge)}</span>
          ${isRec ? '<span class="mini-pill" style="color:#86efac;background:rgba(34,197,94,0.16)">推荐</span>' : ""}
        </div>
        <div class="wiz-board-desc">${escapeHtml(BOARD_FRIENDLY_DESC[b.board] || b.device_name)}</div>
      `;
      choice(card, "guided-board", b.board, isSel, () => selectBoardSmart(b.board));
      wBoards.appendChild(card);
    }
    renderModuleSpecPicker($("wizModuleSpecBox"), ev, false);

    // STEP 2: Plain-Language Features, IoT Drivers & Desktop Apps
    const featGrid = $("wizFeatureCards");
    featGrid.innerHTML = "";
    const chip = ev.board.chip;
    for (const uf of WIZARD_USER_FEATURES) {
      const meta = state.bootstrap.stage_a_catalog.find((m) => m.id === uf.id);
      const active = ev.features.includes(uf.id);
      const chipBlocked = isStageAChipBlocked(meta, chip);
      const allowedLabel = formatStageAChipRestriction(meta).toUpperCase();
      const card = document.createElement("div");
      card.className = `wiz-feat-card${active ? " active" : ""}${chipBlocked ? " disabled" : ""}`;
      card.innerHTML = `
        <div>
          <div class="wiz-feat-top">
            <span class="wiz-feat-name">${escapeHtml(uf.title)}</span>
            <input type="checkbox" ${active ? "checked" : ""} ${chipBlocked ? "disabled" : ""} />
          </div>
          <div class="wiz-feat-desc" style="margin-top:4px">${escapeHtml(uf.desc)}</div>
        </div>
        <div class="wiz-feat-foot">
          <span>${chipBlocked ? `仅支持 ${escapeHtml(allowedLabel)} 开发板` : escapeHtml(uf.autoDepsText)}</span>
          <span class="size-tag">+${formatBytes(meta?.est_flash_bytes || 0)}</span>
        </div>
      `;
      card.addEventListener("click", (e) => {
        if (chipBlocked) {
          showToast(`该功能仅支持 ${allowedLabel} 芯片，请先在第一步切换到支持的开发板。`);
          return;
        }
        if (e.target.tagName === "INPUT") return;
        toggleStageAFeature(uf.id, !active, true);
      });
      card.querySelector("input").dataset.feature = uf.id;
      card.querySelector("input").setAttribute("aria-label", uf.title);
      card.querySelector("input").addEventListener("change", (e) => {
        toggleStageAFeature(uf.id, e.target.checked, true);
      });
      featGrid.appendChild(card);
    }

    // Contextual IoT Drivers Box
    const iotBox = $("wizIotDriversBox");
    const hasIot = ev.features.includes("iot_kit");
    iotBox.classList.toggle("hidden", !hasIot);
    if (hasIot) {
      const drvContainer = $("wizIotDriverToggles");
      drvContainer.innerHTML = "";
      const iotKeys = [
        ["CONFIG_RODAKOS_IOT_DRIVER_AHT20", "AHT20 温湿度 (0x38)"],
        ["CONFIG_RODAKOS_IOT_DRIVER_SHT3X", "SHT3x 温湿度 (0x44)"],
        ["CONFIG_RODAKOS_IOT_DRIVER_RELAY", "GPIO 继电器开关"],
        ["CONFIG_RODAKOS_IOT_ACTUATOR_HUB", "ActuatorHub 执行器路由"],
        ["CONFIG_RODAKOS_IOT_DRIVER_SSD1306", "SSD1306 单色 OLED 屏"],
        ["CONFIG_RODAKOS_IOT_STATUS_LED", "Headless 状态指示灯"],
      ];
      for (const [k, label] of iotKeys) {
        const on = Boolean(ev.stage_b[k]);
        const pill = document.createElement("label");
        pill.className = `wiz-pill-check${on ? " active" : ""}`;
        pill.innerHTML = `<input type="checkbox" ${on ? "checked" : ""} /><span>${escapeHtml(label)}</span>`;
        pill.querySelector("input").addEventListener("change", (e) => {
          markCustomPresetIfChanged();
          state.draft.stage_b[k] = e.target.checked;
          if (k === "CONFIG_RODAKOS_IOT_DRIVER_RELAY") {
            state.draft.capabilities.relay_actuator = e.target.checked;
            if (e.target.checked) state.draft.stage_b.CONFIG_RODAKOS_IOT_ACTUATOR_HUB = true;
          }
          if (k === "CONFIG_RODAKOS_IOT_ACTUATOR_HUB" && !e.target.checked) {
            state.draft.capabilities.relay_actuator = false;
          }
          if (k === "CONFIG_RODAKOS_IOT_STATUS_LED") {
            state.draft.capabilities.status_led = e.target.checked;
          }
          if (
            !state.draft.stage_b.CONFIG_RODAKOS_IOT_DRIVER_AHT20 &&
            !state.draft.stage_b.CONFIG_RODAKOS_IOT_DRIVER_SHT3X
          ) {
            state.draft.capabilities.temp_humidity_sensor = false;
          }
          evaluateAndRender();
        });
        pill.querySelector("input").dataset.key = k;
        drvContainer.appendChild(pill);
      }
    }

    // Contextual Phone OS Apps Box (all 14 independently trimmable V2.3 built-in apps)
    const appsBox = $("wizDesktopAppsBox");
    const hasApps = ev.features.includes("apps") && ev.features.includes("ui");
    appsBox.classList.toggle("hidden", !hasApps);
    if (hasApps) {
      $("wizAppCountBadge").textContent = `${ev.phone_apps.active_count} / ${ev.phone_apps.total_count} 已编入 (桌面+设置常驻)`;
      const appGrid = $("wizAppToggles");
      appGrid.innerHTML = "";
      const appIcons = {
        calendar: "📅",
        clock: "⏰",
        messages: "✉️",
        smart: "💡",
        system_info: "📊",
        wol: "⚡",
        themes: "🎨",
        gyro: "🧭",
        photos: "🖼️",
        files: "📁",
        music: "🎵",
        recorder: "🎙️",
        assistant: "🤖",
        camera: "📷",
      };
      for (const app of ev.phone_apps.apps) {
        if (!app.stage_b) continue;
        const prereqsMet =
          (app.stage_a || []).every((f) => ev.features.includes(f)) &&
          (app.extra_stage_b || []).every((ek) => Boolean(ev.stage_b[ek]));
        const on = prereqsMet && Boolean(ev.stage_b[app.stage_b]);
        const pill = document.createElement("label");
        pill.className = `wiz-pill-check${on ? " active" : ""}`;
        if (!prereqsMet) {
          pill.style.opacity = "0.52";
        }
        pill.title = app.reason;
        const icon = appIcons[app.id] || "•";
        pill.innerHTML = `<input type="checkbox" ${on ? "checked" : ""} ${!prereqsMet ? "disabled" : ""} /><span>${icon} ${escapeHtml(app.zh_title)}</span>`;
        pill.querySelector("input").addEventListener("change", (e) => {
          markCustomPresetIfChanged();
          state.draft.stage_b[app.stage_b] = e.target.checked;
          evaluateAndRender();
        });
        pill.querySelector("input").dataset.key = app.stage_b;
        appGrid.appendChild(pill);
      }
    }

    // STEP 3: Peripherals & Pin Wiring inside Guided Wizard
    if (state.wizStep === 3) {
      renderPeripheralsWorkbench($("wizPeriphMount"), ev);
    }

    // STEP 4: Smart Flash Slimming & Provisioning
    $("wizStep3Pct").textContent = `当前占用 ${ev.budget.usage_percent}%`;
    const slimBanner = $("wizSmartSlimBanner");
    const canSlim4M =
      ev.budget.slot_capacity_bytes <= 2_000_000 &&
      (ev.budget.estimated_remaining_bytes < 0 || ev.budget.usage_percent > 88) &&
      ((ev.features.includes("ui") && ev.stage_b.CONFIG_RODAKOS_UI_CJK_FONT) ||
        !ev.stage_b.CONFIG_COMPILER_OPTIMIZATION_SIZE);
    slimBanner.classList.toggle("hidden", !canSlim4M);
    if (canSlim4M) {
      slimBanner.innerHTML = `
        <div>
          <strong style="color:#fde68a">✨ 检测到 4MB 闪存空间紧张或超限</strong>
          <div class="muted" style="font-size:12px;margin-top:2px">
            一键关闭 1.2 MiB 完整中文字库/农历字库并开启 <code>-Os</code> 编译体积优化，保留英文、数字与矢量图标。
          </div>
        </div>
        <button id="btnApplySmartSlim" class="btn btn-primary">一键瘦身省空间</button>
      `;
      $("btnApplySmartSlim").addEventListener("click", applySmart4MbSlimming);
    }

    const slimList = $("wizSlimToggles");
    slimList.innerHTML = "";
    const slimItems = [
      ...(ev.features.includes("ui")
        ? [
            ["CONFIG_RODAKOS_UI_CJK_FONT", "保留完整中文字库 (~1.2 MiB)", "4MB 开发板建议关闭以腾出双分区空间"],
            ["CONFIG_RODAKOS_UI_LUNAR_FONT", "保留日历农历小字库 (~48 KiB)", "仅日历应用月视图显示农历需要"],
            ["CONFIG_RODAKOS_UI_BOOT_LOGO_FONT", "保留 EDIX 36px 开机艺术字 (~22 KiB)", "关闭后自动回退标准英文字体"],
            ["CONFIG_RODAKOS_UI_ICON_FONT", "保留 20px 系统图标字库 (~5.5 KiB)", "纯 ASCII 紧凑状态屏可关闭"],
            ["CONFIG_RODAKOS_UI_LARGE_ICON_FONT", "保留 30px 桌面大图标字库 (~3.8 KiB)", "非触控桌面产品建议关闭"],
          ]
        : []),
      ...(ev.features.includes("voice")
        ? [
            ["CONFIG_RODAKOS_VOICE_LOCAL_WAKE", "嵌入本地唤醒词模型 srmodels.bin (~2.1 MiB)", "关闭后节省 ~2.1 MiB Flash，保留按键触发云端实时语音"],
            ["CONFIG_RODAKOS_VOICE_DIAGNOSTICS", "保留串口语音/AEC 评测诊断指令 (~28 KiB)", "量产固件可关闭以省空间"],
          ]
        : []),
      ...(ev.features.includes("storage")
        ? [
            ["CONFIG_RODAKOS_STORAGE_OTA_SD_RECOVERY", "保留 SD 卡暂存 Recovery OTA 后端 (~18 KiB)", "使用双备份分区的 4MB 设备无需此后端，建议关闭"],
            ["CONFIG_RODAKOS_STORAGE_WEB_FILES", "保留局域网 HTTP 网页文件管理 (~24 KiB)", "仅需本地 SD 读写时可关闭"],
          ]
        : []),
      ...(ev.features.includes("audio")
        ? [
            ["CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER", "保留 WAV/MP3 播放器与 Helix 解码 (~64 KiB)", "仅提示音或纯实时语音设备可关闭"],
            ["CONFIG_RODAKOS_AUDIO_RECORDER", "保留麦克风 WAV 录音文件服务 (~14 KiB)", "不需要本地录音机时可关闭"],
          ]
        : []),
      ...(ev.features.includes("camera")
        ? [
            ["CONFIG_RODAKOS_CAMERA_SETUP_QR", "保留相机二维码扫描配网 (~20 KiB)", "关闭时同步裁剪光学标定服务"],
            ["CONFIG_RODAKOS_CAMERA_CALIBRATION", "保留相机光学标定与标定板页 (~22 KiB)", "依赖二维码扫描服务；量产可按需关闭"],
          ]
        : []),
      ["CONFIG_COMPILER_OPTIMIZATION_SIZE", "开启编译器体积优化 (-Os)", "显著缩减固件体积（推荐 4MB 设备开启）"],
    ];
    for (const [k, title, sub] of slimItems) {
      const on = Boolean(ev.stage_b[k]);
      const row = document.createElement("label");
      row.className = "wiz-switch-row";
      row.innerHTML = `
        <div>
          <div style="font-weight:600;font-size:12.5px">${escapeHtml(title)}</div>
          <div class="muted" style="font-size:11px">${escapeHtml(sub)}</div>
        </div>
        <input type="checkbox" ${on ? "checked" : ""} />
      `;
      row.querySelector("input").addEventListener("change", (e) => {
        markCustomPresetIfChanged();
        state.draft.stage_b[k] = e.target.checked;
        if (k === "CONFIG_RODAKOS_CAMERA_SETUP_QR" && !e.target.checked) {
          state.draft.stage_b.CONFIG_RODAKOS_CAMERA_CALIBRATION = false;
        }
        if (k === "CONFIG_RODAKOS_CAMERA_CALIBRATION" && e.target.checked) {
          state.draft.stage_b.CONFIG_RODAKOS_CAMERA_SETUP_QR = true;
        }
        evaluateAndRender();
      });
      row.querySelector("input").dataset.key = k;
      slimList.appendChild(row);
    }

    const provList = $("wizProvisionToggles");
    provList.innerHTML = "";
    const provItems = [
      ["CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING", "局域网免线首次配网 (mDNS + 6位配对码)", "无需插数据线即可在同局域网绑定服务器"],
      ["CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING", "USB / UART 串口配网与诊断指令", "支持通过串口工具写入 Wi-Fi 与证书"],
    ];
    for (const [k, title, sub] of provItems) {
      const on = Boolean(ev.stage_b[k]);
      const row = document.createElement("label");
      row.className = "wiz-switch-row";
      row.innerHTML = `
        <div>
          <div style="font-weight:600;font-size:12.5px">${escapeHtml(title)}</div>
          <div class="muted" style="font-size:11px">${escapeHtml(sub)}</div>
        </div>
        <input type="checkbox" ${on ? "checked" : ""} />
      `;
      row.querySelector("input").addEventListener("change", (e) => {
        markCustomPresetIfChanged();
        state.draft.stage_b[k] = e.target.checked;
        evaluateAndRender();
      });
      row.querySelector("input").dataset.key = k;
      provList.appendChild(row);
    }
    const psramMode = ev.module_spec?.psram_mode || "none";
    const psramText = { none: "无外部 PSRAM", quad: "四线 Quad PSRAM", octal: "八线 Octal PSRAM" }[psramMode] || psramMode;
    const psramChoices = state.bootstrap.module_capabilities?.[ev.board.chip]?.psram_modes || [];
    const psramEditable = !ev.module_spec?.fixed && psramChoices.length > 1;
    const psramRow = document.createElement("div");
    psramRow.className = "wiz-switch-row wiz-derived-row";
    psramRow.innerHTML = `
      <div>
        <div style="font-weight:600;font-size:12.5px">外部 PSRAM：${escapeHtml(psramText)}</div>
        <div class="muted" style="font-size:11px">${ev.module_spec?.fixed
          ? "由开发板固定"
          : !psramEditable
          ? `${escapeHtml(ev.board.chip)} 不支持外部 PSRAM`
          : "由第 1 步的模组规格决定" + (ev.module_spec?.code ? `（${escapeHtml(ev.module_spec.code)}）` : "")}</div>
      </div>
      ${psramEditable ? '<button type="button" class="btn btn-xs btn-ghost">修改</button>' : ""}
    `;
    psramRow.querySelector("button")?.addEventListener("click", () => {
      setWizardStep(1);
      $("wizModuleSpecBox").scrollIntoView({ block: "center" });
    });
    provList.appendChild(psramRow);

    // STEP 4: Save Strategy & Review Summary
    const saveModesEl = $("wizSaveModes");
    saveModesEl.innerHTML = "";
    const modeOptions = [
      {
        mode: "ephemeral",
        title: "临时编译",
        desc: "在 build/ 中生成临时配方和示例入口，保留正式产品文件。",
      },
      {
        mode: "product",
        title: "正式产品",
        desc: "写入 products/<id>/ 下的清单与配置，保留现有源码。",
      },
      {
        mode: "board",
        title: "原厂固件",
        desc: "恢复开发板固定模块集，输出到 build/<board>/。",
      },
    ];
    for (const mo of modeOptions) {
      const card = document.createElement("label");
      card.className = `wiz-feat-card${state.draft.mode === mo.mode ? " active" : ""}`;
      card.innerHTML = `
        <div class="wiz-feat-name">${escapeHtml(mo.title)}</div>
        <div class="wiz-feat-desc">${escapeHtml(mo.desc)}</div>
      `;
      choice(card, "save-mode", mo.mode, state.draft.mode === mo.mode, () => {
        markCustomPresetIfChanged();
        state.draft.mode = mo.mode;
        if (mo.mode === "board") {
          const b = state.bootstrap.boards.find((item) => item.board === state.draft.board);
          if (b) {
            state.draft.features = [...b.effective_features];
            state.draft.product = b.board;
          }
        } else if (state.draft.product === state.draft.board) {
          state.draft.product = "my_custom_node";
        }
        syncInputsFromDraft();
        evaluateAndRender();
      });
      saveModesEl.appendChild(card);
    }

    $("wizProductMetaBox").classList.toggle("hidden", state.draft.mode === "board");
    if (document.activeElement !== $("wizInputProductId")) {
      $("wizInputProductId").value = state.draft.product || "";
    }
    if (document.activeElement !== $("wizInputDeviceName")) {
      $("wizInputDeviceName").value = state.draft.device_name || "";
    }
    $("wizSelectProfile").value = state.draft.profile || "headless-aiot";

    const review = $("wizReviewSummary");
    const invalidId = ev.errors.some(issue => issue.message.startsWith("Product ID"));
    for (const id of ["wizInputProductId", "inputProductId"]) {
      $(id).setAttribute("aria-invalid", String(invalidId));
    }
    const statusBanner = !ev.valid
      ? `<div class="msg-item msg-err" style="margin-bottom:8px">✖ 存在配置冲突：${ev.errors.map((e) => escapeHtml(describeIssue(e))).join("；")}</div>`
      : ev.warnings.length > 0
      ? `<div class="msg-item msg-warn" style="margin-bottom:8px">⚠ 提示：${ev.warnings.map((w) => escapeHtml(describeIssue(w))).join("；")}</div>`
      : `<div class="msg-item" style="background:var(--ok-soft);color:#86efac;margin-bottom:8px">✓ 已通过全部芯片、模块依赖与能力门禁检查，可直接启动本地编译</div>`;

    review.innerHTML = `
      ${statusBanner}
      <div class="review-metrics">
        <div><span class="muted">目标开发板与模组</span><div style="font-weight:700;margin-top:2px">${escapeHtml(ev.board.board)} · ${escapeHtml(ev.module_spec?.code || ev.board.chip)}</div></div>
        <div><span class="muted">预估固件占用</span><div style="font-weight:700;margin-top:2px;color:var(--accent)">~${formatBytes(ev.budget.estimated_image_bytes)} / ${formatBytes(ev.budget.slot_capacity_bytes)} (${ev.budget.usage_percent}%)</div></div>
        <div><span class="muted">启用功能模块</span><div style="font-weight:700;margin-top:2px">${ev.features.length} 个 (${escapeHtml(ev.features.join(", "))})</div></div>
        <div><span class="muted">物理剔除重依赖</span><div style="font-weight:700;margin-top:2px;color:var(--ok)">已省去 ${ev.components.excluded_managed.length} 个外部库</div></div>
      </div>
      <div class="muted" style="font-size:11px">分区表：<code>${escapeHtml(ev.budget.partition_file)}</code> · 输出构建目录：<code>${escapeHtml(ev.preview.build_dir)}/rodakos.bin</code></div>
    `;

    syncActions();
  }

  // ================= EXPERT WORKBENCH RENDERING =================
  function syncInputsFromDraft() {
    document.querySelectorAll(".mode-tab").forEach((btn) => {
      btn.classList.toggle("active", btn.dataset.mode === state.draft.mode);
    });
    const isBoardMode = state.draft.mode === "board";
    $("productMetaFields").classList.toggle("hidden", isBoardMode);
    $("capabilitiesSection").classList.toggle("hidden", isBoardMode);
    $("boardModeLockNotice").classList.toggle("hidden", !isBoardMode);

    if (document.activeElement !== $("inputProductId")) {
      $("inputProductId").value = state.draft.product || "";
    }
    $("selectProfile").value = state.draft.profile || "headless-aiot";
    if (document.activeElement !== $("inputDeviceName")) {
      $("inputDeviceName").value = state.draft.device_name || "";
    }
    if (document.activeElement !== $("inputProductKey")) {
      $("inputProductKey").value = state.draft.product_key || "";
      $("inputProductKey").placeholder = (state.draft.product || "").replace(/_/g, "-");
    }
  }

  function renderSidebarControls(ev) {
    // Update section summary badges
    const modBadge = ev.module_spec?.fixed ? "16M" : ev.module_spec?.code || ev.board.chip;
    $("badgeSecBoard").textContent = `${ev.board.chip} · ${modBadge} · ${ev.mode}`;
    $("badgeSecStageA").textContent = `${ev.features.length}/${state.bootstrap.stage_a_catalog.length}`;
    const activeCapCount = Object.values(ev.capabilities).filter(Boolean).length;
    $("badgeSecCaps").textContent = `${activeCapCount} 项启用`;

    // 1. Board cards + Module Hardware Variant Selector
    const boardContainer = $("boardCards");
    boardContainer.innerHTML = "";
    for (const b of state.bootstrap.boards) {
      const isSel = b.board === state.draft.board;
      const card = document.createElement("label");
      card.className = `board-card${isSel ? " selected" : ""}`;
      const layoutShort = b.fixed_module_spec
        ? "16M Recovery"
        : isSel && ev.module_spec
        ? `${ev.module_spec.flash_mb}M A/B · ${ev.module_spec.code}`
        : b.chip === "esp32c3"
        ? "4/8M A/B"
        : "4/8/16M A/B";
      const hasEffectiveAdc = b.has_adc || (isSel && ev.board.effective_has_adc);
      card.innerHTML = `
        <div class="board-card-title">${escapeHtml(b.board)}</div>
        <div class="board-card-meta">
          <span class="mini-pill">${escapeHtml(b.chip)}</span>
          <span class="mini-pill">${escapeHtml(layoutShort)}</span>
          ${hasEffectiveAdc ? '<span class="mini-pill">ADC</span>' : ""}
          ${b.has_touch ? '<span class="mini-pill">Touch</span>' : ""}
        </div>
      `;
      choice(card, "expert-board", b.board, isSel, () => selectBoardSmart(b.board));
      boardContainer.appendChild(card);
    }
    renderModuleSpecPicker($("expertModuleSpecBox"), ev, true);

    // 2. Stage A modules
    const stageAList = $("stageAList");
    stageAList.innerHTML = "";
    const chip = ev.board.chip;
    const isBoardMode = state.draft.mode === "board";
    for (const item of state.bootstrap.stage_a_catalog) {
      const active = ev.features.includes(item.id);
      const chipBlocked = isStageAChipBlocked(item, chip);
      const chipLockLabel = formatStageAChipRestriction(item);
      const row = document.createElement("div");
      row.className = `feature-item${active ? " active" : ""}${chipBlocked ? " blocked" : ""}`;
      const reqText = item.requires_features.length
        ? `依赖: ${item.requires_features.join(" + ")}`
        : item.id === "rtc"
        ? "依赖: camera 或 (ui + jpeg_alloc)"
        : "";
      row.innerHTML = `
        <input type="checkbox" ${active ? "checked" : ""} ${isBoardMode ? "disabled" : ""} />
        <div class="feature-body">
          <div class="feature-top">
            <span class="feature-name">${escapeHtml(item.zh_title)}</span>
            <div class="feature-badges">
              ${chipBlocked ? `<span class="chip-lock-tag">${escapeHtml(chipLockLabel)}</span>` : ""}
              <span class="size-tag">+${formatBytes(item.est_flash_bytes)}</span>
            </div>
          </div>
          <div class="feature-desc">${escapeHtml(item.summary)}</div>
          ${reqText ? `<div class="feature-reqs">${escapeHtml(reqText)}</div>` : ""}
        </div>
      `;
      row.querySelector("input").addEventListener("change", (e) => {
        toggleStageAFeature(item.id, e.target.checked);
      });
      row.querySelector(".feature-body").addEventListener("click", () => {
        state.selectedDagNodeId = `feat:${item.id}`;
        renderDag(state.evaluation);
      });
      row.querySelector("input").dataset.feature = item.id;
      row.querySelector("input").setAttribute("aria-label", item.zh_title);
      stageAList.appendChild(row);
    }

    // 3. Capabilities
    const capContainer = $("capabilityList");
    capContainer.innerHTML = "";
    for (const cap of state.bootstrap.capability_catalog) {
      const active = Boolean(ev.capabilities[cap.key]);
      const box = document.createElement("label");
      box.className = `cap-item${active ? " active" : ""}`;
      box.title = cap.description;
      box.innerHTML = `
        <input type="checkbox" ${active ? "checked" : ""} />
        <div>
          <span class="cap-title">${escapeHtml(cap.zh_title.split(" (")[0])}</span>
          <span class="cap-sub">${escapeHtml(cap.key)}</span>
        </div>
      `;
      box.querySelector("input").addEventListener("change", (e) => {
        markCustomPresetIfChanged();
        const checked = e.target.checked;
        if (checked && $("chkAutoDeps").checked) {
          if (cap.required_feature && !state.draft.features.includes(cap.required_feature)) {
            applyAutoDependencies(cap.required_feature, true);
          }
          if (cap.key === "status_led") {
            state.draft.stage_b.CONFIG_RODAKOS_IOT_STATUS_LED = true;
          }
          if (cap.key === "relay_actuator") {
            state.draft.stage_b.CONFIG_RODAKOS_IOT_DRIVER_RELAY = true;
            state.draft.stage_b.CONFIG_RODAKOS_IOT_ACTUATOR_HUB = true;
          }
          if (cap.key === "battery") {
            state.draft.stage_b.CONFIG_RODAKOS_BATTERY_ADC = true;
          }
          if (
            cap.key === "temp_humidity_sensor" &&
            state.draft.stage_b.CONFIG_RODAKOS_IOT_DRIVER_AHT20 === false &&
            state.draft.stage_b.CONFIG_RODAKOS_IOT_DRIVER_SHT3X === false
          ) {
            state.draft.stage_b.CONFIG_RODAKOS_IOT_DRIVER_AHT20 = true;
          }
        }
        state.draft.capabilities[cap.key] = checked;
        evaluateAndRender();
      });
      box.querySelector("input").dataset.capability = cap.key;
      capContainer.appendChild(box);
    }

    // 4. Stage B Kconfig Sub-Accordions (auto-collapsed when Stage A owner is trimmed!)
    const sbContainer = $("stageBGroups");
    sbContainer.innerHTML = "";
    const groupTitles = {
      rodakos_iot_kit: "rodakos_iot_kit (传感/OLED/继电器/指示灯)",
      rodakos_storage: "rodakos_storage (SD Recovery OTA / 网页文件)",
      rodakos_ui: "rodakos_ui (中文字库与图标字库裁剪)",
      rodakos_audio: "rodakos_audio (MP3 播放器 / 录音服务裁剪)",
      rodakos_camera: "rodakos_camera (扫码配网 / 光学标定裁剪)",
      rodakos_voice: "rodakos_voice (2.1MB 唤醒模型 / 诊断 / AEC)",
      rodakos_apps: "rodakos_apps (14 款内置桌面应用独立裁剪)",
      rodakos_cloud: "rodakos_cloud (局域网与串口配网通道)",
      rodakos_core: "rodakos_core (电池分压 ADC 采样)",
      toolchain: "编译优化 (-Os) 与外部 PSRAM",
    };
    const activeComps = new Set([...ev.components.active_rodakos, "toolchain"]);
    const grouped = new Map();
    for (const sb of state.bootstrap.stage_b_catalog) {
      if (!grouped.has(sb.owner_component)) grouped.set(sb.owner_component, []);
      grouped.get(sb.owner_component).push(sb);
    }

    for (const [owner, items] of grouped.entries()) {
      const ownerActive = activeComps.has(owner);
      const userPref = state.layout.userToggledSbGroups.get(owner);
      const isCollapsed = typeof userPref === "boolean" ? userPref : !ownerActive;

      const grp = document.createElement("div");
      grp.className = `sb-group${ownerActive ? "" : " trimmed"}${isCollapsed ? " collapsed" : ""}`;
      grp.innerHTML = `
        <div class="sb-group-header">
          <span>${isCollapsed ? "▸" : "▾"} ${escapeHtml(groupTitles[owner] || owner)}</span>
          ${ownerActive ? "" : '<span class="sb-trimmed-pill">已随模块裁剪</span>'}
        </div>
        <div class="sb-group-body"></div>
      `;
      const header = grp.querySelector(".sb-group-header");
      enableKeyboardButton(header);
      header.dataset.owner = owner;
      header.setAttribute("aria-expanded", String(!isCollapsed));
      header.addEventListener("click", () => {
        const nextCollapsed = !grp.classList.contains("collapsed");
        state.layout.userToggledSbGroups.set(owner, nextCollapsed);
        grp.classList.toggle("collapsed", nextCollapsed);
        header.setAttribute("aria-expanded", String(!nextCollapsed));
        const span = grp.querySelector(".sb-group-header span");
        span.textContent = `${nextCollapsed ? "▸" : "▾"} ${groupTitles[owner] || owner}`;
      });

      const body = grp.querySelector(".sb-group-body");
      for (const item of items) {
        const adcBlocked = item.requires_board_adc && !ev.board.effective_has_adc && !ev.board.has_adc;
        // model.py derives both PSRAM keys from module_spec; the module spec picker is the only editor.
        const psramDerived = item.key === "CONFIG_SPIRAM" || item.key === "CONFIG_SPIRAM_MODE_OCT";
        const disabled = !ownerActive || adcBlocked || psramDerived;
        const val = ev.stage_b[item.key];
        const row = document.createElement("div");
        row.className = "sb-row";
        row.title = psramDerived ? "由「核心板模组规格」中的 PSRAM 选项决定" : item.help;

        const deltaLabel =
          item.flash_delta_bytes !== 0
            ? ` (${item.flash_delta_bytes > 0 ? "关省 " + formatBytes(item.flash_delta_bytes) : "开省 " + formatBytes(-item.flash_delta_bytes)})`
            : "";

        if (item.type === "bool") {
          row.innerHTML = `
            <div class="sb-label-wrap">
              <span class="sb-title">${escapeHtml(item.zh_title)}${escapeHtml(deltaLabel)}</span>
              <span class="sb-key">${escapeHtml(item.key)}</span>
            </div>
            <input type="checkbox" ${val ? "checked" : ""} ${disabled ? "disabled" : ""} />
          `;
          row.querySelector("input").addEventListener("change", (e) => {
            markCustomPresetIfChanged();
            const checked = e.target.checked;
            state.draft.stage_b[item.key] = checked;
            if ($("chkAutoDeps").checked) {
              if (item.key === "CONFIG_RODAKOS_CAMERA_SETUP_QR" && !checked) {
                state.draft.stage_b.CONFIG_RODAKOS_CAMERA_CALIBRATION = false;
              }
              if (item.key === "CONFIG_RODAKOS_CAMERA_CALIBRATION" && checked) {
                state.draft.stage_b.CONFIG_RODAKOS_CAMERA_SETUP_QR = true;
              }
              if (item.key === "CONFIG_RODAKOS_IOT_STATUS_LED" && !checked) {
                state.draft.capabilities.status_led = false;
              }
              if (
                (item.key === "CONFIG_RODAKOS_IOT_ACTUATOR_HUB" ||
                  item.key === "CONFIG_RODAKOS_IOT_DRIVER_RELAY") &&
                !checked
              ) {
                state.draft.capabilities.relay_actuator = false;
              }
              if (
                (item.key === "CONFIG_RODAKOS_IOT_DRIVER_AHT20" ||
                  item.key === "CONFIG_RODAKOS_IOT_DRIVER_SHT3X") &&
                !state.draft.stage_b.CONFIG_RODAKOS_IOT_DRIVER_AHT20 &&
                !state.draft.stage_b.CONFIG_RODAKOS_IOT_DRIVER_SHT3X
              ) {
                state.draft.capabilities.temp_humidity_sensor = false;
              }
            }
            evaluateAndRender();
          });
        } else {
          row.innerHTML = `
            <div class="sb-label-wrap">
              <span class="sb-title">${escapeHtml(item.zh_title)}</span>
              <span class="sb-key">${escapeHtml(item.key)}</span>
            </div>
            <input type="number" class="sb-num-input" value="${Number(val)}" min="${item.min}" max="${item.max}" ${disabled ? "disabled" : ""} />
          `;
          row.querySelector("input").addEventListener("change", (e) => {
            markCustomPresetIfChanged();
            state.draft.stage_b[item.key] = Number(e.target.value);
            evaluateAndRender();
          });
        }
        const control = row.querySelector("input,select");
        if (control) {
          control.dataset.key = item.key;
          control.setAttribute("aria-label", item.zh_title);
        }
        body.appendChild(row);
      }
      sbContainer.appendChild(grp);
    }
  }

  function renderSummaryAndViews(ev) {
    const vCard = $("validationCard");
    const vTitle = $("validationTitle");
    const vSub = $("validationSub");
    const vMsgs = $("validationMessages");
    const compactPill = $("compactSummaryPill");
    vCard.classList.remove("validation-ok", "validation-warn", "validation-err");
    compactPill.className = `mini-status-pill${state.layout.summaryVisible || state.experience === "guided" ? " hidden" : ""}`;
    vMsgs.innerHTML = "";

    if (!ev.valid) {
      vCard.classList.add("validation-err");
      compactPill.classList.add("err");
      compactPill.textContent = `✖ ${ev.errors.length} 冲突 · ${ev.budget.usage_percent}%`;
      vTitle.textContent = `存在 ${ev.errors.length} 项配置冲突`;
      vSub.textContent = "CMake configure 门禁将拦截此配置";
    } else if (ev.warnings.length > 0) {
      vCard.classList.add("validation-warn");
      compactPill.classList.add("warn");
      compactPill.textContent = `⚠ ${ev.warnings.length} 提示 · ${ev.budget.usage_percent}% Flash`;
      vTitle.textContent = "门禁通过（含容量或配网提示）";
      vSub.textContent = `${ev.warnings.length} 项工程注意事项`;
    } else {
      vCard.classList.add("validation-ok");
      compactPill.classList.add("ok");
      compactPill.textContent = `● 合法 · ${ev.budget.usage_percent}% Flash`;
      vTitle.textContent = "配置完全合法";
      vSub.textContent = `通过 Stage A / Stage B / ${ev.board.chip} 门禁`;
    }

    for (const err of ev.errors) {
      const div = document.createElement("div");
      div.className = "msg-item msg-err";
      div.textContent = `✖ [${err.stage}] ${describeIssue(err)}`;
      vMsgs.appendChild(div);
    }
    for (const warn of ev.warnings) {
      const div = document.createElement("div");
      div.className = "msg-item msg-warn";
      div.textContent = `⚠ [${warn.stage}] ${describeIssue(warn)}`;
      vMsgs.appendChild(div);
    }

    // Flash Budget Meter
    const b = ev.budget;
    $("slotLabel").textContent = `${b.slot_name} (${b.partition_file})`;
    $("estFlashText").textContent = `~${formatBytes(b.estimated_image_bytes)}`;
    $("slotCapText").textContent = formatBytes(b.slot_capacity_bytes);
    $("slotPctBadge").textContent = `${b.usage_percent}%`;

    const fill = $("flashMeterFill");
    fill.style.width = `${Math.min(100, Math.max(2, b.usage_percent))}%`;
    fill.classList.remove("meter-warn", "meter-err");
    if (b.estimated_remaining_bytes < 0) fill.classList.add("meter-err");
    else if (b.usage_percent >= 90) fill.classList.add("meter-warn");

    $("remainingFlashText").textContent =
      b.estimated_remaining_bytes >= 0
        ? `预估剩余 ${formatBytes(b.estimated_remaining_bytes)} · 静态 RAM ~${formatBytes(b.estimated_sram_bytes)}`
        : `超出槽位 ${formatBytes(-b.estimated_remaining_bytes)}！`;

    $("compStatsText").textContent =
      `启用 ${ev.components.active_rodakos.length} 组件 · 拉取 ${ev.components.active_managed.length} 受管包 · 剔除 ${ev.components.excluded_managed.length} 项`;

    // View 2: Phone Apps & Managed Dependencies
    $("tabAppCount").textContent = `${ev.phone_apps.active_count}/${ev.phone_apps.total_count}`;
    $("appsMatrixBadge").textContent = `${ev.phone_apps.active_count} / ${ev.phone_apps.total_count} 启用`;
    const appsGrid = $("phoneAppsGrid");
    appsGrid.innerHTML = "";
    for (const app of ev.phone_apps.apps) {
      const prereqsMet =
        ev.phone_apps.enabled &&
        Boolean(app.stage_b) &&
        (app.stage_a || []).every((f) => ev.features.includes(f)) &&
        (app.extra_stage_b || []).every((ek) => Boolean(ev.stage_b[ek]));
      const tile = document.createElement("div");
      tile.className = `app-tile ${app.active ? "app-on" : "app-off"}`;
      if (prereqsMet) {
        tile.style.cursor = "pointer";
      }
      tile.title = prereqsMet ? `${app.reason} · 点击切换 ${app.stage_b}` : app.reason;
      const statusText = app.active
        ? prereqsMet
          ? "● 已编入 · 点击裁剪"
          : "● 核心常驻"
        : prereqsMet
        ? "○ 已裁剪 · 点击启用"
        : "○ 已裁剪";
      tile.innerHTML = `
        <div class="app-tile-title">${escapeHtml(app.zh_title)}</div>
        <div class="app-tile-id">${escapeHtml(app.title)}</div>
        <div class="app-tile-status">${escapeHtml(statusText)}</div>
      `;
      if (prereqsMet) {
        enableKeyboardButton(tile);
        tile.dataset.app = app.stage_b;
        tile.setAttribute("aria-pressed", String(app.active));
        tile.addEventListener("click", () => {
          markCustomPresetIfChanged();
          state.draft.stage_b[app.stage_b] = !Boolean(ev.stage_b[app.stage_b]);
          evaluateAndRender();
        });
      }
      appsGrid.appendChild(tile);
    }

    $("activeManagedChips").innerHTML = ev.components.active_managed
      .map((name) => {
        const pin = state.bootstrap.managed_pins[name];
        const ver = pin ? `@${pin.locked_version || pin.version}` : "";
        return `<span class="dep-chip dep-on">${escapeHtml(name + ver)}</span>`;
      })
      .join("");

    $("excludedManagedChips").innerHTML =
      ev.components.excluded_managed.length > 0
        ? ev.components.excluded_managed
            .map((name) => `<span class="dep-chip dep-off">${escapeHtml(name)}</span>`)
            .join("")
        : '<span class="muted">无剔除项（旗舰全量启用）</span>';

    $("cloudLeavesList").innerHTML = ev.components.cloud_conditional_units
      .map(
        (u) => `
        <div class="leaf-row">
          <code>${escapeHtml(u.unit)}</code>
          <span class="${u.active ? "ok-text" : "muted"}">
            ${u.active ? `● 已启用 (${escapeHtml(u.gate_feature)})` : `○ 已裁剪 (需 ${escapeHtml(u.gate_feature)})`}
          </span>
        </div>
      `
      )
      .join("");

    // View 3: Generated Files & Commands (including Board Manager amend/ files!)
    $("codeCli").textContent = ev.preview.cli_command;
    $("codeProductJson").textContent =
      ev.mode === "board"
        ? `// 原厂 Board 模式直接使用板级清单 (${ev.board.board}/board.json)\n` +
          ev.preview.product_json
        : ev.preview.product_json;
    $("codeSdkconfigUser").textContent = ev.preview.sdkconfig_defaults_user;
    $("codeAppMain").textContent = ev.preview.app_main_cc;

    const amendGrid = $("amendFilesPreviewGrid");
    amendGrid.innerHTML = "";
    const amendFiles = ev.preview.amend_files || {};
    for (const [fname, fcontent] of Object.entries(amendFiles)) {
      const card = document.createElement("div");
      card.className = "code-card";
      card.innerHTML = `
        <div class="code-card-header">
          <span>amend/${escapeHtml(fname)}</span>
          <button class="btn btn-xs btn-ghost">复制</button>
        </div>
        <pre class="code-block"></pre>
      `;
      card.querySelector("pre").textContent = fcontent;
      card.querySelector("button").addEventListener("click", async () => {
        try {
          await navigator.clipboard.writeText(fcontent);
          showToast(`已复制 amend/${fname}`);
        } catch (_err) {
          showToast("复制失败，请手动选择复制");
        }
      });
      amendGrid.appendChild(card);
    }
    if (ev.preview.custom_cpp_preview) {
      const cppCard = document.createElement("div");
      cppCard.className = "code-card";
      cppCard.innerHTML = `
        <div class="code-card-header">
          <span>custom_peripherals_binding.h (C++20 读取参考代码)</span>
          <button class="btn btn-xs btn-ghost">复制</button>
        </div>
        <pre class="code-block"></pre>
      `;
      cppCard.querySelector("pre").textContent = ev.preview.custom_cpp_preview;
      cppCard.querySelector("button").addEventListener("click", async () => {
        try {
          await navigator.clipboard.writeText(ev.preview.custom_cpp_preview);
          showToast("已复制 custom_peripherals_binding.h 参考代码");
        } catch (_err) {
          showToast("复制失败，请手动选择复制");
        }
      });
      amendGrid.appendChild(cppCard);
    }

    // Update Peripherals badges & render Expert Peripherals Tab
    const periphBadge = summarizePeripheralsBadge(ev);
    $("tabPeriphBadge").textContent = periphBadge;
    if ($("sidebarPeriphSummary")) $("sidebarPeriphSummary").textContent = periphBadge;
    renderPeripheralsWorkbench($("expertPeriphMount"), ev);

    // Render Guided Wizard & SVG DAG
    renderGuidedWizard(ev);
    renderDag(ev);
    syncBoard3DHost();
  }

  // ================= INTERACTIVE AUTO-FIT SVG DAG =================
  function computeConnectedSubgraph(dag, focusId) {
    if (!focusId) return null;
    const connectedNodes = new Set([focusId]);
    const connectedEdges = new Set();

    const downQueue = [focusId];
    const visitedDown = new Set([focusId]);
    while (downQueue.length > 0) {
      const curr = downQueue.shift();
      dag.edges.forEach((edge, idx) => {
        if (edge.source === curr) {
          connectedEdges.add(idx);
          connectedNodes.add(edge.target);
          if (!visitedDown.has(edge.target)) {
            visitedDown.add(edge.target);
            downQueue.push(edge.target);
          }
        }
      });
    }

    const upQueue = [focusId];
    const visitedUp = new Set([focusId]);
    while (upQueue.length > 0) {
      const curr = upQueue.shift();
      dag.edges.forEach((edge, idx) => {
        if (edge.target === curr) {
          connectedEdges.add(idx);
          connectedNodes.add(edge.source);
          if (!visitedUp.has(edge.source)) {
            visitedUp.add(edge.source);
            upQueue.push(edge.source);
          }
        }
      });
    }
    return { nodes: connectedNodes, edges: connectedEdges };
  }

  function applyDagSizing() {
    const svg = $("dagSvg");
    const wrap = $("dagCanvasWrap");
    if (!svg || !wrap || wrap.clientWidth <= 0 || wrap.clientHeight <= 0) return;

    const natW = state.dagView.lastNaturalW;
    const natH = state.dagView.lastNaturalH;

    if (state.dagView.mode === "read") {
      state.dagView.scale = Math.min(1, Math.max(240, wrap.clientWidth - 18) / natW);
    }
    if (state.dagView.mode === "fit") {
      const availW = Math.max(240, wrap.clientWidth - 18);
      const availH = Math.max(160, wrap.clientHeight - 18);
      const fitScale = Math.min(availW / natW, availH / natH, 1.08);
      state.dagView.scale = fitScale;
    }

    const w = Math.round(natW * state.dagView.scale);
    const h = Math.round(natH * state.dagView.scale);
    svg.style.width = `${w}px`;
    svg.style.height = `${h}px`;
  }

  function renderDag(ev) {
    const svg = $("dagSvg");
    if (!ev || !ev.dag) return;
    const showTrimmed = $("chkShowTrimmedNodes").checked;

    const visibleNodes = ev.dag.nodes.filter((n) => showTrimmed || n.active);
    const visibleIds = new Set(visibleNodes.map((n) => n.id));
    const visibleEdges = ev.dag.edges.filter(
      (e) => visibleIds.has(e.source) && visibleIds.has(e.target) && (showTrimmed || e.active)
    );

    if (state.selectedDagNodeId && !visibleIds.has(state.selectedDagNodeId)) {
      state.selectedDagNodeId = null;
    }

    const layers = [[], [], [], []];
    for (const n of visibleNodes) {
      layers[n.layer].push(n);
    }

    const colX = [12, 218, 439, 668];
    const nodeW = [168, 166, 186, 190];
    const maxTitleChars = [20, 19, 22, 22];
    const maxSubChars = [22, 22, 24, 25];
    const nodeH = 42;
    const gapY = 9;
    const headerH = 34;
    const maxCount = Math.max(...layers.map((l) => l.length), 1);
    const totalH = Math.max(320, headerH + maxCount * (nodeH + gapY) + 24);
    const totalW = 870;

    state.dagView.lastNaturalW = totalW;
    state.dagView.lastNaturalH = totalH;
    svg.setAttribute("viewBox", `0 0 ${totalW} ${totalH}`);

    const posMap = new Map();
    const layerTitles = [
      "目标入口",
      "Stage A 功能模块",
      "系统核心与 HAL",
      "受管依赖包",
    ];

    for (let col = 0; col < 4; col++) {
      const list = layers[col];
      const colHeight = list.length * nodeH + Math.max(0, list.length - 1) * gapY;
      const startY = headerH + Math.max(10, (Math.min(totalH, 470) - headerH - colHeight) / 2);
      list.forEach((node, idx) => {
        posMap.set(node.id, {
          x: colX[col],
          y: startY + idx * (nodeH + gapY),
          w: nodeW[col],
          h: nodeH,
          col,
          node,
        });
      });
    }

    const filteredDag = { nodes: visibleNodes, edges: visibleEdges };
    const subgraph = computeConnectedSubgraph(filteredDag, state.selectedDagNodeId);

    const parts = [];
    parts.push(`
      <defs>
        <marker id="arrow-active" markerWidth="7" markerHeight="7" refX="6" refY="3.5" orient="auto">
          <polygon points="0 0, 7 3.5, 0 7" fill="#38bdf8" />
        </marker>
        <marker id="arrow-prereq" markerWidth="7" markerHeight="7" refX="6" refY="3.5" orient="auto">
          <polygon points="0 0, 7 3.5, 0 7" fill="#f59e0b" />
        </marker>
        <marker id="arrow-trimmed" markerWidth="6" markerHeight="6" refX="5" refY="3" orient="auto">
          <polygon points="0 0, 6 3, 0 6" fill="#475569" />
        </marker>
      </defs>
    `);

    for (let col = 0; col < 4; col++) {
      parts.push(`
        <text x="${colX[col]}" y="21" fill="#93a4bf" font-size="11.5" font-weight="700">
          ${escapeHtml(layerTitles[col])}
        </text>
      `);
    }

    visibleEdges.forEach((edge, idx) => {
      const src = posMap.get(edge.source);
      const dst = posMap.get(edge.target);
      if (!src || !dst) return;

      const sameLayer = src.node.layer === dst.node.layer;
      let d = "";
      if (sameLayer) {
        const x1 = src.x + src.w;
        const y1 = src.y + src.h / 2;
        const x2 = dst.x + dst.w;
        const y2 = dst.y + dst.h / 2;
        const arcOffset = 26 + Math.min(32, Math.abs(y2 - y1) * 0.15);
        d = `M ${x1} ${y1} C ${x1 + arcOffset} ${y1}, ${x2 + arcOffset} ${y2}, ${x2} ${y2}`;
      } else {
        const x1 = src.x + src.w;
        const y1 = src.y + src.h / 2;
        const x2 = dst.x;
        const y2 = dst.y + dst.h / 2;
        const midX = (x1 + x2) / 2;
        d = `M ${x1} ${y1} C ${midX} ${y1}, ${midX} ${y2}, ${x2} ${y2}`;
      }

      const isPrereq = edge.kind === "prerequisite" || edge.kind === "transport_peer";
      const stroke = edge.active ? (isPrereq ? "#f59e0b" : "#38bdf8") : "#334155";
      let width = edge.active ? (isPrereq ? 1.8 : 1.45) : 1.0;
      const dash = edge.active ? (isPrereq ? "4,2" : "") : "3,4";
      const marker = edge.active
        ? isPrereq
          ? "url(#arrow-prereq)"
          : "url(#arrow-active)"
        : "url(#arrow-trimmed)";
      let opacity = edge.active ? 0.74 : 0.28;

      let dimmedClass = "";
      if (subgraph) {
        if (subgraph.edges.has(idx)) {
          width += 0.9;
          opacity = 1.0;
        } else {
          dimmedClass = " dimmed";
        }
      }

      parts.push(`
        <path class="dag-edge${dimmedClass}" d="${d}"
          stroke="${stroke}" stroke-width="${width}"
          ${dash ? `stroke-dasharray="${dash}"` : ""}
          opacity="${opacity}" marker-end="${marker}" />
      `);
    });

    for (const [id, info] of posMap.entries()) {
      const n = info.node;
      let fill = "#131c2e";
      let stroke = "#334155";
      let dash = "";
      let titleColor = "#e6edf7";
      let subColor = "#93a4bf";

      if (n.kind === "entry") {
        fill = "#142e56";
        stroke = "#60a5fa";
      } else if (n.kind === "stage_a") {
        if (n.active) {
          fill = "#0f3046";
          stroke = "#38bdf8";
        } else {
          fill = "#111b2d";
          stroke = n.blocked ? "#7f1d1d" : "#475569";
          dash = "4,3";
          titleColor = "#64748b";
          subColor = "#475569";
        }
      } else if (n.kind === "core" || n.kind === "hal") {
        fill = "#241f40";
        stroke = "#a78bfa";
      } else if (n.kind === "managed") {
        if (n.active) {
          fill = "#0d3036";
          stroke = "#2dd4bf";
        } else {
          fill = "#111b2d";
          stroke = "#334155";
          dash = "3,3";
          titleColor = "#64748b";
          subColor = "#475569";
        }
      }

      if (state.selectedDagNodeId === id) {
        stroke = "#facc15";
      }
      const dimmedClass = subgraph && !subgraph.nodes.has(id) ? " dimmed" : "";
      const safeTitle = truncateMiddle(n.label, maxTitleChars[info.col]);
      const safeSub = truncateMiddle(n.sublabel, maxSubChars[info.col]);

      parts.push(`
        <g class="dag-node${dimmedClass}" data-node-id="${escapeHtml(id)}">
          <title>${escapeHtml(n.label + " — " + n.sublabel + "\n" + (n.reason || ""))}</title>
          <rect x="${info.x}" y="${info.y}" width="${info.w}" height="${info.h}" rx="7"
            fill="${fill}" stroke="${stroke}" stroke-width="${state.selectedDagNodeId === id ? 2.2 : 1.3}"
            ${dash ? `stroke-dasharray="${dash}"` : ""} />
          <text x="${info.x + 11}" y="${info.y + 17}" fill="${titleColor}" font-size="12" font-weight="700" font-family="Cascadia Code, Consolas, monospace">
            ${escapeHtml(safeTitle)}
          </text>
          <text x="${info.x + 11}" y="${info.y + 32}" fill="${subColor}" font-size="10.5">
            ${escapeHtml(safeSub)}
          </text>
        </g>
      `);
    }

    svg.innerHTML = parts.join("");
    applyDagSizing();

    svg.querySelectorAll(".dag-node").forEach((g) => {
      const nid = g.getAttribute("data-node-id");
      enableKeyboardButton(g);
      g.setAttribute("aria-pressed", String(state.selectedDagNodeId === nid));
      g.addEventListener("click", (e) => {
        e.stopPropagation();
        const restore = rememberFocus();
        state.selectedDagNodeId = state.selectedDagNodeId === nid ? null : nid;
        renderDag(state.evaluation);
        restore();
      });
    });

    updateDagInspector(ev);
  }

  function updateDagInspector(ev) {
    const titleEl = $("dagNodeTitle");
    const reasonEl = $("dagNodeReason");
    const toggleBtn = $("btnDagToggleFeature");

    if (!state.selectedDagNodeId || !ev?.dag) {
      titleEl.textContent = "点击图中任意节点高亮其完整上下游依赖树";
      reasonEl.textContent = "默认仅展示当前启用链路，勾选右上角「对比已裁剪项」可查看全量模块对照";
      toggleBtn.classList.add("hidden");
      return;
    }

    const node = ev.dag.nodes.find((n) => n.id === state.selectedDagNodeId);
    if (!node) return;
    titleEl.textContent = `${node.label} (${node.sublabel})`;
    reasonEl.textContent = node.reason || "";

    if (node.kind === "stage_a" && state.draft.mode !== "board") {
      toggleBtn.classList.remove("hidden");
      toggleBtn.textContent = node.active
        ? `裁剪模块 '${node.feature_id}'`
        : `启用模块 '${node.feature_id}'`;
      toggleBtn.onclick = () => toggleStageAFeature(node.feature_id, !node.active);
    } else {
      toggleBtn.classList.add("hidden");
    }
  }

  async function evaluateAndRender() {
    persistDraft();
    const version = ++state.evaluationVersion;
    state.evaluating = true;
    $("evaluationFailure").classList.add("hidden");
    $("wizValidDot").textContent = "正在校验…";
    $("wizReviewSummary").setAttribute("aria-busy", "true");
    $("validationMessages").replaceChildren();
    $("validationSub").textContent = "";
    $("wizValidDot").className = "mini-status-pill";
    $("wizValidDot").disabled = true;
    $("validationTitle").textContent = "正在校验…";
    syncActions();
    try {
      const ev = await apiPost("/api/evaluate", state.draft);
      if (version !== state.evaluationVersion) return;
      const restore = rememberFocus();
      state.evaluating = false;
      state.evaluation = ev;
      $("wizReviewSummary").removeAttribute("aria-busy");
      state.currentArtifact = ev.existing_artifact || null;
      syncInputsFromDraft();
      renderSidebarControls(ev);
      renderSummaryAndViews(ev);
      renderFlashStudioPanel();
      if (state.currentArtifact) {
        renderArtifactReport(state.currentArtifact);
      } else {
        $("tabArtifactBadge").classList.add("hidden");
        $("artifactEmpty").classList.remove("hidden");
        $("artifactContent").classList.add("hidden");
      }
      restore();
    } catch (err) {
      if (version !== state.evaluationVersion) return;
      state.evaluation = null;
      state.evaluating = false;
      state.currentArtifact = null;
      $("wizValidDot").textContent = "校验失败";
      $("validationTitle").textContent = "校验失败";
      $("evaluationFailure").classList.remove("hidden");
      $("evaluationFailure").querySelector("span").textContent = "无法更新配置，当前预览已过期。" + err.message;
      syncActions();
      showToast(`配置评估出错: ${err.message}`);
    }
  }

  // ================= Console & Local Build Execution =================
  function appendConsoleLine(stream, text) {
    const out = $("consoleOutput");
    const div = document.createElement("div");
    let cls = "log-line";
    if (stream === "system") cls += " log-system";
    else if (text.includes("✅") || text.includes("Succeeded") || text.includes("Validated board")) cls += " log-ok";
    else if (text.includes("❌") || text.includes("FAILED") || text.includes("FATAL_ERROR") || text.includes("error:")) cls += " log-err";
    else if (text.includes("⚠️") || text.includes("warning:") || text.includes("Board Manager guard")) cls += " log-warn";
    div.className = cls;
    div.textContent = text;
    out.appendChild(div);
    if ($("chkAutoScroll").checked) {
      out.scrollTop = out.scrollHeight;
    }
  }

  const flashLabels = {
    PreserveNvs: "增量刷写",
    AppOnly: "仅刷应用",
    SignedBundle: "签名刷写",
    VerifyOnly: "只读核验",
    EraseAll: "擦除并刷写",
  };

  function populatePortSelectors(portsList) {
    state.serialPorts = Array.isArray(portsList) ? portsList : [];
    if (!state.portEdited && !state.flashConfig.port) {
      state.flashConfig.port = (state.serialPorts.find(p => p.is_usb) || state.serialPorts[0])?.port || "";
    }
    $("serialPorts").replaceChildren(...state.serialPorts.map(p => new Option(p.description || p.port, p.port)));
    syncActions();
  }

  function syncActions() {
    const { port, flashMode } = state.flashConfig;
    const known = state.serialPorts.some(p => p.port === port);
    const validPort = /^(COM\d{1,3}|\/dev\/(?:tty|cu)[\w.-]+)$/i.test(port);
    const hint = !port ? "请选择或输入串口" : !validPort ? "串口格式无效" : known ? "已检测到" : "未检测到，请核对";
    for (const input of document.querySelectorAll("[data-port]")) {
      if (input.value !== port) input.value = port;
      input.title = hint;
      input.classList.toggle("port-unknown", !known);
    }
    for (const status of document.querySelectorAll("[data-port-state]")) {
      status.textContent = hint;
      status.className = known ? "muted" : "warn-text";
    }
    const disabled = state.jobRunning || state.reviewing || state.evaluating || !state.evaluation?.valid;
    const product = state.draft.mode === "product";
    document.body.classList.toggle("product", product);
    $("draftBadge").classList.toggle("hidden", state.activePresetKey !== "__custom__");
    $("draftBadge").textContent = state.draft.product || "未命名";
    const readOnly = flashMode === "VerifyOnly";
    const artifact = state.currentArtifact;
    const current = Boolean(artifact?.bin_exists && artifact.recipe_matches);
    const existing = Boolean(artifact?.bin_exists);
    const useExisting = current || (existing && readOnly);
    const label = flashLabels[flashMode];
    const target = port ? " " + port : "";
    const compile = product ? "保存并编译" : "编译";
    const combined = compile + " · " + label;
    $("btnBuild").textContent = compile;
    $("btnWizCompile").textContent = compile;
    $("btnConfigure").querySelector("span").textContent = product ? "保存并配置" : "配置";
    $("btnSaveProduct").classList.toggle("hidden", !product);
    for (const id of ["btnBuild", "btnWizCompile", "btnConfigure", "btnValidate", "btnSaveProduct"]) {
      $(id).disabled = Boolean(disabled || (id === "btnSaveProduct" && !product));
    }
    $("btnBuildMenu").disabled = Boolean(disabled);
    if (disabled) closeBuildMenu();
    // The confirmation dialog lists the save step, so the top bar keeps the shorter label.
    $("btnQuickFlash").textContent = useExisting ? label : "编译并" + label;
    $("btnQuickFlash").title = (useExisting ? label : combined) + target + " · " + hint;
    $("btnWizBuildAndFlash").textContent = combined + target;
    $("wizArtifactState").textContent = !existing ? "待编译" : current ? "镜像匹配" : "镜像未匹配，需重新编译";
    const direct = $("btnStudioFlashExisting");
    if (direct) {
      direct.textContent = !existing || current ? label + target : (readOnly ? "用历史镜像核验" : "刷写历史镜像") + target;
      $("btnStudioBuildAndFlash").textContent = combined + target;
    }
    for (const id of ["btnQuickFlash", "btnWizBuildAndFlash", "btnStudioFlashExisting", "btnStudioBuildAndFlash"]) {
      const btn = $(id);
      if (!btn) continue;
      btn.disabled = Boolean(disabled || !validPort || (btn === direct && !existing));
      btn.classList.toggle("destructive", flashMode === "EraseAll");
    }
  }

  function closeBuildMenu(restoreFocus = false) {
    const menu = $("buildMenu");
    if (menu.classList.contains("hidden")) return;
    menu.classList.add("hidden");
    $("btnBuildMenu").setAttribute("aria-expanded", "false");
    if (restoreFocus) $("btnBuildMenu").focus();
  }

  function bindBuildMenu() {
    const toggle = $("btnBuildMenu");
    const menu = $("buildMenu");
    const items = () => [...menu.querySelectorAll(".menu-item")].filter((el) => !el.disabled && el.getClientRects().length > 0);
    const open = () => {
      menu.classList.remove("hidden");
      toggle.setAttribute("aria-expanded", "true");
      items()[0]?.focus();
    };
    toggle.addEventListener("click", () => (menu.classList.contains("hidden") ? open() : closeBuildMenu()));
    toggle.addEventListener("keydown", (e) => {
      if (e.key === "ArrowDown") {
        e.preventDefault();
        open();
      }
    });
    menu.addEventListener("keydown", (e) => {
      const list = items();
      const idx = list.indexOf(document.activeElement);
      if (e.key === "Escape") {
        e.preventDefault();
        closeBuildMenu(true);
      } else if (e.key === "ArrowDown" || e.key === "ArrowUp") {
        e.preventDefault();
        const step = e.key === "ArrowDown" ? 1 : -1;
        list[(idx + step + list.length) % list.length]?.focus();
      } else if (e.key === "Tab") {
        closeBuildMenu();
      }
    });
    document.addEventListener("pointerdown", (e) => {
      if (!$("buildActions").contains(e.target)) closeBuildMenu();
    });
  }

  async function refreshSerialPorts(silent = false) {
    try {
      const res = await apiGet("/api/ports");
      populatePortSelectors(res.ports || []);
      if (!silent) {
        showToast(
          res.count > 0
            ? `已识别到 ${res.count} 个串口: ${(res.ports || []).map((p) => p.port).join(", ")}`
            : "当前未检测到串口设备，可在烧录面板手动输入 COM 口"
        );
      }
    } catch (err) {
      if (!silent) showToast(`刷新串口失败: ${err.message}`);
    }
  }

  function renderFlashStudioPanel() {
    const mount = $("artifactFlashStudioMount");
    if (!mount) return;
    const ev = state.evaluation;
    const art = state.currentArtifact;
    const isRecovery = ev
      ? ev.budget?.partition_file === "partitions_16m.csv"
      : Boolean(art?.has_recovery_slot);
    if (!isRecovery && state.flashConfig.flashMode === "SignedBundle") {
      state.flashConfig.flashMode = "PreserveNvs";
    }

    const binReady = Boolean(art?.bin_exists);
    const buildDirLabel = art?.build_dir || ev?.preview?.build_dir || "build";
    const layoutBadge = isRecovery
      ? "16 MiB Immutable Recovery (主应用 -> 0x2a0000，保护 0x20000 Recovery)"
      : `${ev?.module_spec?.flash_mb || 4} MiB Direct A/B (${ev?.budget?.partition_file || "partitions_4m_ab.csv"})`;

    const modeDefs = [
      {
        id: "PreserveNvs",
        title: "保留 NVS 智能增量 (推荐)",
        tag: "默认安全",
        danger: false,
        desc: isRecovery
          ? "先只读核验 0x8000 分区表与 0x20000 Recovery 存在，仅刷 0xf000 + 0x2a0000 主槽；100% 保留 NVS 与 OTA 日志。"
          : "先探针核对引导与分区表：一致时仅快速写 ota_0；变更时同步引导+分区表并完整跳过 0x9000 NVS。",
      },
      {
        id: "AppOnly",
        title: "极速仅刷应用槽 (AppOnly)",
        tag: "最快",
        danger: false,
        desc: "严格要求板端 Bootloader 与分区表已匹配当前构建，仅写入 otadata + 主应用槽，绝不擦写引导与 NVS。",
      },
      ...(isRecovery
        ? [
            {
              id: "SignedBundle",
              title: "开发密钥签名包守卫刷写",
              tag: "BigSmart OTA包",
              danger: false,
              desc: "调用 build_ota_bundle.ps1 (-BuildDir) 生成签名包，再通过 flash_and_test.ps1 守卫增量刷写。",
            },
          ]
        : []),
      {
        id: "VerifyOnly",
        title: "只读核验设备分区与引导",
        tag: "零写入",
        danger: false,
        desc: "只读比对板端 Bootloader / 分区表（BigSmart 含 Recovery 镜像头），不写入任何 Flash 字节。",
      },
      {
        id: "EraseAll",
        title: "整片擦除首次迁移 (-Erase)",
        tag: "会清空配网",
        danger: true,
        desc: isRecovery
          ? "擦除前自动备份 0x9000 NVS 到 build/device-backup/，并自动打包同时写入签名 Recovery + 主应用。"
          : "擦除前自动备份 0x9000 NVS 到 build/device-backup/，随后整片擦除并写入全新引导、分区表与 ota_0。",
      },
    ];

    const current = binReady && art.recipe_matches;
    const wizModes = $("wizFlashModes");
    if (wizModes) {
      wizModes.innerHTML = modeDefs
        .map((m) => {
          const activeCls = state.flashConfig.flashMode === m.id ? "active" : "";
          const dangerCls = m.danger ? "danger" : "";
          return `
            <label class="flash-mode-card ${activeCls} ${dangerCls}" data-fmode="${escapeHtml(m.id)}">
              <div class="flash-mode-title">
                <span>${m.danger ? "⚠ " : ""}${escapeHtml(m.title)}</span>
                <span class="badge">${escapeHtml(m.tag)}</span>
              </div>
              <div class="flash-mode-desc">${escapeHtml(m.desc)}</div>
            </label>
          `;
        })
        .join("");
      wizModes.querySelectorAll(".flash-mode-card").forEach((card) => {
        choice(card, "wiz-flash-mode", card.dataset.fmode, card.dataset.fmode === state.flashConfig.flashMode, () => {
          const restore = rememberFocus();
          state.flashConfig.flashMode = card.dataset.fmode;
          renderFlashStudioPanel();
          restore();
        });
      });
    }

    const modeCardsHtml = modeDefs
      .map((m) => {
        const activeCls = state.flashConfig.flashMode === m.id ? "active" : "";
        const dangerCls = m.danger ? "danger" : "";
        return `
          <label class="flash-mode-card ${activeCls} ${dangerCls}" data-fmode="${escapeHtml(m.id)}">
            <div class="flash-mode-title">
              <span>${m.danger ? "⚠ " : ""}${escapeHtml(m.title)}</span>
              <span class="badge">${escapeHtml(m.tag)}</span>
            </div>
            <div class="flash-mode-desc">${escapeHtml(m.desc)}</div>
          </label>
        `;
      })
      .join("");

    mount.innerHTML = `
      <div class="card flash-studio-card">
        <div class="card-header">
          <h3>⚡ 在线设备安全烧录与增量刷写工作台</h3>
          <span class="badge">${escapeHtml(layoutBadge)}</span>
        </div>
        <p class="card-desc">底层统一通过 <code>flash_rodakos.ps1</code> 解析真实 <code>partition-table.bin</code> 槽位偏移，彻底杜绝 BigSmart <code>0x20000</code> 误覆盖并默认保留 <code>0x9000</code> NVS 配网凭据。</p>

        <div class="flash-toolbar-row">
          <div class="flash-port-controls">
            <label for="studioPortCustomInput">目标串口</label>
            <input id="studioPortCustomInput" class="port-select" data-port list="serialPorts" placeholder="选择或输入串口" autocomplete="off" />
            <span data-port-state></span>
            <button id="btnStudioRefreshPorts" class="btn btn-xs btn-secondary" type="button">↻ 刷新串口</button>
          </div>
          <div class="muted" style="font-size:11.5px">
            目标产物：<code>${escapeHtml(buildDirLabel)}/rodakos.bin</code>
            ${current ? '<b class="ok-text">配置匹配</b>' : binReady ? '<b class="warn-text">配置变化或来源未知，请重新编译</b>' : '待编译'}
          </div>
        </div>

        <div class="flash-modes-grid">${modeCardsHtml}</div>

        <div class="flash-actions-row">
          <label class="inline-toggle" style="font-size:12px">
            <input type="checkbox" id="chkFlashVerifyBoot" ${state.flashConfig.verifyBoot ? "checked" : ""} ${state.flashConfig.flashMode === "VerifyOnly" ? "disabled" : ""} />
            <span>刷写后自动采集串口并验证冷启动健康标记与本地 OTA 确认 (<code>-VerifyBoot</code>)</span>
          </label>
          <div class="flash-btns-wrap">
            <button id="btnStudioFlashExisting" class="btn btn-flash" type="button" ${!binReady || state.jobRunning || !ev?.valid ? "disabled" : ""}>
              ⚡ 立即刷写现有固件
            </button>
            <button id="btnStudioBuildAndFlash" class="btn btn-primary" type="button" ${state.jobRunning || !ev?.valid ? "disabled" : ""}>
              🚀 编译并立即刷写
            </button>
          </div>
        </div>
      </div>
    `;

    syncActions();
    const btnRef = $("btnStudioRefreshPorts");
    if (btnRef) btnRef.addEventListener("click", () => refreshSerialPorts(false));

    mount.querySelectorAll(".flash-mode-card").forEach((card) => {
      choice(card, "flash-mode", card.dataset.fmode, card.dataset.fmode === state.flashConfig.flashMode, () => {
        const restore = rememberFocus();
        state.flashConfig.flashMode = card.dataset.fmode;
        renderFlashStudioPanel();
        restore();
      });
    });

    const chkVb = $("chkFlashVerifyBoot");
    if (chkVb) {
      chkVb.addEventListener("change", (e) => {
        state.flashConfig.verifyBoot = e.target.checked;
      });
    }

    const btnFlashNow = $("btnStudioFlashExisting");
    if (btnFlashNow) {
      btnFlashNow.addEventListener("click", () => triggerFlashJob("flash"));
    }
    const btnBuildFlash = $("btnStudioBuildAndFlash");
    if (btnBuildFlash) {
      btnBuildFlash.addEventListener("click", () => triggerFlashJob("build_and_flash"));
    }
  }

  function triggerFlashJob(action) {
    const { port, flashMode, verifyBoot } = state.flashConfig;
    const artifact = state.currentArtifact;
    const opts = { port, flash_mode: flashMode, verify_boot: verifyBoot && flashMode !== "VerifyOnly" };
    if (action === "flash") opts.expected_sha256 = artifact?.sha256;
    if (action === "flash" && artifact?.bin_exists && !artifact.recipe_matches) {
      opts.history_sha256 = artifact.sha256;
    }
    startLocalAction(action, opts);
  }

  function renderArtifactReport(art) {
    if (!art) return;
    state.currentArtifact = art;
    renderFlashStudioPanel();
    $("tabArtifactBadge").classList.remove("hidden");
    $("tabArtifactBadge").textContent = art.recipe_matches ? "配置匹配" : "历史镜像";
    $("artifactEmpty").classList.add("hidden");
    const container = $("artifactContent");
    container.classList.remove("hidden");

    const sizeStr = art.bin_exists
      ? `${formatBytes(art.image_size_bytes)} (${art.image_size_bytes.toLocaleString()} B)`
      : "仅生成配置 (未编译 bin)";
    const slotUsageStr = art.bin_exists
      ? `${art.slot_usage_percent}% (剩余 ${formatBytes(art.remaining_bytes)})`
      : `${formatBytes(art.slot_capacity_bytes)} 容量`;
    const compCountStr = art.build_components_count ? `${art.build_components_count} 个组件` : "—";

    const rodakosTags = (art.rodakos_build_components || [])
      .map((c) => `<span class="dep-chip dep-on">${escapeHtml(c)}</span>`)
      .join("");
    const managedTags = (art.managed_build_components || [])
      .map((c) => `<span class="dep-chip dep-on">${escapeHtml(c)}</span>`)
      .join("");
    const flashCmds = (art.flash_guidance?.commands || []).join("\n\n");

    container.innerHTML = `
      <div class="artifact-kpi-grid">
        <div class="kpi-box">
          <div class="kpi-label">固件镜像体积 (rodakos.bin)</div>
          <div class="kpi-val">${escapeHtml(sizeStr)}</div>
        </div>
        <div class="kpi-box">
          <div class="kpi-label">分区槽位 (${escapeHtml(art.slot_name)}) 实测占用</div>
          <div class="kpi-val">${escapeHtml(slotUsageStr)}</div>
        </div>
        <div class="kpi-box">
          <div class="kpi-label">ESP-IDF 实际解析构建组件数</div>
          <div class="kpi-val">${escapeHtml(compCountStr)}</div>
        </div>
        <div class="kpi-box">
          <div class="kpi-label">隔离输出目录</div>
          <div class="kpi-val" style="font-size:12.5px">${escapeHtml(art.build_dir)}</div>
        </div>
      </div>

      ${art.sha256 ? `
      <div class="card">
        <div class="card-header"><h3>固件 SHA-256 校验指纹</h3></div>
        <code>${escapeHtml(art.sha256)}</code>
      </div>` : ""}

      ${(rodakosTags || managedTags) ? `
      <div class="card">
        <div class="card-header"><h3>project_description.json 实测链接组件清单</h3></div>
        <p class="card-desc">直接读取自 ESP-IDF 生成的构建元数据，验证未选模块确实未进入编译图：</p>
        <h4 class="col-heading">RodakOS 模块组件</h4>
        <div class="chip-cloud" style="margin-bottom:10px">${rodakosTags || '<span class="muted">—</span>'}</div>
        <h4 class="col-heading">受管第三方组件 (managed_components)</h4>
        <div class="chip-cloud">${managedTags || '<span class="muted">—</span>'}</div>
      </div>` : ""}

      <div class="card">
        <div class="card-header">
          <h3>烧录与 OTA 打包指引 — ${escapeHtml(art.flash_guidance?.layout || "")}</h3>
        </div>
        <div class="notice-banner" style="margin-top:6px">${escapeHtml(art.flash_guidance?.warning || "")}</div>
        <pre class="code-block">${escapeHtml(flashCmds)}</pre>
      </div>
    `;
  }

  function updateBuildStatusUI(snapshot) {
    const running = snapshot.state === "running";
    state.jobRunning = running;
    state.lastJobState = snapshot.state;

    const pill = $("jobStatePill");
    pill.className = `job-pill job-${snapshot.state}`;
    pill.textContent = snapshot.state.toUpperCase();

    // Update topbar terminal toggle status dot
    const topDot = $("topConsoleDot");
    if (topDot) {
      topDot.className = "console-mini-dot";
      if (["running", "succeeded", "failed"].includes(snapshot.state)) {
        topDot.classList.add(snapshot.state);
      }
    }

    $("jobTargetText").textContent = snapshot.target
      ? `${snapshot.action.toUpperCase()} · ${snapshot.target}`
      : "等待执行本地编译或配置校验";
    $("jobElapsedText").textContent = snapshot.job_id > 0 ? `${snapshot.elapsed_seconds.toFixed(1)}s` : "";
    $("jobStageText").textContent = snapshot.progress?.stage || "";

    const pWrap = $("ninjaProgressBarWrap");
    if (snapshot.progress && snapshot.progress.total > 0) {
      pWrap.classList.remove("hidden");
      const pct = Math.min(100, Math.round((snapshot.progress.current / snapshot.progress.total) * 100));
      $("ninjaBarFill").style.width = `${pct}%`;
      $("ninjaStepText").textContent = `${snapshot.progress.current}/${snapshot.progress.total}`;
    } else {
      pWrap.classList.add("hidden");
    }

    $("btnCancelBuild").classList.toggle("hidden", !running);
    $("btnBuild").classList.toggle("hidden", running);
    renderFlashStudioPanel();

    let productSavedInBatch = false;
    if (Array.isArray(snapshot.logs)) {
      for (const entry of snapshot.logs) {
        if (entry.seq > state.lastLogSeq) {
          state.lastLogSeq = entry.seq;
          appendConsoleLine(entry.stream, entry.line);
          if (state.pendingPersist && entry.stream === "system" && entry.line.startsWith("Saved declarative product")) {
            const savedDraft = state.pendingPersist;
            const savedFromCustom = state.activePresetKey === "__custom__" &&
              JSON.stringify(savedDraft) === JSON.stringify(state.draft);
            markDraftPersisted(savedDraft, savedFromCustom);
            if (savedFromCustom && !adoptSavedProductPreset(savedDraft)) {
              state.pendingAdopt = savedDraft;
            }
            state.pendingPersist = null;
            productSavedInBatch = true;
          }
        }
      }
    }

    if (!running && snapshot.job_id > 0) {
      state.pendingPersist = null;
      evaluateAndRender();
      if (["configure", "build", "build_and_flash"].includes(snapshot.action)) {
        refreshBootstrapProducts();
      }
    } else if (productSavedInBatch) {
      refreshBootstrapProducts();
    }
  }

  function attachBuildStream(sinceSeq) {
    if (state.eventSource) {
      state.eventSource.close();
      state.eventSource = null;
    }
    const es = new EventSource(`/api/build/stream?since=${sinceSeq}`);
    state.eventSource = es;
    es.addEventListener("status", (ev) => {
      try {
        const snapshot = JSON.parse(ev.data);
        updateBuildStatusUI(snapshot);
        if (snapshot.state !== "running") {
          es.close();
          state.eventSource = null;
          if (snapshot.state === "succeeded") {
            if (snapshot.action === "build") {
              showToast("✅ 固件编译完成！可在顶部或「编译产物与安全烧录」页一键保留 NVS 刷写。");
            } else if (snapshot.action === "flash" || snapshot.action === "build_and_flash") {
              showToast(snapshot.target?.includes("VerifyOnly") ? "设备只读核验完成" : "设备刷写完成");
            }
          }
        }
      } catch (_err) {
        // Ignore malformed frame
      }
    });
    es.onerror = () => {
      es.close();
      state.eventSource = null;
    };
  }

  async function confirmAction(action, draft, flash) {
    const saves = draft.mode === "product" && ["save", "build", "configure", "build_and_flash"].includes(action);
    if (!saves && !flash) return true;

    const dialog = $("confirmAction");
    const actionNames = { save: "保存", build: "编译", configure: "配置", build_and_flash: "编译" };
    const label = [saves && action !== "save" && "保存", actionNames[action], flash && flashLabels[flash.flash_mode]]
      .filter(Boolean).join(" · ");
    $("confirmTitle").textContent = label;
    const summary = [draft.board + (draft.mode === "board" ? "" : " / " + draft.product)];
    const changes = $("confirmChanges");
    changes.replaceChildren();
    dialog.returnValue = "";
    if (saves) {
      const preview = await apiPost("/api/products/preview", draft);
      summary.push(preview.product_dir + " / " + (preview.changes.length ? preview.changes.length + " 个文件将变更" : "无文件变更"));
      for (const item of preview.changes) {
        const row = document.createElement("details");
        const tag = { create: "新建", update: "修改", delete: "删除" }[item.operation];
        row.innerHTML = `<summary>${tag} · ${escapeHtml(item.file)}</summary><pre>${escapeHtml(item.diff)}</pre>`;
        row.open = item.file.endsWith("/product.json");
        changes.appendChild(row);
      }
    }
    if (flash) {
      const mode = flash.flash_mode;
      summary.push(flashLabels[mode] + " → " + flash.port +
        (state.serialPorts.some(p => p.port === flash.port) ? "" : "（当前未检测到）"));
      if (action === "flash") {
        const art = state.currentArtifact;
        if (flash.history_sha256) summary.push("历史镜像与当前配置未确认匹配，本次不会重新编译。");
        summary.push(art.bin_path + " · " + new Date(art.image_modified * 1000).toLocaleString());
        summary.push("SHA-256 " + art.sha256);
      } else {
        summary.push("将使用本次编译的镜像");
      }
      if (mode === "EraseAll") summary.push("整片擦除将清空 Wi-Fi 和云端绑定。擦除前会先备份 NVS。");
      if (mode === "VerifyOnly") summary.push("只读核验，不写入设备。");
    }
    $("confirmSummary").textContent = summary.join("\n");
    $("confirmAccept").classList.toggle("destructive", flash?.flash_mode === "EraseAll");
    $("confirmAccept").textContent = "确认" + label;
    dialog.showModal();
    return new Promise(resolve => {
      dialog.addEventListener("close", () => resolve(dialog.returnValue === "accept"), { once: true });
    });
  }

  async function startLocalAction(action, flashOptions = null) {
    if (state.jobRunning || state.reviewing || state.evaluating || !state.evaluation?.valid) return;
    state.reviewing = true;
    syncActions();
    const draft = structuredClone(state.draft);
    try {
      if (!await confirmAction(action, draft, flashOptions)) return;
      if (state.evaluating || !state.evaluation?.valid || JSON.stringify(draft) !== JSON.stringify(state.draft)) {
        showToast("配置已变化，请核对后重新提交。");
        return;
      }
      if (action === "save") {
        state.pendingAdopt = null;
        const res = await apiPost("/api/products/save", draft);
        state.bootstrap.products = res.products;
        if (JSON.stringify(draft) === JSON.stringify(state.draft)) {
          const savedFromCustom = state.activePresetKey === "__custom__";
          state.activePresetKey = "product:" + res.product;
          markDraftPersisted(draft, savedFromCustom);
          populatePresetSelect();
        }
        showToast("已保存至 " + res.manifest_path);
        return;
      }
      if (flashOptions?.flash_mode === "EraseAll") flashOptions.erase_confirmed = true;
      if (!state.layout.consoleVisible) toggleConsole(true);
      $("consoleOutput").innerHTML = "";
      state.lastLogSeq = 0;
      state.pendingAdopt = null;
      const status = await apiPost("/api/build/start", { action, draft, flash_options: flashOptions });
      // builder.py writes products/<id>/ inside the job thread and logs the save when it succeeds.
      state.pendingPersist = draft.mode === "product" && ["configure", "build", "build_and_flash"].includes(action)
        ? draft
        : null;
      updateBuildStatusUI(status);
      if (status.state === "running") attachBuildStream(state.lastLogSeq);
    } catch (err) {
      showToast(err.message);
      appendConsoleLine("system", "❌ " + err.message);
    } finally {
      state.reviewing = false;
      syncActions();
    }
  }

  function switchView(viewName) {
    state.activeView = viewName;
    document.querySelectorAll(".view-tab").forEach((btn) => {
      btn.classList.toggle("active", btn.dataset.view === viewName);
    });
    document.querySelectorAll(".view-pane").forEach((pane) => {
      pane.classList.toggle("active", pane.id === `view-${viewName}`);
    });
    if (viewName === "dag") requestAnimationFrame(() => applyDagSizing());
    syncBoard3DHost();
  }

  function bindEvents() {
    bindResizers();

    // Experience Mode Switcher
    $("btnModeGuided").addEventListener("click", () => setExperienceMode("guided"));
    $("btnModeExpert").addEventListener("click", () => setExperienceMode("expert"));

    // Topbar & Inline Window Region Visibility Controls
    $("btnToggleSidebar").addEventListener("click", () => toggleSidebar());
    $("btnHideSidebarInline").addEventListener("click", () => toggleSidebar(false));
    $("btnExpandSidebarRail").addEventListener("click", () => toggleSidebar(true));

    $("btnToggleSummary").addEventListener("click", () => toggleSummary());
    $("btnHideSummaryInline").addEventListener("click", () => toggleSummary(false));
    enableKeyboardButton($("compactSummaryPill"));
    $("compactSummaryPill").addEventListener("click", () => toggleSummary(true));

    $("btnToggleConsole").addEventListener("click", () => toggleConsole());
    $("btnHideConsoleInline").addEventListener("click", () => toggleConsole(false));
    $("btnMaxConsole").addEventListener("click", () => {
      state.layout.consoleMaximized = !state.layout.consoleMaximized;
      applyLayoutState();
    });

    $("btnZenCanvas").addEventListener("click", () => toggleZenCanvas());

    // Keyboard shortcuts for fast window folding
    window.addEventListener("keydown", (e) => {
      if (["INPUT", "SELECT", "TEXTAREA"].includes(document.activeElement?.tagName)) return;
      if (e.key === "[" && state.experience === "expert") {
        e.preventDefault();
        toggleSidebar();
      } else if (e.key === "`") {
        e.preventDefault();
        toggleConsole();
      }
    });

    const sections = document.querySelectorAll("#configSidebar .panel-section");
    const expandSection = (section, expanded) => {
      section.classList.toggle("collapsed", !expanded);
      section.querySelector(".acc-trigger").setAttribute("aria-expanded", String(expanded));
    };
    for (const section of sections) {
      const header = section.querySelector(".acc-trigger");
      enableKeyboardButton(header);
      expandSection(section, !section.classList.contains("collapsed"));
      header.addEventListener("click", () => expandSection(section, section.classList.contains("collapsed")));
    }
    $("btnCollapseAllSections").addEventListener("click", () => sections.forEach(s => expandSection(s, false)));
    $("btnExpandAllSections").addEventListener("click", () => sections.forEach(s => expandSection(s, true)));

    $("wizValidDot").addEventListener("click", locateIssue);
    $("retryEvaluation").addEventListener("click", evaluateAndRender);
    $("wiringPreview").addEventListener("toggle", syncBoard3DHost);

    // Wizard Stepper Navigation
    document.querySelectorAll(".wiz-step").forEach((btn) => {
      btn.addEventListener("click", () => setWizardStep(Number(btn.dataset.step)));
    });
    $("btnWizPrev").addEventListener("click", () => setWizardStep(state.wizStep - 1));
    $("btnWizNext").addEventListener("click", () => {
      const pending = state.evaluation ? issuesByStep(state.evaluation)[state.wizStep] : null;
      if (pending?.errors) showToast(`第 ${state.wizStep} 步还有 ${pending.errors} 项冲突，编译前需要处理。`);
      setWizardStep(state.wizStep + 1);
    });
    $("btnWizToExpert").addEventListener("click", () => {
      setExperienceMode("expert");
      switchView(state.wizStep === 5 ? "files" : "dag");
    });
    $("btnWizCompile").addEventListener("click", () => startLocalAction("build"));
    $("btnWizBuildAndFlash").addEventListener("click", () => triggerFlashJob("build_and_flash"));
    $("wizInputProductId").addEventListener("input", e => {
      markCustomPresetIfChanged();
      state.draft.product = e.target.value.trim();
      evaluateAndRender();
    });
    $("wizInputDeviceName").addEventListener("input", e => {
      markCustomPresetIfChanged();
      state.draft.device_name = e.target.value;
      evaluateAndRender();
    });
    $("wizSelectProfile").addEventListener("change", (e) => applyProfileSmart(e.target.value));

    // Preset Selector
    $("presetSelect").addEventListener("change", (e) => loadPresetValue(e.target.value));

    // Expert Mode Tabs & Metadata
    document.querySelectorAll(".mode-tab").forEach((btn) => {
      btn.addEventListener("click", () => {
        const nextMode = btn.dataset.mode;
        state.draft.mode = nextMode;
        if (nextMode === "board") {
          const b = state.bootstrap.boards.find((item) => item.board === state.draft.board);
          if (b) {
            state.draft.features = [...b.effective_features];
            state.draft.product = b.board;
            state.draft.profile = b.profile;
            state.activePresetKey = `board:${b.board}`;
            $("presetSelect").value = state.activePresetKey;
          }
        } else {
          markCustomPresetIfChanged();
          if (state.draft.product === state.draft.board) {
            state.draft.product = "custom_trimmed_node";
          }
        }
        evaluateAndRender();
      });
    });

    const onMetaChange = () => {
      markCustomPresetIfChanged();
      state.draft.product = $("inputProductId").value.trim();
      state.draft.device_name = $("inputDeviceName").value;
      state.draft.product_key = $("inputProductKey").value.trim();
      evaluateAndRender();
    };
    $("inputProductId").addEventListener("input", onMetaChange);
    $("selectProfile").addEventListener("change", (e) => applyProfileSmart(e.target.value));
    $("inputDeviceName").addEventListener("input", onMetaChange);
    $("inputProductKey").addEventListener("input", onMetaChange);

    // Center Views & DAG Zoom/Fit controls
    document.querySelectorAll(".view-tab").forEach((btn) => {
      btn.addEventListener("click", () => switchView(btn.dataset.view));
    });
    $("btnJumpToPeripherals")?.addEventListener("click", () => switchView("periph"));

    $("chkShowTrimmedNodes").addEventListener("change", () => {
      if (state.evaluation) renderDag(state.evaluation);
    });
    $("btnZoomRead").addEventListener("click", () => {
      state.dagView.mode = "read";
      applyDagSizing();
    });
    $("btnZoomFit").addEventListener("click", () => {
      state.dagView.mode = "fit";
      applyDagSizing();
    });
    $("btnZoomIn").addEventListener("click", () => {
      state.dagView.mode = "manual";
      state.dagView.scale = Math.min(2.0, state.dagView.scale * 1.16);
      applyDagSizing();
    });
    $("btnZoomOut").addEventListener("click", () => {
      state.dagView.mode = "manual";
      state.dagView.scale = Math.max(0.35, state.dagView.scale / 1.16);
      applyDagSizing();
    });
    $("dagCanvasWrap").addEventListener(
      "wheel",
      (e) => {
        if (e.ctrlKey || e.metaKey) {
          e.preventDefault();
          state.dagView.mode = "manual";
          const factor = e.deltaY < 0 ? 1.1 : 1 / 1.1;
          state.dagView.scale = Math.min(2.0, Math.max(0.35, state.dagView.scale * factor));
          applyDagSizing();
        }
      },
      { passive: false }
    );
    $("btnResetDagSelection").addEventListener("click", () => {
      state.selectedDagNodeId = null;
      if (state.evaluation) renderDag(state.evaluation);
    });
    $("dagCanvasWrap").addEventListener("click", () => {
      if (state.selectedDagNodeId) {
        state.selectedDagNodeId = null;
        if (state.evaluation) renderDag(state.evaluation);
      }
    });

    if (typeof ResizeObserver !== "undefined") {
      let rafId = 0;
      const ro = new ResizeObserver(() => {
        if (state.activeView === "dag") {
          if (rafId) cancelAnimationFrame(rafId);
          rafId = requestAnimationFrame(() => {
            rafId = 0;
            applyDagSizing();
          });
        }
      });
      ro.observe($("dagCanvasWrap"));
    }

    // Build / Save / Console actions
    $("btnSaveProduct").addEventListener("click", () => { closeBuildMenu(true); startLocalAction("save"); });
    $("btnValidate").addEventListener("click", () => { closeBuildMenu(true); startLocalAction("validate"); });
    $("btnConfigure").addEventListener("click", () => { closeBuildMenu(true); startLocalAction("configure"); });
    $("btnBuild").addEventListener("click", () => startLocalAction("build"));
    bindBuildMenu();
    document.addEventListener("input", e => {
      if (!e.target.matches("[data-port]")) return;
      state.portEdited = true;
      state.flashConfig.port = e.target.value.trim();
      syncActions();
    });
    $("btnRefreshPorts").addEventListener("click", () => refreshSerialPorts(false));
    $("btnQuickFlash").addEventListener("click", () => {
      const art = state.currentArtifact;
      const canReuse = art?.bin_exists && (art.recipe_matches || state.flashConfig.flashMode === "VerifyOnly");
      triggerFlashJob(canReuse ? "flash" : "build_and_flash");
    });
    $("btnCancelBuild").addEventListener("click", async () => {
      try {
        const status = await apiPost("/api/build/cancel", {});
        updateBuildStatusUI(status);
      } catch (err) {
        showToast(err.message);
      }
    });

    $("btnClearConsole").addEventListener("click", () => {
      $("consoleOutput").innerHTML = "";
    });

    document.querySelectorAll("[data-copy-target]").forEach((btn) => {
      btn.addEventListener("click", async () => {
        const targetEl = $(btn.dataset.copyTarget);
        if (!targetEl) return;
        try {
          await navigator.clipboard.writeText(targetEl.textContent);
          showToast("已复制到剪贴板");
        } catch (_err) {
          showToast("复制失败，请手动选择复制");
        }
      });
    });
    window.addEventListener("rodak-board3d-ready", () => syncBoard3DHost());
    // If another tab discards this open tab's backup key, write it back so unsaved work stays protected.
    window.addEventListener("storage", (event) => {
      if (event.key === draftKey && event.newValue === null && hasUnsavedDraft()) persistDraft();
    });
    // The restore prompt covers reloads; only warn when the draft could not be stored.
    window.addEventListener("beforeunload", (event) => {
      if (!state.draftStorageOk && hasUnsavedDraft()) event.preventDefault();
    });
  }

  async function init() {
    bindEvents();
    syncActions();
    applyLayoutState();
    setWizardStep(1);
    try {
      const boot = await apiGet("/api/bootstrap");
      state.bootstrap = boot;
      renderIdfBadge(boot.idf_environment);
      populatePortSelectors(boot.serial_ports?.ports || []);
      populatePresetSelect();

      const storedDrafts = readStoredDrafts(boot);
      if (storedDrafts.length) offerDraftRestore(storedDrafts);

      if (boot.products.some((p) => p.product === "env_display_node")) {
        loadPresetValue("product:env_display_node");
      } else if (boot.boards.length > 0) {
        loadPresetValue(`board:${boot.boards[0].board}`);
      }

      if (boot.build_status && boot.build_status.job_id > 0) {
        updateBuildStatusUI(boot.build_status);
        if (boot.build_status.state === "running") {
          toggleConsole(true);
          attachBuildStream(state.lastLogSeq);
        }
      }
    } catch (err) {
      showToast(`初始化失败: ${err.message}`);
    }
  }

  window.addEventListener("DOMContentLoaded", init);
})();
