/* Cineview Mobile & Cross-Platform Cinema Viewfinder Engine */
(function () {
  "use strict";

  const CATALOG = window.CINEVIEW_CATALOG || { sensors: [], lenses: [], luts: [] };
  const STORAGE_KEY_LENSES = "cineview_custom_lenses_v1";
  const STORAGE_KEY_UI_SCALE = "cineview_ui_scale_v1";
  const STORAGE_KEY_SHOT_NAME = "cineview_shot_name_v1";
  const STORAGE_KEY_SCENE_NOTE = "cineview_scene_note_v1";

  const ASPECT_PRESETS = [
    { value: 2.39, short: "2.39:1", label: "2.39:1 Scope" },
    { value: 2.35, short: "2.35:1", label: "2.35:1 Anamorphic" },
    { value: 2.0, short: "2.00:1", label: "2.00:1 Univisium" },
    { value: 1.85, short: "1.85:1", label: "1.85:1 DCI Flat" },
    { value: 16 / 9, short: "16:9", label: "16:9 HD/UHD" },
    { value: 1.66, short: "1.66:1", label: "1.66:1 Euro Wide" },
    { value: 1.5, short: "3:2", label: "3:2 Full Frame" },
    { value: 4 / 3, short: "4:3", label: "4:3 Academy" },
    { value: 1.0, short: "1:1", label: "1:1 Square" },
    { value: 9 / 16, short: "9:16", label: "9:16 Vertical" },
  ];

  const GRID_PRESETS = [
    { id: "thirds", label: "Rule of Thirds", desc: "Classic 3×3 cinema framing grid" },
    { id: "crosshair", label: "Center Crosshair", desc: "Precision optical center reticle" },
    { id: "golden", label: "Golden Ratio (Phi)", desc: "0.382 / 0.618 phi composition lines" },
    { id: "diagonals", label: "Diagonals", desc: "Corner-to-corner dynamic balance" },
    { id: "safe", label: "Action & Title Safe", desc: "90% Action & 80% Title safe boxes" },
    { id: "none", label: "Off (Clean Frame)", desc: "No interior gridlines" },
  ];

  const MASK_PRESETS = [
    { value: 0, label: "0% Lines Only", desc: "Unmasked frame border only" },
    { value: 0.35, label: "35% Light Dim", desc: "Subtle surround context visibility" },
    { value: 0.68, label: "68% Cinema Dim", desc: "Balanced director surround view" },
    { value: 0.88, label: "88% Dark Mask", desc: "High-contrast outdoor glare reduction" },
    { value: 1.0, label: "100% Hard Crop", desc: "Solid black matte outside frame" },
  ];

  function escapeHtml(str) {
    return String(str ?? "")
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;")
      .replace(/'/g, "&#39;");
  }

  // --- Cube LUT Parser & Evaluator ---
  function createIdentityLut(n = 2) {
    const data = new Float32Array(n * n * n * 3);
    const denom = Math.max(1, n - 1);
    let p = 0;
    for (let b = 0; b < n; b++) {
      for (let g = 0; g < n; g++) {
        for (let r = 0; r < n; r++) {
          data[p++] = r / denom;
          data[p++] = g / denom;
          data[p++] = b / denom;
        }
      }
    }
    return {
      valid: true,
      title: "None (Rec.709 Bypass)",
      size: n,
      domainMin: [0, 0, 0],
      domainMax: [1, 1, 1],
      data,
    };
  }

  const MAX_LUT_3D_SIZE = 129;
  const MAX_LUT_1D_SIZE = 65536;
  const MAX_LUT_FILE_BYTES = 64 * 1024 * 1024;
  const MAX_LUT_TRIPLETS = MAX_LUT_3D_SIZE * MAX_LUT_3D_SIZE * MAX_LUT_3D_SIZE * 3;

  function isValidLutDomain(dmin, dmax) {
    for (let c = 0; c < 3; c++) {
      if (!Number.isFinite(dmin[c]) || !Number.isFinite(dmax[c])) return false;
      const span = dmax[c] - dmin[c];
      if (!Number.isFinite(span) || span <= 1e-6) return false;
    }
    return true;
  }

  function parseCubeLut(text, fallbackTitle) {
    if (typeof text !== "string" || text.length > MAX_LUT_FILE_BYTES) return null;
    let title = String(fallbackTitle || "Custom LUT").slice(0, 256);
    let size3d = 0;
    let size1d = 0;
    let saw3d = false;
    let saw1d = false;
    let domainMin = [0, 0, 0];
    let domainMax = [1, 1, 1];
    const values = [];

    const lines = text.split(/\r?\n/);
    for (let raw of lines) {
      const hash = raw.indexOf("#");
      if (hash !== -1) raw = raw.slice(0, hash);
      const line = raw.trim();
      if (!line) continue;

      if (line.startsWith("TITLE")) {
        let t = line.slice(5).trim();
        if (t.startsWith('"') && t.endsWith('"') && t.length >= 2) {
          t = t.slice(1, -1);
        }
        if (t) title = t.slice(0, 256);
        continue;
      }
      if (line.startsWith("LUT_3D_SIZE")) {
        size3d = parseInt(line.slice(11).trim(), 10) || 0;
        if (size3d < 2 || size3d > MAX_LUT_3D_SIZE) return null;
        saw3d = true;
        continue;
      }
      if (line.startsWith("LUT_1D_SIZE")) {
        size1d = parseInt(line.slice(11).trim(), 10) || 0;
        if (size1d < 2 || size1d > MAX_LUT_1D_SIZE) return null;
        saw1d = true;
        continue;
      }
      if (line.startsWith("DOMAIN_MIN")) {
        const p = line.slice(10).trim().split(/\s+/).map(Number);
        if (p.length < 3 || !p.slice(0, 3).every(Number.isFinite)) return null;
        domainMin = [p[0], p[1], p[2]];
        continue;
      }
      if (line.startsWith("DOMAIN_MAX")) {
        const p = line.slice(10).trim().split(/\s+/).map(Number);
        if (p.length < 3 || !p.slice(0, 3).every(Number.isFinite)) return null;
        domainMax = [p[0], p[1], p[2]];
        continue;
      }
      if (line.startsWith("LUT_")) continue;

      const parts = line.split(/\s+/);
      if (parts.length >= 3) {
        const r = parseFloat(parts[0]);
        const g = parseFloat(parts[1]);
        const b = parseFloat(parts[2]);
        if (Number.isFinite(r) && Number.isFinite(g) && Number.isFinite(b)) {
          if (values.length + 3 > MAX_LUT_TRIPLETS) return null;
          values.push(r, g, b);
        }
      }
    }

    if ((saw3d && saw1d) || !isValidLutDomain(domainMin, domainMax)) {
      return null;
    }

    if (size3d >= 2 && size3d <= MAX_LUT_3D_SIZE && values.length >= size3d * size3d * size3d * 3) {
      return {
        valid: true,
        title,
        size: size3d,
        domainMin,
        domainMax,
        data: new Float32Array(values.slice(0, size3d * size3d * size3d * 3)),
      };
    }

    if (size1d >= 2 && size1d <= MAX_LUT_1D_SIZE && values.length >= size1d * 3) {
      const N = 33;
      const data = new Float32Array(N * N * N * 3);
      const eval1d = (x, ch) => {
        const u = Math.min(1, Math.max(0, x)) * (size1d - 1);
        const i0 = Math.floor(u);
        const i1 = Math.min(i0 + 1, size1d - 1);
        const t = u - i0;
        return values[i0 * 3 + ch] * (1 - t) + values[i1 * 3 + ch] * t;
      };
      let ptr = 0;
      for (let b = 0; b < N; b++) {
        const fb = eval1d(b / (N - 1), 2);
        for (let g = 0; g < N; g++) {
          const fg = eval1d(g / (N - 1), 1);
          for (let r = 0; r < N; r++) {
            data[ptr++] = eval1d(r / (N - 1), 0);
            data[ptr++] = fg;
            data[ptr++] = fb;
          }
        }
      }
      return { valid: true, title, size: N, domainMin, domainMax, data };
    }

    return null;
  }

  function lutToRgba8(lut) {
    const n = lut.size;
    const count = n * n * n;
    const out = new Uint8Array(count * 4);
    for (let i = 0; i < count; i++) {
      out[i * 4 + 0] = Math.min(255, Math.max(0, Math.round(lut.data[i * 3 + 0] * 255)));
      out[i * 4 + 1] = Math.min(255, Math.max(0, Math.round(lut.data[i * 3 + 1] * 255)));
      out[i * 4 + 2] = Math.min(255, Math.max(0, Math.round(lut.data[i * 3 + 2] * 255)));
      out[i * 4 + 3] = 255;
    }
    return out;
  }

  function sampleLutCpu(lut, r, g, b, intensity) {
    if (!lut || !lut.valid || lut.size < 2 || intensity <= 0.001) return [r, g, b];
    const n = lut.size;
    const dmin = lut.domainMin;
    const dmax = lut.domainMax;
    const normCh = (v, ch) => {
      const span = dmax[ch] - dmin[ch];
      const raw = Number.isFinite(span) && span > 1e-6 ? (v - dmin[ch]) / span : v;
      return Number.isFinite(raw) ? Math.min(1, Math.max(0, raw)) : 0;
    };
    const nr = normCh(r, 0) * (n - 1);
    const ng = normCh(g, 1) * (n - 1);
    const nb = normCh(b, 2) * (n - 1);

    const r0 = Math.min(n - 1, Math.max(0, Math.floor(nr)));
    const g0 = Math.min(n - 1, Math.max(0, Math.floor(ng)));
    const b0 = Math.min(n - 1, Math.max(0, Math.floor(nb)));
    const r1 = Math.min(n - 1, Math.max(0, r0 + 1));
    const g1 = Math.min(n - 1, Math.max(0, g0 + 1));
    const b1 = Math.min(n - 1, Math.max(0, b0 + 1));
    const tr = nr - r0;
    const tg = ng - g0;
    const tb = nb - b0;

    const d = lut.data;
    const out = [r, g, b];
    for (let ch = 0; ch < 3; ch++) {
      const i000 = ((b0 * n * n) + (g0 * n) + r0) * 3 + ch;
      const i100 = ((b0 * n * n) + (g0 * n) + r1) * 3 + ch;
      const i010 = ((b0 * n * n) + (g1 * n) + r0) * 3 + ch;
      const i110 = ((b0 * n * n) + (g1 * n) + r1) * 3 + ch;
      const i001 = ((b1 * n * n) + (g0 * n) + r0) * 3 + ch;
      const i101 = ((b1 * n * n) + (g0 * n) + r1) * 3 + ch;
      const i011 = ((b1 * n * n) + (g1 * n) + r0) * 3 + ch;
      const i111 = ((b1 * n * n) + (g1 * n) + r1) * 3 + ch;

      const c00 = d[i000] + (d[i100] - d[i000]) * tr;
      const c10 = d[i010] + (d[i110] - d[i010]) * tr;
      const c01 = d[i001] + (d[i101] - d[i001]) * tr;
      const c11 = d[i011] + (d[i111] - d[i011]) * tr;
      const c0 = c00 + (c10 - c00) * tg;
      const c1 = c01 + (c11 - c01) * tg;
      const graded = Math.min(1, Math.max(0, c0 + (c1 - c0) * tb));
      const orig = ch === 0 ? r : (ch === 1 ? g : b);
      out[ch] = orig + (graded - orig) * intensity;
    }
    return out;
  }

  // --- Optics Math (Identical to C++ optics.hpp) ---
  function computeFraming(cfg, camAspect) {
    const squeeze = Math.max(1.0, Number(cfg.lens.squeeze) || 1.0);
    const focal = Math.max(1.0, Number(cfg.lens.focal_length_mm) || 35.0);
    const devF35 = Math.max(8.0, Number(cfg.deviceFocal35mm) || 24.0);
    const camAr = camAspect > 0.1 ? camAspect : 16 / 9;

    const effW = Math.max(1.0, Number(cfg.sensor.width_mm)) * squeeze;
    const effH = Math.max(1.0, Number(cfg.sensor.height_mm));
    const gateAr = effW / effH;
    const targetAr = cfg.aspectRatio > 0.05 ? cfg.aspectRatio : gateAr;

    let inscW = effW;
    let inscH = effH;
    if (targetAr >= gateAr) {
      inscW = effW;
      inscH = effW / targetAr;
    } else {
      inscH = effH;
      inscW = effH * targetAr;
    }

    let activeW, activeH, guideRelW, guideRelH;
    if (cfg.openGate) {
      activeW = effW;
      activeH = effH;
      guideRelW = inscW / activeW;
      guideRelH = inscH / activeH;
    } else {
      activeW = inscW;
      activeH = inscH;
      guideRelW = 1.0;
      guideRelH = 1.0;
    }

    const activeAspect = activeW / activeH;
    const tanTargetH = activeW / (2.0 * focal);
    const tanTargetV = activeH / (2.0 * focal);
    const hfovDeg = (2.0 * Math.atan(tanTargetH) * 180.0) / Math.PI;
    const vfovDeg = (2.0 * Math.atan(tanTargetV) * 180.0) / Math.PI;
    const equiv35mm = 36.0 * (focal / activeW);

    const tanDevH = 36.0 / (2.0 * devF35);
    const cropK = tanTargetH / tanDevH;
    const normW = cropK;
    const normH = normW * (camAr / activeAspect);
    const isVirtualWide = normW > 1.0001 || normH > 1.0001;

    return {
      effW,
      effH,
      activeW,
      activeH,
      activeAspect,
      hfovDeg,
      vfovDeg,
      equiv35mm,
      cropK,
      normW,
      normH,
      isVirtualWide,
      guideRelW,
      guideRelH,
    };
  }

  // --- App State ---
  const state = {
    sensors: [...CATALOG.sensors],
    lenses: [...CATALOG.lenses],
    luts: [{ id: "none", name: "None (Rec.709 Bypass)", lut: createIdentityLut(2) }],
    selectedSensorIdx: 0,
    selectedLensIdx: 2,
    selectedLutIdx: 1,
    selectedAspectIdx: 0,
    lutIntensity: 1.0,
    bakeLut: true,
    showLutSliderOverlay: false,
    openGate: false,
    aspectRatio: ASPECT_PRESETS[0].value,
    aspectLabel: ASPECT_PRESETS[0].label,
    aspectShort: ASPECT_PRESETS[0].short,
    gridMode: "thirds",
    surroundContext: true,
    maskOpacity: 0.68,
    deviceFocal35mm: 24.0,
    deviceModelName: detectBrowserDeviceName(),
    nativeCameras: [],
    cameras: [],
    activeCameraIdx: 0,
    useSimulator: true,
    activeStream: null,
    shots: [],
    lutDirty: true,
    uiScale: 1.0,
    shotName: "SC01_SH01_HERO",
    sceneNote: "EXT. LOCATION - DAY",
    exposure: {
      tStop: "T2.8",
      shutter: "180° (1/48s)",
      iso: 800,
      wb: 5600,
    },
    activePanel: null,
    lensSeriesFilter: "",
    lastFraming: null,
  };

  function detectBrowserDeviceName() {
    if (window.CineviewNative && typeof window.CineviewNative.getDeviceName === "function") {
      try {
        const n = window.CineviewNative.getDeviceName();
        if (n) return n;
      } catch (_) {}
    }
    const ua = navigator.userAgent || "";
    if (/iPhone/i.test(ua)) return "Apple iPhone";
    if (/iPad/i.test(ua)) return "Apple iPad";
    const androidMatch = ua.match(/Android\s[\d.]+;\s*([^;)]+)/i);
    if (androidMatch && androidMatch[1]) return androidMatch[1].trim();
    return navigator.platform || "Cineview Mobile Device";
  }

  function applySafeInsets(top, right, bottom, left) {
    const root = document.documentElement.style;
    root.setProperty("--native-safe-top", `${Math.max(0, Number(top) || 0)}px`);
    root.setProperty("--native-safe-right", `${Math.max(0, Number(right) || 0)}px`);
    root.setProperty("--native-safe-bottom", `${Math.max(0, Number(bottom) || 0)}px`);
    root.setProperty("--native-safe-left", `${Math.max(0, Number(left) || 0)}px`);
  }

  window.CineviewApplySafeInsets = applySafeInsets;

  function syncNativeSafeInsets() {
    if (window.CineviewNative && typeof window.CineviewNative.getSafeInsetsJson === "function") {
      try {
        const parsed = JSON.parse(window.CineviewNative.getSafeInsetsJson());
        if (parsed) {
          applySafeInsets(parsed.top, parsed.right, parsed.bottom, parsed.left);
        }
      } catch (_) {}
    }
  }

  function loadPersistedPrefs() {
    try {
      const rawLenses = localStorage.getItem(STORAGE_KEY_LENSES);
      if (rawLenses) {
        const parsed = JSON.parse(rawLenses);
        if (Array.isArray(parsed)) {
          for (const l of parsed) {
            if (l && l.name && l.focal_length_mm) {
              state.lenses.push({ ...l, custom: true });
            }
          }
        }
      }
      const savedScale = parseFloat(localStorage.getItem(STORAGE_KEY_UI_SCALE) || "1.0");
      if (savedScale >= 0.9 && savedScale <= 1.4) {
        state.uiScale = savedScale;
        document.documentElement.style.setProperty("--ui-scale", String(savedScale));
      }
      const savedShot = localStorage.getItem(STORAGE_KEY_SHOT_NAME);
      if (savedShot && savedShot.trim()) state.shotName = savedShot.trim();
      const savedScene = localStorage.getItem(STORAGE_KEY_SCENE_NOTE);
      if (savedScene && savedScene.trim()) state.sceneNote = savedScene.trim();
    } catch (_) {}
  }

  function saveCustomLenses() {
    try {
      const customs = state.lenses.filter((l) => l.custom);
      localStorage.setItem(STORAGE_KEY_LENSES, JSON.stringify(customs));
    } catch (_) {}
  }

  function applyUiScale(val) {
    const scaleVal = Math.min(1.35, Math.max(0.95, parseFloat(val) || 1.0));
    state.uiScale = scaleVal;
    document.documentElement.style.setProperty("--ui-scale", String(scaleVal));
    try {
      localStorage.setItem(STORAGE_KEY_UI_SCALE, String(scaleVal));
    } catch (_) {}
  }

  function initBuiltInLuts() {
    for (const item of CATALOG.luts || []) {
      const parsed = parseCubeLut(item.cube, item.name);
      if (parsed) {
        state.luts.push({ id: item.id, name: parsed.title, lut: parsed });
      }
    }
    if (state.luts.length <= 1) state.selectedLutIdx = 0;
  }

  // --- DOM Elements ---
  const el = {
    menuSensorBtn: document.getElementById("menuSensorBtn"),
    topFormatLine: document.getElementById("topFormatLine"),
    topSensorLine: document.getElementById("topSensorLine"),
    prevAspectBtn: document.getElementById("prevAspectBtn"),
    menuExposureBtn: document.getElementById("menuExposureBtn"),
    topOpticsLine: document.getElementById("topOpticsLine"),
    topExposureLine: document.getElementById("topExposureLine"),
    nextAspectBtn: document.getElementById("nextAspectBtn"),
    menuLensSeriesBtn: document.getElementById("menuLensSeriesBtn"),
    topSeriesLine: document.getElementById("topSeriesLine"),
    topLensSubLine: document.getElementById("topLensSubLine"),

    helpTelemetryBtn: document.getElementById("helpTelemetryBtn"),
    deviceSettingsBtn: document.getElementById("deviceSettingsBtn"),
    maskMenuBtn: document.getElementById("maskMenuBtn"),
    gridMenuBtn: document.getElementById("gridMenuBtn"),
    lutMenuBtn: document.getElementById("lutMenuBtn"),
    openGateQuickBtn: document.getElementById("openGateQuickBtn"),
    surroundQuickBtn: document.getElementById("surroundQuickBtn"),

    lutVerticalOverlay: document.getElementById("lutVerticalOverlay"),
    lutQuickPct: document.getElementById("lutQuickPct"),
    lutVerticalRange: document.getElementById("lutVerticalRange"),
    lutQuickTag: document.getElementById("lutQuickTag"),

    galleryBtn: document.getElementById("galleryBtn"),
    shotCount: document.getElementById("shotCount"),
    slateEditBtn: document.getElementById("slateEditBtn"),
    slateTitleDisp: document.getElementById("slateTitleDisp"),
    slateSubDisp: document.getElementById("slateSubDisp"),

    prevLensBtn: document.getElementById("prevLensBtn"),
    focalPickerBtn: document.getElementById("focalPickerBtn"),
    focalHeroNum: document.getElementById("focalHeroNum"),
    focalHeroUnit: document.getElementById("focalHeroUnit"),
    nextLensBtn: document.getElementById("nextLensBtn"),
    shutterBtn: document.getElementById("shutterBtn"),

    popdownBackdrop: document.getElementById("popdownBackdrop"),
    popdownSheet: document.getElementById("popdownSheet"),
    popdownTitle: document.getElementById("popdownTitle"),
    popdownBody: document.getElementById("popdownBody"),
    closePopdownBtn: document.getElementById("closePopdownBtn"),

    cubeFileInput: document.getElementById("cubeFileInput"),
    video: document.getElementById("cameraVideo"),
    glCanvas: document.getElementById("glCanvas"),
    hudCanvas: document.getElementById("hudCanvas"),
    toastBanner: document.getElementById("toastBanner"),

    lensModal: document.getElementById("lensModal"),
    closeLensModalX: document.getElementById("closeLensModalX"),
    custLensSeries: document.getElementById("custLensSeries"),
    custLensName: document.getElementById("custLensName"),
    custLensFocal: document.getElementById("custLensFocal"),
    custLensTStop: document.getElementById("custLensTStop"),
    custLensSqueeze: document.getElementById("custLensSqueeze"),
    cancelLensModal: document.getElementById("cancelLensModal"),
    saveLensModal: document.getElementById("saveLensModal"),

    galleryModal: document.getElementById("galleryModal"),
    closeGalleryModal: document.getElementById("closeGalleryModal"),
    galleryList: document.getElementById("galleryList"),
  };

  let toastTimer = null;
  function showToast(msg) {
    el.toastBanner.textContent = msg;
    el.toastBanner.classList.remove("hidden");
    if (toastTimer) clearTimeout(toastTimer);
    toastTimer = setTimeout(() => el.toastBanner.classList.add("hidden"), 3000);
  }

  // --- Formatting Helpers for Universal Bezel ---
  function getShortResolution(sensor) {
    const match = (sensor.name || "").match(/(\d+(?:\.\d+)?K)/i);
    if (match) return match[1].toUpperCase();
    const resMatch = (sensor.resolution || "").match(/^(\d+)x/);
    if (resMatch) {
      const px = parseInt(resMatch[1], 10);
      if (px >= 12000) return "12K";
      if (px >= 8000) return "8K";
      if (px >= 6000) return "6K";
      if (px >= 4000) return "4K";
      if (px >= 2000) return "2K";
    }
    return sensor.format || "CINE";
  }

  function getShortSensorName(sensor) {
    const mfg = sensor.manufacturer || "";
    let name = (sensor.name || "").replace(/\s+Open Gate.*$/i, "").replace(/\s+\d+(?:\.\d+)?K$/i, "").trim();
    if (mfg === "Blackmagic Design") return `BMD ${name}`;
    return mfg ? `${mfg} ${name}` : name;
  }

  function getActiveSeriesLenses() {
    const activeLens = state.lenses[state.selectedLensIdx] || state.lenses[0];
    const series = activeLens ? activeLens.series : "";
    const matching = [];
    state.lenses.forEach((l, idx) => {
      if (l.series === series) matching.push({ lens: l, idx });
    });
    return matching.length > 0 ? matching : state.lenses.map((lens, idx) => ({ lens, idx }));
  }

  function updateBezelUI(res) {
    const sensor = state.sensors[state.selectedSensorIdx] || state.sensors[0];
    const lens = state.lenses[state.selectedLensIdx] || state.lenses[0];
    const gateTag = state.openGate ? "OG" : (sensor.format || "Gate").replace(/Open Gate/i, "OG");

    el.topFormatLine.textContent = `${getShortResolution(sensor)} / ${gateTag} / ${state.aspectShort}`;
    el.topSensorLine.textContent = getShortSensorName(sensor);

    if (res) {
      state.lastFraming = res;
      const vwTag = res.isVirtualWide ? " • V-WIDE" : "";
      el.topOpticsLine.textContent = `HFOV ${res.hfovDeg.toFixed(1)}° • 35eq ${Math.round(res.equiv35mm)}mm${vwTag}`;
    }

    const shutterShort = String(state.exposure.shutter || "180°").split(" ")[0];
    el.topExposureLine.innerHTML =
      `<strong>${escapeHtml(state.exposure.tStop)}</strong> ${escapeHtml(shutterShort)} ` +
      `<strong>${escapeHtml(state.exposure.iso)}</strong>ISO <strong>${escapeHtml(state.exposure.wb)}</strong>K`;

    el.topSeriesLine.textContent = lens.series || lens.name;
    const sqText = lens.squeeze && lens.squeeze > 1.01 ? `${lens.squeeze}x Anamorphic` : "Spherical";
    el.topLensSubLine.textContent = `${lens.max_t_stop} • ${sqText}`;

    const focalDisp = Number.isInteger(lens.focal_length_mm)
      ? String(lens.focal_length_mm)
      : lens.focal_length_mm.toFixed(1);
    el.focalHeroNum.textContent = focalDisp;
    el.focalHeroUnit.textContent = lens.squeeze > 1.01 ? `mm ${lens.squeeze}x` : "mm";

    el.slateTitleDisp.textContent = state.shotName || "UNTITLED_SHOT";
    el.slateSubDisp.textContent = state.sceneNote || "NO SCENE NOTE";

    // Rail active states
    el.gridMenuBtn.classList.toggle("active-cyan", state.gridMode !== "none");
    el.lutMenuBtn.classList.toggle("active-amber", state.selectedLutIdx > 0 || state.showLutSliderOverlay);
    el.openGateQuickBtn.classList.toggle("active-cyan", state.openGate);
    el.surroundQuickBtn.classList.toggle("active-amber", state.surroundContext);
    el.maskMenuBtn.classList.toggle("active-amber", state.maskOpacity > 0.01);

    // Vertical LUT Overlay sync
    const pct = Math.round(state.lutIntensity * 100);
    el.lutQuickPct.textContent = `${pct}%`;
    el.lutVerticalRange.value = String(pct);
    const activeLut = state.luts[state.selectedLutIdx];
    el.lutQuickTag.textContent = state.selectedLutIdx > 0 && activeLut ? activeLut.name.slice(0, 6).toUpperCase() : "BYPASS";
    el.lutVerticalOverlay.classList.toggle("hidden", !state.showLutSliderOverlay);
  }

  // --- Simulator Offscreen Canvas ---
  const simCanvas = document.createElement("canvas");
  simCanvas.width = 1280;
  simCanvas.height = 720;
  const simCtx = simCanvas.getContext("2d");

  function drawSimulatorFrame(tSec) {
    const w = simCanvas.width;
    const h = simCanvas.height;
    const grad = simCtx.createLinearGradient(0, 0, w, h);
    grad.addColorStop(0, "#142136");
    grad.addColorStop(0.55, "#232934");
    grad.addColorStop(1, "#0d1118");
    simCtx.fillStyle = grad;
    simCtx.fillRect(0, 0, w, h);

    const keyGlow = simCtx.createRadialGradient(w * 0.42, h * 0.38, 10, w * 0.42, h * 0.38, w * 0.38);
    keyGlow.addColorStop(0, "rgba(245, 168, 92, 0.38)");
    keyGlow.addColorStop(1, "rgba(245, 168, 92, 0)");
    simCtx.fillStyle = keyGlow;
    simCtx.fillRect(0, 0, w, h);

    simCtx.fillStyle = "#10141c";
    simCtx.fillRect(0, h * 0.64, w, h * 0.36);

    simCtx.strokeStyle = "rgba(148, 163, 184, 0.16)";
    simCtx.lineWidth = 1.5;
    for (let i = -5; i <= 5; i++) {
      simCtx.beginPath();
      simCtx.moveTo(w * 0.5 + i * 35, h * 0.64);
      simCtx.lineTo(w * 0.5 + i * 190, h);
      simCtx.stroke();
    }

    const cx = w * (0.48 + 0.015 * Math.sin(tSec * 1.1));
    const cy = h * 0.41;
    simCtx.fillStyle = "#1c222d";
    simCtx.beginPath();
    simCtx.moveTo(cx - 110, h * 0.88);
    simCtx.lineTo(cx - 75, h * 0.52);
    simCtx.lineTo(cx + 75, h * 0.52);
    simCtx.lineTo(cx + 110, h * 0.88);
    simCtx.closePath();
    simCtx.fill();

    const skinGrad = simCtx.createRadialGradient(cx - 22, cy - 18, 8, cx, cy, 76);
    skinGrad.addColorStop(0, "#e2a687");
    skinGrad.addColorStop(0.65, "#a86d51");
    skinGrad.addColorStop(1, "#452b20");
    simCtx.fillStyle = skinGrad;
    simCtx.beginPath();
    simCtx.arc(cx, cy, 72, 0, Math.PI * 2);
    simCtx.fill();

    const patches = ["#c73833", "#d9ad33", "#3da856", "#2e94c2", "#474cb8", "#e2e8f0"];
    for (let i = 0; i < patches.length; i++) {
      simCtx.fillStyle = patches[i];
      simCtx.fillRect(72 + i * 44, h - 86, 38, 32);
    }
  }

  // --- WebGL2 Renderer ---
  let gl = null;
  let glProg = null;
  let glVidTex = null;
  let glLutTex = null;
  let glVao = null;

  function initWebGL() {
    gl = el.glCanvas.getContext("webgl2", { preserveDrawingBuffer: true });
    if (!gl) return false;

    const vsSrc = `#version 300 es
      layout(location=0) in vec2 aPos;
      layout(location=1) in vec2 aTex;
      out vec2 vTex;
      void main() {
        vTex = aTex;
        gl_Position = vec4(aPos, 0.0, 1.0);
      }`;

    const fsSrc = `#version 300 es
      precision highp float;
      precision highp sampler3D;
      in vec2 vTex;
      out vec4 FragColor;
      uniform sampler2D uVideo;
      uniform sampler3D uLut;
      uniform int uUseLut;
      uniform float uLutInt;
      uniform float uLutSize;
      uniform vec2 uScale;
      uniform int uSurround;
      uniform float uAspectFix;

      void main() {
        vec2 c = vTex - vec2(0.5);
        vec2 uv;
        if (uSurround == 1) {
          vec2 fit = c;
          if (uAspectFix > 1.0) fit.x *= uAspectFix;
          else fit.y /= max(0.01, uAspectFix);
          float ws = max(1.0, max(uScale.x, uScale.y));
          uv = fit * ws + vec2(0.5);
        } else {
          uv = c * uScale + vec2(0.5);
        }
        if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
          FragColor = vec4(0.02, 0.025, 0.035, 1.0);
          return;
        }
        vec3 col = texture(uVideo, uv).rgb;
        if (uUseLut == 1 && uLutInt > 0.001) {
          float n = max(2.0, uLutSize);
          vec3 coord = (col * (n - 1.0) + 0.5) / n;
          vec3 graded = texture(uLut, coord).rgb;
          col = mix(col, graded, clamp(uLutInt, 0.0, 1.0));
        }
        FragColor = vec4(col, 1.0);
      }`;

    const compile = (type, src) => {
      const s = gl.createShader(type);
      gl.shaderSource(s, src);
      gl.compileShader(s);
      if (!gl.getShaderParameter(s, gl.COMPILE_STATUS)) {
        console.warn(gl.getShaderInfoLog(s));
        return null;
      }
      return s;
    };

    const vs = compile(gl.VERTEX_SHADER, vsSrc);
    const fs = compile(gl.FRAGMENT_SHADER, fsSrc);
    if (!vs || !fs) {
      gl = null;
      return false;
    }

    glProg = gl.createProgram();
    gl.attachShader(glProg, vs);
    gl.attachShader(glProg, fs);
    gl.linkProgram(glProg);

    glVao = gl.createVertexArray();
    gl.bindVertexArray(glVao);
    const vbo = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, vbo);
    gl.bufferData(
      gl.ARRAY_BUFFER,
      new Float32Array([
        -1, -1, 0, 1,
         1, -1, 1, 1,
         1,  1, 1, 0,
        -1, -1, 0, 1,
         1,  1, 1, 0,
        -1,  1, 0, 0,
      ]),
      gl.STATIC_DRAW
    );
    gl.enableVertexAttribArray(0);
    gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 16, 0);
    gl.enableVertexAttribArray(1);
    gl.vertexAttribPointer(1, 2, gl.FLOAT, false, 16, 8);

    glVidTex = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, glVidTex);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);

    glLutTex = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_3D, glLutTex);
    gl.texParameteri(gl.TEXTURE_3D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_3D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_3D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_3D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_3D, gl.TEXTURE_WRAP_R, gl.CLAMP_TO_EDGE);

    return true;
  }

  function currentConfig() {
    return {
      sensor: state.sensors[state.selectedSensorIdx] || state.sensors[0],
      lens: state.lenses[state.selectedLensIdx] || state.lenses[0],
      openGate: state.openGate,
      aspectRatio: state.aspectRatio,
      aspectLabel: state.aspectLabel,
      deviceFocal35mm: state.deviceFocal35mm,
      surroundContext: state.surroundContext,
      maskOpacity: state.maskOpacity,
      gridMode: state.gridMode,
    };
  }

  function getSourceDimensions() {
    if (!state.useSimulator && el.video.videoWidth > 0 && el.video.videoHeight > 0) {
      return { w: el.video.videoWidth, h: el.video.videoHeight, elem: el.video };
    }
    return { w: simCanvas.width, h: simCanvas.height, elem: simCanvas };
  }

  function renderLoop(ts) {
    const tSec = (ts || 0) * 0.001;
    if (state.useSimulator || el.video.readyState < 2) {
      drawSimulatorFrame(tSec);
    }

    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    const cw = Math.max(1, Math.floor(el.glCanvas.clientWidth * dpr));
    const ch = Math.max(1, Math.floor(el.glCanvas.clientHeight * dpr));
    if (el.glCanvas.width !== cw || el.glCanvas.height !== ch) {
      el.glCanvas.width = cw;
      el.glCanvas.height = ch;
      el.hudCanvas.width = cw;
      el.hudCanvas.height = ch;
    }

    const src = getSourceDimensions();
    const camAr = src.w / src.h;
    const viewAr = cw / ch;
    const cfg = currentConfig();
    const res = computeFraming(cfg, camAr);

    const activeLutObj = state.luts[state.selectedLutIdx] ? state.luts[state.selectedLutIdx].lut : null;

    if (gl && glProg) {
      gl.viewport(0, 0, cw, ch);
      gl.clearColor(0.02, 0.025, 0.035, 1.0);
      gl.clear(gl.COLOR_BUFFER_BIT);

      gl.activeTexture(gl.TEXTURE0);
      gl.bindTexture(gl.TEXTURE_2D, glVidTex);
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, src.elem);

      if (state.lutDirty && activeLutObj && activeLutObj.valid) {
        const vol = lutToRgba8(activeLutObj);
        gl.activeTexture(gl.TEXTURE1);
        gl.bindTexture(gl.TEXTURE_3D, glLutTex);
        gl.texImage3D(
          gl.TEXTURE_3D,
          0,
          gl.RGBA8,
          activeLutObj.size,
          activeLutObj.size,
          activeLutObj.size,
          0,
          gl.RGBA,
          gl.UNSIGNED_BYTE,
          vol
        );
        state.lutDirty = false;
      }

      let sx = res.normW;
      let sy = res.normH;
      const surround = cfg.surroundContext && !res.isVirtualWide ? 1 : 0;
      if (surround === 0) {
        if (viewAr > res.activeAspect) sx *= viewAr / res.activeAspect;
        else sy *= res.activeAspect / viewAr;
      }

      gl.useProgram(glProg);
      gl.uniform1i(gl.getUniformLocation(glProg, "uVideo"), 0);
      gl.uniform1i(gl.getUniformLocation(glProg, "uLut"), 1);
      gl.uniform1i(gl.getUniformLocation(glProg, "uUseLut"), state.selectedLutIdx > 0 ? 1 : 0);
      gl.uniform1f(gl.getUniformLocation(glProg, "uLutInt"), state.lutIntensity);
      gl.uniform1f(gl.getUniformLocation(glProg, "uLutSize"), activeLutObj ? activeLutObj.size : 2);
      gl.uniform2f(gl.getUniformLocation(glProg, "uScale"), sx, sy);
      gl.uniform1i(gl.getUniformLocation(glProg, "uSurround"), surround);
      gl.uniform1f(gl.getUniformLocation(glProg, "uAspectFix"), viewAr / camAr);

      gl.bindVertexArray(glVao);
      gl.drawArrays(gl.TRIANGLES, 0, 6);
    }

    drawHud(cw, ch, camAr, cfg, res, dpr);
    updateBezelUI(res);
    requestAnimationFrame(renderLoop);
  }

  function drawHud(w, h, camAr, cfg, res, dpr = 1) {
    const ctx = el.hudCanvas.getContext("2d");
    ctx.clearRect(0, 0, w, h);
    const viewAr = w / h;

    let fx, fy, fw, fh;
    if (cfg.surroundContext && !res.isVirtualWide) {
      let vidW = w;
      let vidH = h;
      if (viewAr > camAr) vidW = h * camAr;
      else vidH = w / camAr;
      fw = vidW * res.normW;
      fh = vidH * res.normH;
      fx = (w - fw) * 0.5;
      fy = (h - fh) * 0.5;
    } else {
      if (viewAr > res.activeAspect) {
        fh = h * 0.94;
        fw = fh * res.activeAspect;
      } else {
        fw = w * 0.94;
        fh = fw / res.activeAspect;
      }
      fx = (w - fw) * 0.5;
      fy = (h - fh) * 0.5;
    }

    if (cfg.maskOpacity > 0.01) {
      ctx.save();
      ctx.fillStyle = `rgba(5, 7, 11, ${cfg.maskOpacity})`;
      ctx.beginPath();
      ctx.rect(0, 0, w, h);
      ctx.rect(fx, fy, fw, fh);
      ctx.fill("evenodd");
      ctx.restore();
    }

    ctx.strokeStyle = "rgba(248, 250, 252, 0.88)";
    ctx.lineWidth = 2 * dpr;
    ctx.strokeRect(fx, fy, fw, fh);

    const tick = Math.min(28 * dpr, Math.min(fw, fh) * 0.12);
    ctx.strokeStyle = "#f59e0b";
    ctx.lineWidth = 3 * dpr;
    ctx.beginPath();
    ctx.moveTo(fx, fy + tick); ctx.lineTo(fx, fy); ctx.lineTo(fx + tick, fy);
    ctx.moveTo(fx + fw - tick, fy); ctx.lineTo(fx + fw, fy); ctx.lineTo(fx + fw, fy + tick);
    ctx.moveTo(fx, fy + fh - tick); ctx.lineTo(fx, fy + fh); ctx.lineTo(fx + tick, fy + fh);
    ctx.moveTo(fx + fw - tick, fy + fh); ctx.lineTo(fx + fw, fy + fh); ctx.lineTo(fx + fw, fy + fh - tick);
    ctx.stroke();

    if (cfg.openGate && (res.guideRelW < 0.995 || res.guideRelH < 0.995)) {
      const gw = fw * res.guideRelW;
      const gh = fh * res.guideRelH;
      const gx = fx + (fw - gw) * 0.5;
      const gy = fy + (fh - gh) * 0.5;
      ctx.save();
      ctx.setLineDash([8 * dpr, 6 * dpr]);
      ctx.strokeStyle = "rgba(56, 189, 248, 0.9)";
      ctx.lineWidth = 2 * dpr;
      ctx.strokeRect(gx, gy, gw, gh);
      ctx.restore();
    }

    ctx.save();
    ctx.strokeStyle = "rgba(255, 255, 255, 0.34)";
    ctx.lineWidth = 1.2 * dpr;
    if (cfg.gridMode === "thirds") {
      ctx.beginPath();
      for (let i = 1; i <= 2; i++) {
        ctx.moveTo(fx + (fw * i) / 3, fy); ctx.lineTo(fx + (fw * i) / 3, fy + fh);
        ctx.moveTo(fx, fy + (fh * i) / 3); ctx.lineTo(fx + fw, fy + (fh * i) / 3);
      }
      ctx.stroke();
    } else if (cfg.gridMode === "crosshair") {
      const cx = fx + fw * 0.5;
      const cy = fy + fh * 0.5;
      ctx.beginPath();
      ctx.moveTo(cx - 22 * dpr, cy); ctx.lineTo(cx + 22 * dpr, cy);
      ctx.moveTo(cx, cy - 22 * dpr); ctx.lineTo(cx, cy + 22 * dpr);
      ctx.stroke();
    } else if (cfg.gridMode === "golden") {
      const p1 = 0.381966;
      const p2 = 0.618034;
      ctx.beginPath();
      ctx.moveTo(fx + fw * p1, fy); ctx.lineTo(fx + fw * p1, fy + fh);
      ctx.moveTo(fx + fw * p2, fy); ctx.lineTo(fx + fw * p2, fy + fh);
      ctx.moveTo(fx, fy + fh * p1); ctx.lineTo(fx + fw, fy + fh * p1);
      ctx.moveTo(fx, fy + fh * p2); ctx.lineTo(fx + fw, fy + fh * p2);
      ctx.stroke();
    } else if (cfg.gridMode === "diagonals") {
      ctx.beginPath();
      ctx.moveTo(fx, fy); ctx.lineTo(fx + fw, fy + fh);
      ctx.moveTo(fx + fw, fy); ctx.lineTo(fx, fy + fh);
      ctx.stroke();
    } else if (cfg.gridMode === "safe") {
      ctx.setLineDash([6 * dpr, 5 * dpr]);
      ctx.strokeRect(fx + fw * 0.05, fy + fh * 0.05, fw * 0.9, fh * 0.9);
      ctx.strokeRect(fx + fw * 0.1, fy + fh * 0.1, fw * 0.8, fh * 0.8);
    }
    ctx.restore();

    if (res.isVirtualWide) {
      const vwLabel = "VIRTUAL WIDE";
      ctx.save();
      ctx.font = `bold ${Math.round(11 * dpr)}px sans-serif`;
      const tw = ctx.measureText(vwLabel).width;
      const bx = fx + 10 * dpr;
      const by = fy + 10 * dpr;
      ctx.fillStyle = "rgba(9, 11, 15, 0.78)";
      ctx.fillRect(bx, by, tw + 16 * dpr, 22 * dpr);
      ctx.fillStyle = "#38bdf8";
      ctx.fillText(vwLabel, bx + 8 * dpr, by + 15 * dpr);
      ctx.restore();
    }
  }

  function captureReferenceStill() {
    const src = getSourceDimensions();
    const camAr = src.w / src.h;
    const cfg = currentConfig();
    const res = computeFraming(cfg, camAr);

    const longEdge = 1920;
    const ar = Math.max(0.25, res.activeAspect);
    const outW = ar >= 1 ? longEdge : Math.round(longEdge * ar);
    const outH = ar >= 1 ? Math.round(longEdge / ar) : longEdge;
    const footerH = Math.max(156, Math.round(outH * 0.18));
    const totalH = outH + footerH;

    const frameCvs = document.createElement("canvas");
    frameCvs.width = outW;
    frameCvs.height = outH;
    const fctx = frameCvs.getContext("2d", { willReadFrequently: true });
    fctx.fillStyle = "#0b0d12";
    fctx.fillRect(0, 0, outW, outH);

    const cropW = src.w * res.normW;
    const cropH = src.h * res.normH;
    const cropX = (src.w - cropW) * 0.5;
    const cropY = (src.h - cropH) * 0.5;

    if (res.normW <= 1.0 && res.normH <= 1.0) {
      fctx.drawImage(src.elem, cropX, cropY, cropW, cropH, 0, 0, outW, outH);
    } else {
      const dstW = outW / res.normW;
      const dstH = outH / res.normH;
      fctx.drawImage(src.elem, 0, 0, src.w, src.h, (outW - dstW) * 0.5, (outH - dstH) * 0.5, dstW, dstH);
    }

    const activeLutEntry = state.luts[state.selectedLutIdx];
    const applyLut = state.bakeLut && state.selectedLutIdx > 0 && activeLutEntry && activeLutEntry.lut.valid;
    if (applyLut && state.lutIntensity > 0.001) {
      const imgData = fctx.getImageData(0, 0, outW, outH);
      const px = imgData.data;
      const lut = activeLutEntry.lut;
      const inten = state.lutIntensity;
      for (let i = 0; i < px.length; i += 4) {
        const [r, g, b] = sampleLutCpu(lut, px[i] / 255, px[i + 1] / 255, px[i + 2] / 255, inten);
        px[i] = Math.min(255, Math.max(0, Math.round(r * 255)));
        px[i + 1] = Math.min(255, Math.max(0, Math.round(g * 255)));
        px[i + 2] = Math.min(255, Math.max(0, Math.round(b * 255)));
      }
      fctx.putImageData(imgData, 0, 0);
    }

    const finalCvs = document.createElement("canvas");
    finalCvs.width = outW;
    finalCvs.height = totalH;
    const ctx = finalCvs.getContext("2d");
    ctx.drawImage(frameCvs, 0, 0);

    if (cfg.openGate && (res.guideRelW < 0.995 || res.guideRelH < 0.995)) {
      const gw = outW * res.guideRelW;
      const gh = outH * res.guideRelH;
      ctx.strokeStyle = "rgba(245, 158, 11, 0.7)";
      ctx.lineWidth = 2;
      ctx.strokeRect((outW - gw) * 0.5, (outH - gh) * 0.5, gw, gh);
    }

    ctx.fillStyle = "#0b0d10";
    ctx.fillRect(0, outH, outW, footerH);
    ctx.fillStyle = "#f59e0b";
    ctx.fillRect(0, outH, outW, 3);

    const shotName = (state.shotName || "UNTITLED_SHOT").trim();
    const sceneNote = (state.sceneNote || "").trim();
    const nowStr = new Date().toISOString().replace("T", " ").slice(0, 19);
    const lutDisp = applyLut
      ? `${activeLutEntry.name} (${Math.round(state.lutIntensity * 100)}%)`
      : "Rec.709 (LUT Bypassed)";
    const gateDisp = cfg.openGate ? `OPEN GATE (${cfg.aspectLabel} Guide)` : cfg.aspectLabel;
    const activeCamLabel =
      (state.cameras[state.activeCameraIdx] && state.cameras[state.activeCameraIdx].label) || "Built-in Camera";

    const padX = 28;
    const colW = (outW - padX * 2) / 3;
    const yTop = outH + 28;
    const yMid = outH + 92;

    const drawField = (x, y, tag, tagColor, line1, line2, big = false) => {
      ctx.fillStyle = tagColor;
      ctx.font = "bold 12px sans-serif";
      ctx.fillText(tag, x, y);

      ctx.fillStyle = "#f8fafc";
      ctx.font = big ? "bold 24px sans-serif" : "bold 16px sans-serif";
      ctx.fillText(line1, x, y + (big ? 28 : 21), colW - 22);

      if (line2) {
        ctx.fillStyle = "#94a3b8";
        ctx.font = "14px sans-serif";
        ctx.fillText(line2, x, y + (big ? 48 : 41), colW - 22);
      }
    };

    drawField(padX, yTop, "SHOT NAME", "#f59e0b", shotName, sceneNote || null, true);
    drawField(padX, yMid + 8, "LUT & TIMESTAMP", "#94a3b8", lutDisp, nowStr, false);

    const lensDetail = `${cfg.lens.focal_length_mm}mm ${cfg.lens.max_t_stop} • ${cfg.lens.squeeze}x (35eq ${Math.round(res.equiv35mm)}mm, HFOV ${res.hfovDeg.toFixed(1)}°)`;
    const sensorDetail = `${cfg.sensor.width_mm}×${cfg.sensor.height_mm}mm • ${gateDisp}`;
    drawField(padX + colW, yTop, "LENS PROFILE", "#38bdf8", cfg.lens.name, lensDetail, false);
    drawField(padX + colW, yMid + 8, "CAMERA SENSOR & GATE", "#38bdf8", `${cfg.sensor.manufacturer} ${cfg.sensor.name}`, sensorDetail, false);

    const expStr = `${state.exposure.tStop} • ${state.exposure.shutter} • ISO ${state.exposure.iso} • ${state.exposure.wb}K`;
    drawField(padX + colW * 2, yTop, "EXPOSURE", "#34d399", expStr, null, false);
    drawField(padX + colW * 2, yMid + 8, "DEVICE TAKEN ON", "#94a3b8", state.deviceModelName, activeCamLabel, false);

    const dataUrl = finalCvs.toDataURL("image/png");
    const safeSlug = shotName.replace(/[^a-zA-Z0-9_-]+/g, "_") || "SHOT";
    const filename = `Cineview_${safeSlug}_${Date.now()}.png`;

    state.shots.unshift({ filename, shotName, sceneNote, dataUrl, timestamp: nowStr });
    el.shotCount.textContent = String(state.shots.length);

    saveShotPng(dataUrl, filename);
  }

  function saveShotPng(dataUrl, filename) {
    if (window.CineviewNative && typeof window.CineviewNative.savePhoto === "function") {
      try {
        const res = window.CineviewNative.savePhoto(dataUrl, filename);
        if (res && typeof res.then === "function") {
          res.then((msg) => {
            showToast(typeof msg === "string" && msg ? msg : `Saved Shot: ${filename}`);
          }).catch(() => {
            triggerBrowserDownload(dataUrl, filename);
          });
          return;
        }
        if (res !== false) {
          showToast(`Saved to Photos: ${filename}`);
          return;
        }
      } catch (e) {
        console.warn("Native save fallback:", e);
      }
    }
    if (window.webkit?.messageHandlers?.cineview) {
      try {
        window.webkit.messageHandlers.cineview.postMessage({
          action: "savePhoto",
          dataUrl,
          filename,
        });
        showToast(`Saved to iPhone Photos: ${filename}`);
        return;
      } catch (_) {}
    }
    triggerBrowserDownload(dataUrl, filename);
  }

  function triggerBrowserDownload(dataUrl, filename) {
    const a = document.createElement("a");
    a.href = dataUrl;
    a.download = filename;
    document.body.appendChild(a);
    a.click();
    a.remove();
    showToast(`Captured Reference Still: ${filename}`);
  }

  // --- Camera Initialization ---
  async function initCameras() {
    state.nativeCameras = [];
    if (window.CineviewNative && typeof window.CineviewNative.getCameraListJson === "function") {
      try {
        state.nativeCameras = JSON.parse(window.CineviewNative.getCameraListJson()) || [];
      } catch (_) {}
    }

    const list = [];
    if (navigator.mediaDevices && navigator.mediaDevices.enumerateDevices) {
      try {
        try {
          const temp = await navigator.mediaDevices.getUserMedia({
            video: { facingMode: { ideal: "environment" } },
            audio: false,
          });
          temp.getTracks().forEach((t) => t.stop());
        } catch (_) {}

        const devs = await navigator.mediaDevices.enumerateDevices();
        const vids = devs.filter((d) => d.kind === "videoinput");
        vids.forEach((d, idx) => {
          const label = d.label || `Camera ${idx + 1}`;
          let estF35 = 24.0;
          if (/ultra|0\.5x/i.test(label)) estF35 = 13.0;
          else if (/tele|3x|5x/i.test(label)) estF35 = 77.0;
          else if (state.nativeCameras[idx] && state.nativeCameras[idx].equiv35mm > 5) {
            estF35 = state.nativeCameras[idx].equiv35mm;
          }
          list.push({ id: d.deviceId, label, equiv35mm: estF35, isSim: false });
        });
      } catch (_) {}
    }

    list.push({
      id: "simulator",
      label: "Cinema Studio Simulator (Built-in Scene)",
      equiv35mm: 24.0,
      isSim: true,
    });
    state.cameras = list;
    await selectCameraByIndex(0);
  }

  async function selectCameraByIndex(idx) {
    state.activeCameraIdx = Math.max(0, Math.min(idx, state.cameras.length - 1));
    const cam = state.cameras[state.activeCameraIdx] || state.cameras[state.cameras.length - 1];
    if (state.activeStream) {
      state.activeStream.getTracks().forEach((t) => t.stop());
      state.activeStream = null;
    }

    if (!cam || cam.isSim || !navigator.mediaDevices?.getUserMedia) {
      state.useSimulator = true;
      return;
    }

    try {
      const stream = await navigator.mediaDevices.getUserMedia({
        video: {
          deviceId: cam.id ? { exact: cam.id } : undefined,
          width: { ideal: 1920 },
          height: { ideal: 1080 },
        },
        audio: false,
      });
      state.activeStream = stream;
      el.video.srcObject = stream;
      await el.video.play();
      state.useSimulator = false;

      if (cam.equiv35mm) {
        state.deviceFocal35mm = cam.equiv35mm;
      }

      const track = stream.getVideoTracks()[0];
      if (track && typeof track.getSettings === "function") {
        const s = track.getSettings();
        if (s.iso) state.exposure.iso = Math.round(s.iso);
        if (s.colorTemperature) state.exposure.wb = Math.round(s.colorTemperature);
      }
    } catch (e) {
      console.warn("Camera fallback to simulator:", e);
      state.useSimulator = true;
    }
  }

  // --- Universal Touch-Friendly Pop-Down Menus ---
  function setTriggerExpanded(activeId) {
    el.menuSensorBtn.setAttribute("aria-expanded", String(activeId === "sensor-format"));
    el.menuExposureBtn.setAttribute("aria-expanded", String(activeId === "exposure"));
    el.menuLensSeriesBtn.setAttribute("aria-expanded", String(activeId === "lens-series"));
    el.slateEditBtn.setAttribute("aria-expanded", String(activeId === "slate"));
    el.focalPickerBtn.setAttribute("aria-expanded", String(activeId === "focal"));
  }

  function closePanel() {
    state.activePanel = null;
    setTriggerExpanded(null);
    el.popdownBackdrop.classList.add("hidden");
    el.popdownBody.innerHTML = "";
  }

  function openPanel(panelId) {
    if (state.activePanel === panelId) {
      closePanel();
      return;
    }
    state.activePanel = panelId;
    setTriggerExpanded(panelId);
    renderActivePanel();
    el.popdownBackdrop.classList.remove("hidden");
  }

  function renderActivePanel() {
    const id = state.activePanel;
    if (!id) return;
    el.popdownBody.innerHTML = "";

    if (id === "sensor-format") {
      el.popdownTitle.textContent = "CAMERA SENSOR, GATE & ASPECT RATIO";

      const ogBtn = document.createElement("button");
      ogBtn.type = "button";
      ogBtn.className = `menu-card-btn${state.openGate ? " selected-cyan" : ""}`;
      ogBtn.innerHTML = `
        <span class="menu-card-main">
          <span class="menu-card-title">Open Gate Mode</span>
          <span class="menu-card-sub">View full sensor height with inscribed aspect guide</span>
        </span>
        <span class="menu-card-badge">${state.openGate ? "ACTIVE" : "OFF"}</span>`;
      ogBtn.addEventListener("click", () => {
        state.openGate = !state.openGate;
        renderActivePanel();
      });
      el.popdownBody.appendChild(ogBtn);

      const arLbl = document.createElement("p");
      arLbl.className = "menu-section-label";
      arLbl.textContent = "Target Framing Aspect Ratio";
      el.popdownBody.appendChild(arLbl);

      const arGrid = document.createElement("div");
      arGrid.className = "menu-grid-2";
      ASPECT_PRESETS.forEach((a, idx) => {
        const b = document.createElement("button");
        b.type = "button";
        b.className = `menu-card-btn${idx === state.selectedAspectIdx ? " selected" : ""}`;
        b.innerHTML = `
          <span class="menu-card-main">
            <span class="menu-card-title">${escapeHtml(a.short)}</span>
            <span class="menu-card-sub">${escapeHtml(a.label.replace(a.short, "").trim() || a.label)}</span>
          </span>`;
        b.addEventListener("click", () => {
          state.selectedAspectIdx = idx;
          state.aspectRatio = a.value;
          state.aspectLabel = a.label;
          state.aspectShort = a.short;
          renderActivePanel();
        });
        arGrid.appendChild(b);
      });
      el.popdownBody.appendChild(arGrid);

      const sLbl = document.createElement("p");
      sLbl.className = "menu-section-label";
      sLbl.textContent = "Cinema Camera Sensor";
      el.popdownBody.appendChild(sLbl);

      const sList = document.createElement("div");
      sList.className = "menu-list";
      state.sensors.forEach((s, idx) => {
        const b = document.createElement("button");
        b.type = "button";
        b.className = `menu-card-btn${idx === state.selectedSensorIdx ? " selected" : ""}`;
        b.innerHTML = `
          <span class="menu-card-main">
            <span class="menu-card-title">${escapeHtml(s.manufacturer)} ${escapeHtml(s.name)}</span>
            <span class="menu-card-sub">${s.width_mm} × ${s.height_mm} mm &bull; ${escapeHtml(s.resolution || "")} &bull; Base ISO ${s.base_iso}</span>
          </span>
          <span class="menu-card-badge">${escapeHtml(s.format || "")}</span>`;
        b.addEventListener("click", () => {
          state.selectedSensorIdx = idx;
          closePanel();
        });
        sList.appendChild(b);
      });
      el.popdownBody.appendChild(sList);
      return;
    }

    if (id === "lens-series") {
      el.popdownTitle.textContent = "LENS SERIES, PROFILES & CUSTOM LENS";
      const activeLens = state.lenses[state.selectedLensIdx] || state.lenses[0];
      if (!state.lensSeriesFilter && activeLens) {
        state.lensSeriesFilter = activeLens.series || "All";
      }

      const addBtn = document.createElement("button");
      addBtn.type = "button";
      addBtn.className = "btn-chip accent";
      addBtn.textContent = "+ Add Custom Film Lens";
      addBtn.addEventListener("click", () => {
        closePanel();
        el.lensModal.classList.remove("hidden");
      });
      el.popdownBody.appendChild(addBtn);

      const seriesSet = ["All", ...new Set(state.lenses.map((l) => l.series || "Custom"))];
      const tabs = document.createElement("div");
      tabs.className = "pill-tabs";
      seriesSet.forEach((ser) => {
        const tab = document.createElement("button");
        tab.type = "button";
        tab.className = `pill-tab${state.lensSeriesFilter === ser ? " selected" : ""}`;
        tab.textContent = ser;
        tab.addEventListener("click", () => {
          state.lensSeriesFilter = ser;
          renderActivePanel();
        });
        tabs.appendChild(tab);
      });
      el.popdownBody.appendChild(tabs);

      const list = document.createElement("div");
      list.className = "menu-list";
      state.lenses.forEach((l, idx) => {
        if (state.lensSeriesFilter !== "All" && (l.series || "Custom") !== state.lensSeriesFilter) return;
        const sq = l.squeeze > 1.01 ? `${l.squeeze}x Anamorphic` : "Spherical";
        const b = document.createElement("button");
        b.type = "button";
        b.className = `menu-card-btn${idx === state.selectedLensIdx ? " selected" : ""}`;
        b.innerHTML = `
          <span class="menu-card-main">
            <span class="menu-card-title">${escapeHtml(l.name)}${l.custom ? " *" : ""}</span>
            <span class="menu-card-sub">${escapeHtml(l.series)} &bull; ${escapeHtml(l.max_t_stop)} &bull; ${sq}</span>
          </span>
          <span class="menu-card-badge">${l.focal_length_mm}mm</span>`;
        b.addEventListener("click", () => {
          state.selectedLensIdx = idx;
          closePanel();
        });
        list.appendChild(b);
      });
      el.popdownBody.appendChild(list);
      return;
    }

    if (id === "focal") {
      const activeLens = state.lenses[state.selectedLensIdx] || state.lenses[0];
      el.popdownTitle.textContent = `FOCAL LENGTH — ${activeLens.series || "LENSES"}`;

      const seriesLenses = getActiveSeriesLenses();
      const grid = document.createElement("div");
      grid.className = "menu-grid-3";
      seriesLenses.forEach(({ lens, idx }) => {
        const b = document.createElement("button");
        b.type = "button";
        b.className = `menu-card-btn${idx === state.selectedLensIdx ? " selected" : ""}`;
        b.innerHTML = `
          <span class="menu-card-main">
            <span class="menu-card-title">${lens.focal_length_mm}mm</span>
            <span class="menu-card-sub">${escapeHtml(lens.max_t_stop)}${lens.squeeze > 1.01 ? ` • ${lens.squeeze}x` : ""}</span>
          </span>`;
        b.addEventListener("click", () => {
          state.selectedLensIdx = idx;
          closePanel();
        });
        grid.appendChild(b);
      });
      el.popdownBody.appendChild(grid);

      const allBtn = document.createElement("button");
      allBtn.type = "button";
      allBtn.className = "btn-chip accent";
      allBtn.textContent = "Browse All Lens Series / + Custom Lens";
      allBtn.addEventListener("click", () => {
        state.lensSeriesFilter = "All";
        state.activePanel = null;
        openPanel("lens-series");
      });
      el.popdownBody.appendChild(allBtn);
      return;
    }

    if (id === "exposure") {
      el.popdownTitle.textContent = "EXPOSURE METADATA SLATE";
      el.popdownBody.innerHTML = `
        <div class="row-2">
          <label class="field-label">T-Stop
            <input id="popExpTStop" class="field-input" type="text" value="${escapeHtml(state.exposure.tStop)}" />
          </label>
          <label class="field-label">Shutter Angle / Speed
            <input id="popExpShutter" class="field-input" type="text" value="${escapeHtml(state.exposure.shutter)}" />
          </label>
        </div>
        <div class="row-2">
          <label class="field-label">ISO / EI
            <input id="popExpIso" class="field-input" type="number" step="50" value="${escapeHtml(state.exposure.iso)}" />
          </label>
          <label class="field-label">White Balance (K)
            <input id="popExpWb" class="field-input" type="number" step="100" value="${escapeHtml(state.exposure.wb)}" />
          </label>
        </div>
        <p class="menu-section-label">Quick Presets</p>
        <div class="pill-tabs" id="quickExpTabs"></div>
        <p class="menu-section-label">Active Optical Telemetry</p>
        <div class="telemetry-stat-grid" id="popExpTelemetry"></div>`;

      const tIn = document.getElementById("popExpTStop");
      const shIn = document.getElementById("popExpShutter");
      const isoIn = document.getElementById("popExpIso");
      const wbIn = document.getElementById("popExpWb");

      tIn.addEventListener("input", () => { state.exposure.tStop = tIn.value || "T2.8"; });
      shIn.addEventListener("input", () => { state.exposure.shutter = shIn.value || "180°"; });
      isoIn.addEventListener("input", () => { state.exposure.iso = parseInt(isoIn.value, 10) || 800; });
      wbIn.addEventListener("input", () => { state.exposure.wb = parseInt(wbIn.value, 10) || 5600; });

      const tabs = document.getElementById("quickExpTabs");
      const presets = [
        { label: "T1.4", apply: () => { state.exposure.tStop = "T1.4"; tIn.value = "T1.4"; } },
        { label: "T2.0", apply: () => { state.exposure.tStop = "T2.0"; tIn.value = "T2.0"; } },
        { label: "T2.8", apply: () => { state.exposure.tStop = "T2.8"; tIn.value = "T2.8"; } },
        { label: "T4.0", apply: () => { state.exposure.tStop = "T4.0"; tIn.value = "T4.0"; } },
        { label: "ISO 800", apply: () => { state.exposure.iso = 800; isoIn.value = "800"; } },
        { label: "ISO 3200", apply: () => { state.exposure.iso = 3200; isoIn.value = "3200"; } },
        { label: "3200K", apply: () => { state.exposure.wb = 3200; wbIn.value = "3200"; } },
        { label: "5600K", apply: () => { state.exposure.wb = 5600; wbIn.value = "5600"; } },
      ];
      presets.forEach((p) => {
        const b = document.createElement("button");
        b.type = "button";
        b.className = "pill-tab";
        b.textContent = p.label;
        b.addEventListener("click", p.apply);
        tabs.appendChild(b);
      });

      const r = state.lastFraming;
      if (r) {
        document.getElementById("popExpTelemetry").innerHTML = `
          <div class="telemetry-stat"><span>Horizontal FOV</span><strong>${r.hfovDeg.toFixed(1)}°</strong></div>
          <div class="telemetry-stat"><span>Vertical FOV</span><strong>${r.vfovDeg.toFixed(1)}°</strong></div>
          <div class="telemetry-stat"><span>35mm Equivalent</span><strong>${Math.round(r.equiv35mm)} mm</strong></div>
          <div class="telemetry-stat"><span>Active Gate</span><strong>${r.activeW.toFixed(1)} × ${r.activeH.toFixed(1)} mm</strong></div>`;
      }
      return;
    }

    if (id === "mask") {
      el.popdownTitle.textContent = "SURROUND VIEW & MASK OPACITY";
      const surBtn = document.createElement("button");
      surBtn.type = "button";
      surBtn.className = `menu-card-btn${state.surroundContext ? " selected" : ""}`;
      surBtn.innerHTML = `
        <span class="menu-card-main">
          <span class="menu-card-title">Director's Surround Context View</span>
          <span class="menu-card-sub">Preview area outside active frame lines</span>
        </span>
        <span class="menu-card-badge">${state.surroundContext ? "ON" : "OFF"}</span>`;
      surBtn.addEventListener("click", () => {
        state.surroundContext = !state.surroundContext;
        renderActivePanel();
      });
      el.popdownBody.appendChild(surBtn);

      const mList = document.createElement("div");
      mList.className = "menu-list";
      MASK_PRESETS.forEach((m) => {
        const active = Math.abs(state.maskOpacity - m.value) < 0.05;
        const b = document.createElement("button");
        b.type = "button";
        b.className = `menu-card-btn${active ? " selected" : ""}`;
        b.innerHTML = `
          <span class="menu-card-main">
            <span class="menu-card-title">${escapeHtml(m.label)}</span>
            <span class="menu-card-sub">${escapeHtml(m.desc)}</span>
          </span>`;
        b.addEventListener("click", () => {
          state.maskOpacity = m.value;
          closePanel();
        });
        mList.appendChild(b);
      });
      el.popdownBody.appendChild(mList);
      return;
    }

    if (id === "grid") {
      el.popdownTitle.textContent = "COMPOSITION GRIDLINES";
      const gList = document.createElement("div");
      gList.className = "menu-list";
      GRID_PRESETS.forEach((g) => {
        const b = document.createElement("button");
        b.type = "button";
        b.className = `menu-card-btn${state.gridMode === g.id ? " selected-cyan" : ""}`;
        b.innerHTML = `
          <span class="menu-card-main">
            <span class="menu-card-title">${escapeHtml(g.label)}</span>
            <span class="menu-card-sub">${escapeHtml(g.desc)}</span>
          </span>`;
        b.addEventListener("click", () => {
          state.gridMode = g.id;
          closePanel();
        });
        gList.appendChild(b);
      });
      el.popdownBody.appendChild(gList);
      return;
    }

    if (id === "lut") {
      el.popdownTitle.textContent = "DISPLAY .CUBE 3D LUT";
      const actionsRow = document.createElement("div");
      actionsRow.className = "row-2";

      const importBtn = document.createElement("button");
      importBtn.type = "button";
      importBtn.className = "btn-chip accent";
      importBtn.textContent = "Import .cube File";
      importBtn.addEventListener("click", () => el.cubeFileInput.click());

      const vSliderToggle = document.createElement("button");
      vSliderToggle.type = "button";
      vSliderToggle.className = `btn-chip${state.showLutSliderOverlay ? " active" : ""}`;
      vSliderToggle.textContent = state.showLutSliderOverlay ? "Hide HUD Slider" : "HUD Side Slider";
      vSliderToggle.addEventListener("click", () => {
        state.showLutSliderOverlay = !state.showLutSliderOverlay;
        renderActivePanel();
      });

      actionsRow.appendChild(importBtn);
      actionsRow.appendChild(vSliderToggle);
      el.popdownBody.appendChild(actionsRow);

      const bakeRow = document.createElement("label");
      bakeRow.className = "check-row";
      bakeRow.innerHTML = `<span>Bake LUT into Captured Reference Stills</span><input id="popBakeCheck" type="checkbox" ${state.bakeLut ? "checked" : ""} />`;
      bakeRow.querySelector("#popBakeCheck").addEventListener("change", (ev) => {
        state.bakeLut = ev.target.checked;
      });
      el.popdownBody.appendChild(bakeRow);

      const sliderWrap = document.createElement("label");
      sliderWrap.className = "slider-row";
      const pctNow = Math.round(state.lutIntensity * 100);
      sliderWrap.innerHTML = `<span>LUT Intensity: <strong id="popLutPct">${pctNow}%</strong></span><input id="popLutRange" type="range" min="0" max="100" value="${pctNow}" />`;
      const rangeEl = sliderWrap.querySelector("#popLutRange");
      const pctEl = sliderWrap.querySelector("#popLutPct");
      rangeEl.addEventListener("input", () => {
        const pct = parseInt(rangeEl.value, 10) || 0;
        state.lutIntensity = pct / 100;
        pctEl.textContent = `${pct}%`;
      });
      el.popdownBody.appendChild(sliderWrap);

      const lutList = document.createElement("div");
      lutList.className = "menu-list";
      state.luts.forEach((l, idx) => {
        const b = document.createElement("button");
        b.type = "button";
        b.className = `menu-card-btn${idx === state.selectedLutIdx ? " selected" : ""}`;
        b.innerHTML = `
          <span class="menu-card-main">
            <span class="menu-card-title">${escapeHtml(l.name)}</span>
            <span class="menu-card-sub">${l.lut.size}³ 3D LUT</span>
          </span>`;
        b.addEventListener("click", () => {
          state.selectedLutIdx = idx;
          state.lutDirty = true;
          closePanel();
        });
        lutList.appendChild(b);
      });
      el.popdownBody.appendChild(lutList);
      return;
    }

    if (id === "device-camera") {
      el.popdownTitle.textContent = "DEVICE CAMERA & CALIBRATION";

      const camLbl = document.createElement("p");
      camLbl.className = "menu-section-label";
      camLbl.textContent = "Physical / Simulator Camera Source";
      el.popdownBody.appendChild(camLbl);

      const camList = document.createElement("div");
      camList.className = "menu-list";
      state.cameras.forEach((c, idx) => {
        const b = document.createElement("button");
        b.type = "button";
        b.className = `menu-card-btn${idx === state.activeCameraIdx ? " selected-cyan" : ""}`;
        b.innerHTML = `
          <span class="menu-card-main">
            <span class="menu-card-title">${escapeHtml(c.label)}</span>
            <span class="menu-card-sub">Estimated 35eq: ${Math.round(c.equiv35mm)}mm</span>
          </span>`;
        b.addEventListener("click", async () => {
          await selectCameraByIndex(idx);
          renderActivePanel();
        });
        camList.appendChild(b);
      });
      el.popdownBody.appendChild(camList);

      const calLabel = document.createElement("label");
      calLabel.className = "field-label";
      calLabel.innerHTML = `Device Lens Base 35eq (mm)
        <input id="popDevFocal" class="field-input" type="number" min="10" max="120" step="0.5" value="${escapeHtml(state.deviceFocal35mm)}" />`;
      const devInput = calLabel.querySelector("#popDevFocal");
      devInput.addEventListener("input", () => {
        const v = parseFloat(devInput.value);
        if (v >= 8 && v <= 200) state.deviceFocal35mm = v;
      });
      el.popdownBody.appendChild(calLabel);

      const nudgeRow = document.createElement("div");
      nudgeRow.className = "nudge-row";
      [-1, -0.5, 0.5, 1].forEach((delta) => {
        const nb = document.createElement("button");
        nb.type = "button";
        nb.className = "btn-chip";
        nb.textContent = delta > 0 ? `+${delta}mm` : `${delta}mm`;
        nb.addEventListener("click", () => {
          state.deviceFocal35mm = Math.min(120, Math.max(10, Math.round((state.deviceFocal35mm + delta) * 10) / 10));
          devInput.value = String(state.deviceFocal35mm);
        });
        nudgeRow.appendChild(nb);
      });
      el.popdownBody.appendChild(nudgeRow);

      const scaleLbl = document.createElement("p");
      scaleLbl.className = "menu-section-label";
      scaleLbl.textContent = "Interface Touch Scale";
      el.popdownBody.appendChild(scaleLbl);

      const scaleGrid = document.createElement("div");
      scaleGrid.className = "menu-grid-3";
      [
        { val: 1.0, label: "100%", sub: "Standard" },
        { val: 1.12, label: "112%", sub: "Large" },
        { val: 1.25, label: "125%", sub: "On Set" },
      ].forEach((opt) => {
        const b = document.createElement("button");
        b.type = "button";
        const active = Math.abs(state.uiScale - opt.val) < 0.03;
        b.className = `menu-card-btn${active ? " selected" : ""}`;
        b.innerHTML = `<span class="menu-card-main"><span class="menu-card-title">${opt.label}</span><span class="menu-card-sub">${opt.sub}</span></span>`;
        b.addEventListener("click", () => {
          applyUiScale(opt.val);
          renderActivePanel();
        });
        scaleGrid.appendChild(b);
      });
      el.popdownBody.appendChild(scaleGrid);
      return;
    }

    if (id === "telemetry-help") {
      el.popdownTitle.textContent = "OPTICAL TELEMETRY & BEZEL GUIDE";
      const sensor = state.sensors[state.selectedSensorIdx] || state.sensors[0];
      const lens = state.lenses[state.selectedLensIdx] || state.lenses[0];
      const r = state.lastFraming || computeFraming(currentConfig(), 16 / 9);
      el.popdownBody.innerHTML = `
        <div class="telemetry-stat-grid">
          <div class="telemetry-stat"><span>Physical Sensor</span><strong>${sensor.width_mm} × ${sensor.height_mm} mm</strong></div>
          <div class="telemetry-stat"><span>Desqueezed Gate</span><strong>${r.effW.toFixed(1)} × ${r.effH.toFixed(1)} mm</strong></div>
          <div class="telemetry-stat"><span>Active Frame</span><strong>${r.activeW.toFixed(1)} × ${r.activeH.toFixed(1)} mm</strong></div>
          <div class="telemetry-stat"><span>35mm Equivalent</span><strong>${Math.round(r.equiv35mm)} mm</strong></div>
          <div class="telemetry-stat"><span>Horizontal / Vertical FOV</span><strong>${r.hfovDeg.toFixed(1)}° / ${r.vfovDeg.toFixed(1)}°</strong></div>
          <div class="telemetry-stat"><span>Crop Ratio / Mode</span><strong>${r.cropK.toFixed(2)}× ${r.isVirtualWide ? "(Virtual Wide)" : "(Crop/Match)"}</strong></div>
        </div>
        <div class="menu-card-btn" style="cursor:default">
          <span class="menu-card-main">
            <span class="menu-card-title">Cinema Bezel Controls</span>
            <span class="menu-card-sub">Top Bar: Sensor/Aspect, Exposure, Lens Series &bull; Bottom: Gallery/Slate, Focal Length, Shutter &bull; Shortcuts: Space = Capture, Esc = Close Menu</span>
          </span>
        </div>
        <div class="menu-card-btn" style="cursor:default">
          <span class="menu-card-main">
            <span class="menu-card-title">${escapeHtml(lens.name)}</span>
            <span class="menu-card-sub">Device: ${escapeHtml(state.deviceModelName)}</span>
          </span>
        </div>`;
      return;
    }

    if (id === "slate") {
      el.popdownTitle.textContent = "SHOT SLATE & SCENE NOTE";
      el.popdownBody.innerHTML = `
        <label class="field-label">Shot Name
          <input id="popShotName" class="field-input" type="text" value="${escapeHtml(state.shotName)}" placeholder="e.g. SC01_SH01_HERO" />
        </label>
        <label class="field-label">Scene / Location Note
          <input id="popSceneNote" class="field-input" type="text" value="${escapeHtml(state.sceneNote)}" placeholder="e.g. EXT. HARBOR - SUNSET" />
        </label>
        <p class="menu-section-label">Quick Scene Tags</p>
        <div class="pill-tabs" id="slateQuickTags"></div>
        <button id="popSlateDone" class="btn-chip accent" type="button">Done</button>`;

      const sIn = document.getElementById("popShotName");
      const nIn = document.getElementById("popSceneNote");
      const syncSlate = () => {
        state.shotName = sIn.value;
        state.sceneNote = nIn.value;
        try {
          localStorage.setItem(STORAGE_KEY_SHOT_NAME, state.shotName);
          localStorage.setItem(STORAGE_KEY_SCENE_NOTE, state.sceneNote);
        } catch (_) {}
      };
      sIn.addEventListener("input", syncSlate);
      nIn.addEventListener("input", syncSlate);

      const tagsWrap = document.getElementById("slateQuickTags");
      ["INT.", "EXT.", "DAY", "NIGHT", "SUNSET", "HERO", "WIDE", "CLOSE-UP"].forEach((tag) => {
        const tb = document.createElement("button");
        tb.type = "button";
        tb.className = "pill-tab";
        tb.textContent = tag;
        tb.addEventListener("click", () => {
          const cur = nIn.value.trim();
          nIn.value = cur ? `${cur} ${tag}` : tag;
          syncSlate();
        });
        tagsWrap.appendChild(tb);
      });

      document.getElementById("popSlateDone").addEventListener("click", closePanel);
    }
  }

  function renderGallery() {
    el.galleryList.innerHTML = "";
    if (state.shots.length === 0) {
      el.galleryList.innerHTML = "<p style='color:#94a3b8'>No reference shots captured yet.</p>";
      return;
    }
    for (const s of state.shots) {
      const card = document.createElement("div");
      card.className = "gallery-item";
      const img = document.createElement("img");
      img.src = s.dataUrl;
      img.alt = s.shotName;

      const bar = document.createElement("div");
      bar.className = "gallery-item-bar";

      const metaDiv = document.createElement("div");
      metaDiv.innerHTML = `<strong>${escapeHtml(s.shotName)}</strong><br><span style="color:#94a3b8;font-size:0.8rem">${escapeHtml(s.sceneNote || s.timestamp)}</span>`;

      const dl = document.createElement("button");
      dl.type = "button";
      dl.className = "btn-chip accent";
      dl.textContent = "Save PNG";
      dl.addEventListener("click", () => saveShotPng(s.dataUrl, s.filename));

      bar.appendChild(metaDiv);
      bar.appendChild(dl);
      card.appendChild(img);
      card.appendChild(bar);
      el.galleryList.appendChild(card);
    }
  }

  function stepAspect(delta) {
    const n = ASPECT_PRESETS.length;
    state.selectedAspectIdx = (state.selectedAspectIdx + delta + n) % n;
    const a = ASPECT_PRESETS[state.selectedAspectIdx];
    state.aspectRatio = a.value;
    state.aspectLabel = a.label;
    state.aspectShort = a.short;
  }

  function stepLens(delta) {
    const list = getActiveSeriesLenses();
    const curPos = list.findIndex((item) => item.idx === state.selectedLensIdx);
    const nextPos = ((curPos >= 0 ? curPos : 0) + delta + list.length) % list.length;
    state.selectedLensIdx = list[nextPos].idx;
  }

  function bindEvents() {
    el.menuSensorBtn.addEventListener("click", () => openPanel("sensor-format"));
    el.menuExposureBtn.addEventListener("click", () => openPanel("exposure"));
    el.menuLensSeriesBtn.addEventListener("click", () => {
      state.lensSeriesFilter = (state.lenses[state.selectedLensIdx] || {}).series || "All";
      openPanel("lens-series");
    });

    el.prevAspectBtn.addEventListener("click", () => stepAspect(-1));
    el.nextAspectBtn.addEventListener("click", () => stepAspect(1));

    el.helpTelemetryBtn.addEventListener("click", () => openPanel("telemetry-help"));
    el.deviceSettingsBtn.addEventListener("click", () => openPanel("device-camera"));
    el.maskMenuBtn.addEventListener("click", () => openPanel("mask"));
    el.gridMenuBtn.addEventListener("click", () => openPanel("grid"));
    el.lutMenuBtn.addEventListener("click", () => openPanel("lut"));
    el.openGateQuickBtn.addEventListener("click", () => {
      state.openGate = !state.openGate;
      showToast(state.openGate ? "Open Gate: ON" : "Open Gate: OFF");
    });
    el.surroundQuickBtn.addEventListener("click", () => {
      state.surroundContext = !state.surroundContext;
      showToast(state.surroundContext ? "Surround Context: ON" : "Surround Context: OFF");
    });

    el.lutVerticalRange.addEventListener("input", () => {
      const pct = parseInt(el.lutVerticalRange.value, 10) || 0;
      state.lutIntensity = pct / 100;
      const popRange = document.getElementById("popLutRange");
      const popPct = document.getElementById("popLutPct");
      if (popRange) popRange.value = String(pct);
      if (popPct) popPct.textContent = `${pct}%`;
    });

    el.slateEditBtn.addEventListener("click", () => openPanel("slate"));
    el.focalPickerBtn.addEventListener("click", () => openPanel("focal"));
    el.prevLensBtn.addEventListener("click", () => stepLens(-1));
    el.nextLensBtn.addEventListener("click", () => stepLens(1));

    el.closePopdownBtn.addEventListener("click", closePanel);
    el.popdownBackdrop.addEventListener("click", (ev) => {
      if (ev.target === el.popdownBackdrop) closePanel();
    });

    el.cubeFileInput.addEventListener("change", async () => {
      const file = el.cubeFileInput.files && el.cubeFileInput.files[0];
      if (!file) return;
      if (file.size > MAX_LUT_FILE_BYTES) {
        showToast(".cube file exceeds maximum allowed size (64 MB)");
        return;
      }
      const text = await file.text();
      const baseName = file.name.replace(/\.cube$/i, "");
      const parsed = parseCubeLut(text, baseName);
      if (!parsed) {
        showToast("Invalid .cube LUT file");
        return;
      }
      state.luts.push({ id: `custom_${Date.now()}`, name: `${parsed.title} [File]`, lut: parsed });
      state.selectedLutIdx = state.luts.length - 1;
      state.lutDirty = true;
      if (state.activePanel === "lut") renderActivePanel();
      showToast(`Loaded LUT: ${parsed.title}`);
    });

    const closeLensModal = () => el.lensModal.classList.add("hidden");
    el.cancelLensModal.addEventListener("click", closeLensModal);
    el.closeLensModalX.addEventListener("click", closeLensModal);
    el.saveLensModal.addEventListener("click", () => {
      const series = el.custLensSeries.value.trim() || "Custom";
      const focal = parseFloat(el.custLensFocal.value) || 35;
      const tstop = el.custLensTStop.value.trim() || "T2.0";
      const squeeze = parseFloat(el.custLensSqueeze.value) || 1.0;
      const name = el.custLensName.value.trim() || `${series} ${focal}mm`;

      state.lenses.push({
        id: `custom_${Date.now()}`,
        series,
        name,
        focal_length_mm: focal,
        max_t_stop: tstop,
        squeeze,
        custom: true,
      });
      saveCustomLenses();
      state.selectedLensIdx = state.lenses.length - 1;
      closeLensModal();
      showToast(`Added Lens: ${name}`);
    });

    el.galleryBtn.addEventListener("click", () => {
      renderGallery();
      el.galleryModal.classList.remove("hidden");
    });
    el.closeGalleryModal.addEventListener("click", () => el.galleryModal.classList.add("hidden"));
    el.galleryModal.addEventListener("click", (ev) => {
      if (ev.target === el.galleryModal) el.galleryModal.classList.add("hidden");
    });

    el.shutterBtn.addEventListener("click", captureReferenceStill);

    document.addEventListener("keydown", (ev) => {
      if (ev.key === "Escape") {
        closePanel();
        closeLensModal();
        el.galleryModal.classList.add("hidden");
      } else if (ev.code === "Space") {
        const tag = (document.activeElement && document.activeElement.tagName) || "";
        if (tag !== "INPUT" && tag !== "TEXTAREA" && tag !== "SELECT") {
          ev.preventDefault();
          captureReferenceStill();
        }
      }
    });

    window.addEventListener("resize", syncNativeSafeInsets);
    window.addEventListener("orientationchange", syncNativeSafeInsets);
  }

  loadPersistedPrefs();
  initBuiltInLuts();
  syncNativeSafeInsets();
  bindEvents();
  initWebGL();
  initCameras();
  requestAnimationFrame(renderLoop);
})();
