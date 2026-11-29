/* Cineview Mobile & Cross-Platform Cinema Viewfinder Engine */
(function () {
  "use strict";

  const CATALOG = window.CINEVIEW_CATALOG || { sensors: [], lenses: [], luts: [] };
  const STORAGE_KEY_LENSES = "cineview_custom_lenses_v1";
  const STORAGE_KEY_UI_SCALE = "cineview_ui_scale_v1";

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

  function parseCubeLut(text, fallbackTitle) {
    let title = fallbackTitle || "Custom LUT";
    let size3d = 0;
    let size1d = 0;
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
        if (t) title = t;
        continue;
      }
      if (line.startsWith("LUT_3D_SIZE")) {
        size3d = parseInt(line.slice(11).trim(), 10) || 0;
        continue;
      }
      if (line.startsWith("LUT_1D_SIZE")) {
        size1d = parseInt(line.slice(11).trim(), 10) || 0;
        continue;
      }
      if (line.startsWith("DOMAIN_MIN")) {
        const p = line.slice(10).trim().split(/\s+/).map(Number);
        if (p.length >= 3) domainMin = [p[0], p[1], p[2]];
        continue;
      }
      if (line.startsWith("DOMAIN_MAX")) {
        const p = line.slice(10).trim().split(/\s+/).map(Number);
        if (p.length >= 3) domainMax = [p[0], p[1], p[2]];
        continue;
      }
      if (line.startsWith("LUT_")) continue;

      const parts = line.split(/\s+/);
      if (parts.length >= 3) {
        const r = parseFloat(parts[0]);
        const g = parseFloat(parts[1]);
        const b = parseFloat(parts[2]);
        if (!Number.isNaN(r) && !Number.isNaN(g) && !Number.isNaN(b)) {
          values.push(r, g, b);
        }
      }
    }

    if (size3d >= 2 && values.length >= size3d * size3d * size3d * 3) {
      return {
        valid: true,
        title,
        size: size3d,
        domainMin,
        domainMax,
        data: new Float32Array(values.slice(0, size3d * size3d * size3d * 3)),
      };
    }

    if (size1d >= 2 && values.length >= size1d * 3) {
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
    if (!lut || !lut.valid || intensity <= 0.001) return [r, g, b];
    const n = lut.size;
    const dmin = lut.domainMin;
    const dmax = lut.domainMax;
    const nr = Math.min(1, Math.max(0, (r - dmin[0]) / Math.max(1e-5, dmax[0] - dmin[0]))) * (n - 1);
    const ng = Math.min(1, Math.max(0, (g - dmin[1]) / Math.max(1e-5, dmax[1] - dmin[1]))) * (n - 1);
    const nb = Math.min(1, Math.max(0, (b - dmin[2]) / Math.max(1e-5, dmax[2] - dmin[2]))) * (n - 1);

    const r0 = Math.min(n - 1, Math.floor(nr));
    const g0 = Math.min(n - 1, Math.floor(ng));
    const b0 = Math.min(n - 1, Math.floor(nb));
    const r1 = Math.min(n - 1, r0 + 1);
    const g1 = Math.min(n - 1, g0 + 1);
    const b1 = Math.min(n - 1, b0 + 1);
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
    lutIntensity: 1.0,
    bakeLut: true,
    openGate: false,
    aspectRatio: 2.39,
    aspectLabel: "2.39:1 Scope",
    gridMode: "thirds",
    surroundContext: true,
    maskOpacity: 0.68,
    deviceFocal35mm: 24.0,
    deviceModelName: detectBrowserDeviceName(),
    nativeCameras: [],
    cameras: [],
    activeCameraId: "simulator",
    useSimulator: true,
    activeStream: null,
    shots: [],
    lutDirty: true,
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

  function loadCustomLenses() {
    try {
      const raw = localStorage.getItem(STORAGE_KEY_LENSES);
      if (!raw) return;
      const parsed = JSON.parse(raw);
      if (Array.isArray(parsed)) {
        for (const l of parsed) {
          if (l && l.name && l.focal_length_mm) {
            state.lenses.push({ ...l, custom: true });
          }
        }
      }
    } catch (_) {}
  }

  function saveCustomLenses() {
    try {
      const customs = state.lenses.filter((l) => l.custom);
      localStorage.setItem(STORAGE_KEY_LENSES, JSON.stringify(customs));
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
    sensorSelect: document.getElementById("sensorSelect"),
    lensSelect: document.getElementById("lensSelect"),
    addLensBtn: document.getElementById("addLensBtn"),
    aspectSelect: document.getElementById("aspectSelect"),
    openGateBtn: document.getElementById("openGateBtn"),
    gridSelect: document.getElementById("gridSelect"),
    galleryBtn: document.getElementById("galleryBtn"),
    shotCount: document.getElementById("shotCount"),
    drawerToggleBtn: document.getElementById("drawerToggleBtn"),
    inspectorDrawer: document.getElementById("inspectorDrawer"),
    closeDrawerBtn: document.getElementById("closeDrawerBtn"),
    cameraSelect: document.getElementById("cameraSelect"),
    devFocalInput: document.getElementById("devFocalInput"),
    maskSelect: document.getElementById("maskSelect"),
    surroundCheck: document.getElementById("surroundCheck"),
    uiScaleSelect: document.getElementById("uiScaleSelect"),
    lutSelect: document.getElementById("lutSelect"),
    cubeFileInput: document.getElementById("cubeFileInput"),
    bakeLutCheck: document.getElementById("bakeLutCheck"),
    lutIntensity: document.getElementById("lutIntensity"),
    lutIntVal: document.getElementById("lutIntVal"),
    expTStop: document.getElementById("expTStop"),
    expShutter: document.getElementById("expShutter"),
    expIso: document.getElementById("expIso"),
    expWb: document.getElementById("expWb"),
    shotNameInput: document.getElementById("shotNameInput"),
    telemetryReadout: document.getElementById("telemetryReadout"),
    shutterBtn: document.getElementById("shutterBtn"),
    video: document.getElementById("cameraVideo"),
    glCanvas: document.getElementById("glCanvas"),
    hudCanvas: document.getElementById("hudCanvas"),
    toastBanner: document.getElementById("toastBanner"),
    lensModal: document.getElementById("lensModal"),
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
    toastTimer = setTimeout(() => el.toastBanner.classList.add("hidden"), 3200);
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
          FragColor = vec4(0.03, 0.035, 0.045, 1.0);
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
      gl.clearColor(0.03, 0.035, 0.045, 1.0);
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

    const tick = Math.min(30 * dpr, Math.min(fw, fh) * 0.12);
    ctx.strokeStyle = "#f59e0b";
    ctx.lineWidth = 3.5 * dpr;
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
      ctx.strokeStyle = "rgba(56, 189, 248, 0.88)";
      ctx.lineWidth = 2 * dpr;
      ctx.strokeRect(gx, gy, gw, gh);
      ctx.restore();
    }

    ctx.save();
    ctx.strokeStyle = "rgba(255, 255, 255, 0.36)";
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

    // Top-left outdoor-legible cinema badge
    const badgeLabel = `${cfg.lens.focal_length_mm}mm ${cfg.lens.max_t_stop} • ${cfg.openGate ? "OPEN GATE" : cfg.aspectLabel}${res.isVirtualWide ? " • VIRTUAL WIDE" : ""}`;
    ctx.save();
    ctx.font = `bold ${Math.round(13 * dpr)}px sans-serif`;
    const tw = ctx.measureText(badgeLabel).width;
    ctx.fillStyle = "rgba(9, 11, 15, 0.78)";
    ctx.fillRect(14 * dpr, 12 * dpr, tw + 22 * dpr, 28 * dpr);
    ctx.fillStyle = "#f59e0b";
    ctx.fillText(badgeLabel, 25 * dpr, 31 * dpr);
    ctx.restore();

    const modeTag = res.isVirtualWide ? " • VIRTUAL WIDE" : "";
    el.telemetryReadout.textContent =
      `HFOV ${res.hfovDeg.toFixed(1)}° • VFOV ${res.vfovDeg.toFixed(1)}° • ` +
      `${Math.round(res.equiv35mm)}mm (35eq) • ${res.activeW.toFixed(1)}×${res.activeH.toFixed(1)}mm${modeTag}`;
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

    const shotName = (el.shotNameInput.value || "UNTITLED_SHOT").trim();
    const nowStr = new Date().toISOString().replace("T", " ").slice(0, 19);
    const lutDisp = applyLut
      ? `${activeLutEntry.name} (${Math.round(state.lutIntensity * 100)}%)`
      : "Rec.709 (LUT Bypassed)";
    const gateDisp = cfg.openGate ? `OPEN GATE (${cfg.aspectLabel} Guide)` : cfg.aspectLabel;
    const activeCamLabel =
      el.cameraSelect.options[el.cameraSelect.selectedIndex]?.text || "Built-in Camera";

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

    drawField(padX, yTop, "SHOT NAME", "#f59e0b", shotName, null, true);
    drawField(padX, yMid + 8, "LUT & TIMESTAMP", "#94a3b8", lutDisp, nowStr, false);

    const lensDetail = `${cfg.lens.focal_length_mm}mm ${cfg.lens.max_t_stop} • ${cfg.lens.squeeze}x (35eq ${Math.round(res.equiv35mm)}mm, HFOV ${res.hfovDeg.toFixed(1)}°)`;
    const sensorDetail = `${cfg.sensor.width_mm}×${cfg.sensor.height_mm}mm • ${gateDisp}`;
    drawField(padX + colW, yTop, "LENS PROFILE", "#38bdf8", cfg.lens.name, lensDetail, false);
    drawField(padX + colW, yMid + 8, "CAMERA SENSOR & GATE", "#38bdf8", `${cfg.sensor.manufacturer} ${cfg.sensor.name}`, sensorDetail, false);

    const expStr = `${el.expTStop.value} • ${el.expShutter.value} • ISO ${el.expIso.value} • ${el.expWb.value}K`;
    drawField(padX + colW * 2, yTop, "EXPOSURE", "#34d399", expStr, null, false);
    drawField(padX + colW * 2, yMid + 8, "DEVICE TAKEN ON", "#94a3b8", state.deviceModelName, activeCamLabel, false);

    const dataUrl = finalCvs.toDataURL("image/png");
    const safeSlug = shotName.replace(/[^a-zA-Z0-9_-]+/g, "_") || "SHOT";
    const filename = `Cineview_${safeSlug}_${Date.now()}.png`;

    state.shots.unshift({ filename, shotName, dataUrl, timestamp: nowStr });
    el.shotCount.textContent = String(state.shots.length);

    if (window.CineviewNative && typeof window.CineviewNative.savePhoto === "function") {
      try {
        window.CineviewNative.savePhoto(dataUrl, filename);
        showToast(`Saved to Photos: ${filename}`);
        return;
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

    const a = document.createElement("a");
    a.href = dataUrl;
    a.download = filename;
    document.body.appendChild(a);
    a.click();
    a.remove();
    showToast(`Captured Reference Still: ${filename}`);
  }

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

    el.cameraSelect.innerHTML = "";
    list.forEach((c, idx) => {
      const opt = document.createElement("option");
      opt.value = String(idx);
      opt.textContent = c.label;
      el.cameraSelect.appendChild(opt);
    });

    await selectCameraByIndex(0);
  }

  async function selectCameraByIndex(idx) {
    const cam = state.cameras[idx] || state.cameras[state.cameras.length - 1];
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
        el.devFocalInput.value = String(Math.round(cam.equiv35mm * 10) / 10);
      }

      const track = stream.getVideoTracks()[0];
      if (track && typeof track.getSettings === "function") {
        const s = track.getSettings();
        if (s.iso) el.expIso.value = String(Math.round(s.iso));
        if (s.colorTemperature) el.expWb.value = String(Math.round(s.colorTemperature));
      }
    } catch (e) {
      console.warn("Camera fallback to simulator:", e);
      state.useSimulator = true;
    }
  }

  function populateDropdowns() {
    el.sensorSelect.innerHTML = "";
    state.sensors.forEach((s, i) => {
      const opt = document.createElement("option");
      opt.value = String(i);
      opt.textContent = `${s.manufacturer} ${s.name}`;
      el.sensorSelect.appendChild(opt);
    });
    el.sensorSelect.value = String(state.selectedSensorIdx);

    refreshLensSelect();
    refreshLutSelect();
  }

  function refreshLensSelect() {
    el.lensSelect.innerHTML = "";
    state.lenses.forEach((l, i) => {
      const opt = document.createElement("option");
      opt.value = String(i);
      const sq = l.squeeze && l.squeeze > 1.01 ? ` ${l.squeeze}x` : "";
      opt.textContent = `${l.focal_length_mm}mm — ${l.name} (${l.max_t_stop}${sq})`;
      el.lensSelect.appendChild(opt);
    });
    el.lensSelect.value = String(Math.min(state.selectedLensIdx, state.lenses.length - 1));
  }

  function refreshLutSelect() {
    el.lutSelect.innerHTML = "";
    state.luts.forEach((l, i) => {
      const opt = document.createElement("option");
      opt.value = String(i);
      opt.textContent = l.name;
      el.lutSelect.appendChild(opt);
    });
    el.lutSelect.value = String(state.selectedLutIdx);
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
      bar.innerHTML = `<strong>${s.shotName}</strong><span>${s.timestamp}</span>`;

      const dl = document.createElement("a");
      dl.href = s.dataUrl;
      dl.download = s.filename;
      dl.className = "btn-chip accent";
      dl.textContent = "Download PNG";
      bar.appendChild(dl);

      card.appendChild(img);
      card.appendChild(bar);
      el.galleryList.appendChild(card);
    }
  }

  function bindEvents() {
    el.sensorSelect.addEventListener("change", () => {
      state.selectedSensorIdx = parseInt(el.sensorSelect.value, 10) || 0;
    });
    el.lensSelect.addEventListener("change", () => {
      state.selectedLensIdx = parseInt(el.lensSelect.value, 10) || 0;
    });
    el.aspectSelect.addEventListener("change", () => {
      state.aspectRatio = parseFloat(el.aspectSelect.value) || 2.39;
      state.aspectLabel = el.aspectSelect.options[el.aspectSelect.selectedIndex].text;
    });
    el.openGateBtn.addEventListener("click", () => {
      state.openGate = !state.openGate;
      el.openGateBtn.classList.toggle("active", state.openGate);
    });
    el.gridSelect.addEventListener("change", () => {
      state.gridMode = el.gridSelect.value;
    });

    el.drawerToggleBtn.addEventListener("click", () => {
      el.inspectorDrawer.classList.toggle("hidden");
    });
    el.closeDrawerBtn.addEventListener("click", () => {
      el.inspectorDrawer.classList.add("hidden");
    });

    el.cameraSelect.addEventListener("change", () => {
      selectCameraByIndex(parseInt(el.cameraSelect.value, 10) || 0);
    });
    el.devFocalInput.addEventListener("input", () => {
      const v = parseFloat(el.devFocalInput.value);
      if (v >= 8 && v <= 200) state.deviceFocal35mm = v;
    });
    el.maskSelect.addEventListener("change", () => {
      state.maskOpacity = parseFloat(el.maskSelect.value);
    });
    el.surroundCheck.addEventListener("change", () => {
      state.surroundContext = el.surroundCheck.checked;
    });

    el.lutSelect.addEventListener("change", () => {
      state.selectedLutIdx = parseInt(el.lutSelect.value, 10) || 0;
      state.lutDirty = true;
    });
    el.lutIntensity.addEventListener("input", () => {
      const pct = parseInt(el.lutIntensity.value, 10) || 0;
      state.lutIntensity = pct / 100;
      el.lutIntVal.textContent = `${pct}%`;
    });
    el.bakeLutCheck.addEventListener("change", () => {
      state.bakeLut = el.bakeLutCheck.checked;
    });

    el.cubeFileInput.addEventListener("change", async () => {
      const file = el.cubeFileInput.files && el.cubeFileInput.files[0];
      if (!file) return;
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
      refreshLutSelect();
      showToast(`Loaded LUT: ${parsed.title}`);
    });

    el.addLensBtn.addEventListener("click", () => el.lensModal.classList.remove("hidden"));
    el.cancelLensModal.addEventListener("click", () => el.lensModal.classList.add("hidden"));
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
      refreshLensSelect();
      el.lensModal.classList.add("hidden");
      showToast(`Added Lens: ${name}`);
    });

    el.galleryBtn.addEventListener("click", () => {
      renderGallery();
      el.galleryModal.classList.remove("hidden");
    });
    el.closeGalleryModal.addEventListener("click", () => el.galleryModal.classList.add("hidden"));

    el.shutterBtn.addEventListener("click", captureReferenceStill);

    function applyUiScale(val) {
      const zoomVal = parseFloat(val) || 1.0;
      document.documentElement.style.setProperty("--ui-zoom", String(zoomVal));
      try {
        localStorage.setItem(STORAGE_KEY_UI_SCALE, String(zoomVal));
      } catch (_) {}
    }

    if (el.uiScaleSelect) {
      try {
        const savedScale = localStorage.getItem(STORAGE_KEY_UI_SCALE);
        if (savedScale) {
          el.uiScaleSelect.value = Number(savedScale).toFixed(2).replace(/\.00$/, ".0");
          if (![...el.uiScaleSelect.options].some((o) => o.value === el.uiScaleSelect.value)) {
            el.uiScaleSelect.value = savedScale;
          }
          applyUiScale(savedScale);
        }
      } catch (_) {}
      el.uiScaleSelect.addEventListener("change", () => applyUiScale(el.uiScaleSelect.value));
    }
  }

  loadCustomLenses();
  initBuiltInLuts();
  populateDropdowns();
  bindEvents();
  initWebGL();
  initCameras();
  requestAnimationFrame(renderLoop);
})();
