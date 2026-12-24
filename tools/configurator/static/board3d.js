import * as THREE from "three";
import { OrbitControls } from "three/addons/controls/OrbitControls.js";
import { GLTFLoader } from "three/addons/loaders/GLTFLoader.js";
import { RoomEnvironment } from "three/addons/environments/RoomEnvironment.js";

(() => {
  "use strict";

  const STATE_COLORS = {
    power: { hex: 0xf97316, emissive: 0x7c2d12, height: 0.095, tag: "电源引脚" },
    gnd: { hex: 0x64748b, emissive: 0x0f172a, height: 0.085, tag: "接地/复位" },
    free: { hex: 0xd4af37, emissive: 0x1e293b, height: 0.095, tag: "空闲可用" },
    input_only: { hex: 0xf59e0b, emissive: 0x78350f, height: 0.1, tag: "仅输入(无内部上拉)" },
    forbidden: { hex: 0x991b1b, emissive: 0x450a0a, height: 0.08, tag: "Flash/PSRAM 禁区" },
    base: { hex: 0xa78bfa, emissive: 0x5b21b6, height: 0.125, tag: "核心板板载占用" },
    custom: { hex: 0x38bdf8, emissive: 0x0284c7, height: 0.155, tag: "自定义外设占用" },
    conflict: { hex: 0xef4444, emissive: 0xdc2626, height: 0.18, tag: "引脚冲突!" },
  };

  const QUICK_BOARDS = [
    { id: "rymcu_esp32s3_devkitc_1", short: "ESP32-S3" },
    { id: "rymcu_esp32_devkitc", short: "ESP32" },
    { id: "rymcu_esp32c3_devkitm_1", short: "ESP32-C3" },
  ];

  // Rotate vertical GLB models -90 deg around Y so boards lie horizontally (USB left, Antenna right)
  const BASE_ROTATION_Y = -Math.PI * 0.5;

  class Board3DController {
    constructor() {
      this.metaByBoard = null;
      this.metaPromise = null;
      this.gltfCache = new Map();
      this.currentBoardId = null;
      this.lastEv = null;
      this.onSelectBoardCallback = null;

      this.collapsed = false;
      this.fullscreen = false;
      this.inlineHeight = 380;
      this.autoSpin = false;
      this.reducedMotion = matchMedia("(prefers-reduced-motion: reduce)").matches;
      this.showLabels = true;
      this.exploded = false;
      this.viewPreset = "iso";
      this.hoveredPinRecord = null;
      this.externalHighlightGpio = null;

      this.cardEl = null;
      this.backdropEl = null;
      this.canvasHostEl = null;
      this.labelsLayerEl = null;
      this.hudInfoEl = null;
      this.titleEl = null;
      this.subBadgeEl = null;
      this.fsBoardSwitchEl = null;

      this.renderer = null;
      this.scene = null;
      this.camera = null;
      this.controls = null;
      this.bottomLight = null;
      this.boardRoot = null;
      this.modelBounds = new THREE.Box3(
        new THREE.Vector3(-0.7, -0.05, -0.3),
        new THREE.Vector3(0.7, 0.1, 0.3)
      );
      this.pinRecords = [];
      this.bigsmartParts = {};
      this.bigsmartLcdMat = null;
      this.cameraLerp = null;
      this.raycaster = new THREE.Raycaster();
      this.pointerNdc = new THREE.Vector2(-99, -99);
      this.rafId = 0;
      this.resizeObserver = null;
      this.initError = null;

      this._buildDomCard();
    }

    setBoardSelectHandler(fn) {
      this.onSelectBoardCallback = fn;
    }

    _buildDomCard() {
      const backdrop = document.createElement("div");
      backdrop.id = "board3dBackdrop";
      backdrop.className = "board3d-backdrop hidden";
      backdrop.addEventListener("click", () => this.toggleFullscreen(false));
      document.body.appendChild(backdrop);
      this.backdropEl = backdrop;

      const card = document.createElement("div");
      card.id = "board3dCard";
      card.className = "board3d-card";
      card.innerHTML = `
        <div class="board3d-header">
          <div class="board3d-title-wrap">
            <span class="board3d-cube-icon">🧊</span>
            <strong id="board3dTitle">3D 核心板硬件实时预览</strong>
            <span id="board3dSubBadge" class="badge">PBR 1:1</span>
            <div id="board3dFsSwitch" class="board3d-fs-switch hidden">
              ${QUICK_BOARDS.map(
                (b) =>
                  `<button type="button" class="btn-3d-board-pill" data-fs-board="${b.id}">${b.short}</button>`
              ).join("")}
            </div>
          </div>
          <div class="board3d-toolbar">
            <button type="button" class="btn-3d-tool active" data-3d-preset="iso" title="立体斜视角度">立体视角</button>
            <button type="button" class="btn-3d-tool" data-3d-preset="top" title="正面元器件完整俯视">正面俯视</button>
            <button type="button" class="btn-3d-tool" data-3d-preset="bottom" title="翻转查看 PCB 背面原厂正向丝印">背面丝印</button>
            <button type="button" class="btn-3d-tool" data-3d-preset="side" title="排针与接口侧视角度">侧面排针</button>
            <button type="button" class="btn-3d-tool" id="btn3dFit" title="自适应缩放将整块核心板完整装入当前视窗">适应全板</button>
            <button type="button" class="btn-3d-tool active" id="btn3dLabels" title="显示/隐藏 3D 外设引脚悬浮标签">引脚标签</button>
            <button type="button" class="btn-3d-tool" id="btn3dSpin" title="开启/暂停自动旋转展示">自动旋转</button>
            <button type="button" class="btn-3d-tool btn-3d-fullscreen" id="btn3dFullscreen" title="切换全窗大屏 3D 检视模式 (快捷键 Esc 退出)">⛶ 全窗视角</button>
            <button type="button" class="btn-3d-tool" id="btn3dCollapse" title="折叠或展开 3D 硬件视窗">收起 3D</button>
          </div>
        </div>
        <div class="board3d-body" id="board3dBody" style="height: 380px">
          <div class="board3d-canvas-host" id="board3dCanvasHost"></div>
          <div class="board3d-labels-layer" id="board3dLabelsLayer"></div>
          <div class="board3d-hud" id="board3dHud">
            <span class="muted">🖱️ 左键旋转 · 右键平移 · 滚轮缩放 · 双击画布或点右上角「⛶ 全窗视角」放大检视</span>
          </div>
          <div class="board3d-loading hidden" id="board3dLoading">正在加载 1:1 3D 硬件模型...</div>
        </div>
        <div class="board3d-resizer" id="board3dResizer" title="上下拖拽自由调整 3D 视窗高度"></div>
      `;
      this.cardEl = card;
      this.canvasHostEl = card.querySelector("#board3dCanvasHost");
      this.labelsLayerEl = card.querySelector("#board3dLabelsLayer");
      this.hudInfoEl = card.querySelector("#board3dHud");
      this.titleEl = card.querySelector("#board3dTitle");
      this.subBadgeEl = card.querySelector("#board3dSubBadge");
      this.loadingEl = card.querySelector("#board3dLoading");
      this.bodyEl = card.querySelector("#board3dBody");
      this.resizerEl = card.querySelector("#board3dResizer");
      this.fullscreenBtn = card.querySelector("#btn3dFullscreen");
      this.collapseBtn = card.querySelector("#btn3dCollapse");
      this.fsBoardSwitchEl = card.querySelector("#board3dFsSwitch");

      card.querySelectorAll("[data-3d-preset]").forEach((btn) => {
        btn.addEventListener("click", () => {
          if (this.boardRoot) {
            this.boardRoot.rotation.set(0, BASE_ROTATION_Y, 0);
            this._recomputeModelBounds();
          }
          this.setCameraPreset(btn.getAttribute("data-3d-preset"));
        });
      });

      card.querySelector("#btn3dFit").addEventListener("click", () => {
        if (this.boardRoot) {
          this.boardRoot.rotation.set(0, BASE_ROTATION_Y, 0);
          this._recomputeModelBounds();
        }
        this.setCameraPreset(this.viewPreset || "iso");
      });

      card.querySelector("#btn3dLabels").addEventListener("click", (e) => {
        this.showLabels = !this.showLabels;
        e.currentTarget.classList.toggle("active", this.showLabels);
        this.labelsLayerEl.classList.toggle("hidden", !this.showLabels);
      });

      card.querySelector("#btn3dSpin").addEventListener("click", (e) => {
        this.autoSpin = !this.autoSpin;
        e.currentTarget.classList.toggle("active", this.autoSpin);
      });

      this.fullscreenBtn.addEventListener("click", () => {
        this.toggleFullscreen();
      });

      this.canvasHostEl.addEventListener("dblclick", () => {
        this.toggleFullscreen();
      });

      this.fsBoardSwitchEl.querySelectorAll("[data-fs-board]").forEach((btn) => {
        btn.addEventListener("click", () => {
          const bid = btn.getAttribute("data-fs-board");
          if (bid && this.onSelectBoardCallback) {
            this.onSelectBoardCallback(bid);
          }
        });
      });

      this.collapseBtn.addEventListener("click", () => {
        if (this.fullscreen) {
          this.toggleFullscreen(false);
        }
        this.collapsed = !this.collapsed;
        this.bodyEl.classList.toggle("hidden", this.collapsed);
        this.resizerEl.classList.toggle("hidden", this.collapsed);
        this.collapseBtn.textContent = this.collapsed ? "展开 3D" : "收起 3D";
        if (!this.collapsed) {
          requestAnimationFrame(() => {
            this._handleResize();
            this.setCameraPreset(this.viewPreset || "iso", true);
          });
        }
      });

      // Vertical drag resizer for inline 3D card height
      let dragging = false;
      let startY = 0;
      let startH = 380;
      this.resizerEl.addEventListener("mousedown", (e) => {
        if (this.fullscreen || this.collapsed) return;
        dragging = true;
        startY = e.clientY;
        startH = this.bodyEl.clientHeight || this.inlineHeight;
        this.resizerEl.classList.add("dragging");
        e.preventDefault();
      });
      window.addEventListener("mousemove", (e) => {
        if (!dragging) return;
        const nextH = Math.min(720, Math.max(220, startH + (e.clientY - startY)));
        this.inlineHeight = nextH;
        this.bodyEl.style.height = `${nextH}px`;
        this._handleResize();
      });
      window.addEventListener("mouseup", () => {
        if (dragging) {
          dragging = false;
          this.resizerEl.classList.remove("dragging");
          this.setCameraPreset(this.viewPreset || "iso", true);
        }
      });

      // Escape key exits fullscreen 3D view
      window.addEventListener("keydown", (e) => {
        if (e.key === "Escape" && this.fullscreen) {
          e.preventDefault();
          this.toggleFullscreen(false);
        }
      });
    }

    toggleFullscreen(forceVal) {
      const next = typeof forceVal === "boolean" ? forceVal : !this.fullscreen;
      if (this.fullscreen === next) return;
      this.fullscreen = next;

      if (this.fullscreen && this.collapsed) {
        this.collapsed = false;
        this.bodyEl.classList.remove("hidden");
        this.collapseBtn.textContent = "收起 3D";
      }

      this.cardEl.classList.toggle("is-fullscreen", this.fullscreen);
      this.backdropEl.classList.toggle("hidden", !this.fullscreen);
      this.fsBoardSwitchEl.classList.toggle("hidden", !this.fullscreen);
      this.resizerEl.classList.toggle("hidden", this.fullscreen || this.collapsed);
      this.collapseBtn.classList.toggle("hidden", this.fullscreen);
      this.fullscreenBtn.classList.toggle("active", this.fullscreen);
      this.fullscreenBtn.textContent = this.fullscreen ? "✕ 退出全窗 (Esc)" : "⛶ 全窗视角";

      if (!this.fullscreen) {
        this.bodyEl.style.height = `${this.inlineHeight}px`;
      } else {
        this.bodyEl.style.height = "";
      }

      requestAnimationFrame(() => {
        this._handleResize();
        this.setCameraPreset(this.viewPreset || "iso", true);
      });
    }

    async _ensureMetaLoaded() {
      if (this.metaByBoard) return this.metaByBoard;
      if (!this.metaPromise) {
        this.metaPromise = fetch("/models/boards_3d_meta.json")
          .then((r) => {
            if (!r.ok) throw new Error(`HTTP ${r.status}`);
            return r.json();
          })
          .then((data) => {
            this.metaByBoard = data;
            return data;
          });
      }
      return this.metaPromise;
    }

    _ensureThreeInitialized() {
      if (this.renderer || this.initError) return;
      try {
        const w = Math.max(360, this.canvasHostEl.clientWidth || 720);
        const h = Math.max(240, this.canvasHostEl.clientHeight || 380);

        const renderer = new THREE.WebGLRenderer({
          antialias: true,
          alpha: true,
          powerPreference: "high-performance",
        });
        renderer.setPixelRatio(Math.min(window.devicePixelRatio || 1, 2));
        renderer.setSize(w, h);
        renderer.toneMapping = THREE.ACESFilmicToneMapping;
        renderer.toneMappingExposure = 1.16;
        renderer.outputColorSpace = THREE.SRGBColorSpace;
        this.canvasHostEl.appendChild(renderer.domElement);
        this.renderer = renderer;

        const scene = new THREE.Scene();
        const pmrem = new THREE.PMREMGenerator(renderer);
        scene.environment = pmrem.fromScene(new RoomEnvironment(), 0.04).texture;
        pmrem.dispose();
        this.scene = scene;

        const camera = new THREE.PerspectiveCamera(34, w / h, 0.03, 35);
        camera.position.set(1.1, 1.15, 1.45);
        this.camera = camera;

        const controls = new OrbitControls(camera, renderer.domElement);
        controls.enableDamping = true;
        controls.dampingFactor = 0.08;
        controls.enablePan = true;
        controls.screenSpacePanning = true;
        controls.minDistance = 0.32;
        controls.maxDistance = 8.5;
        controls.addEventListener("start", () => {
          this.cameraLerp = null;
        });
        this.controls = controls;

        const hemi = new THREE.HemisphereLight(0xe0f2fe, 0x1e293b, 0.88);
        scene.add(hemi);

        const keyLight = new THREE.DirectionalLight(0xffffff, 1.55);
        keyLight.position.set(1.8, 2.8, 2.1);
        scene.add(keyLight);

        const rimLight = new THREE.DirectionalLight(0x38bdf8, 0.85);
        rimLight.position.set(-2.0, 1.3, -1.8);
        scene.add(rimLight);

        const bottomFill = new THREE.DirectionalLight(0xf8fafc, 1.35);
        bottomFill.position.set(0.2, -2.6, -0.5);
        scene.add(bottomFill);
        this.bottomLight = bottomFill;

        const grid = new THREE.GridHelper(3.4, 34, 0x1e3a5f, 0x132035);
        grid.position.y = -0.15;
        scene.add(grid);
        this.gridHelper = grid;

        this.boardRoot = new THREE.Group();
        scene.add(this.boardRoot);

        renderer.domElement.addEventListener("pointermove", (e) => {
          const rect = renderer.domElement.getBoundingClientRect();
          this.pointerNdc.x = ((e.clientX - rect.left) / rect.width) * 2 - 1;
          this.pointerNdc.y = -((e.clientY - rect.top) / rect.height) * 2 + 1;
          this._raycastPins();
        });
        renderer.domElement.addEventListener("pointerleave", () => {
          this.pointerNdc.set(-99, -99);
          this._setHoveredPin(null);
        });

        if (typeof ResizeObserver !== "undefined") {
          this.resizeObserver = new ResizeObserver(() => this._handleResize());
          this.resizeObserver.observe(this.canvasHostEl);
        }

        this._startLoop();
      } catch (err) {
        this.initError = err;
        this.hudInfoEl.innerHTML = `<span class="muted">当前浏览器环境未启用 WebGL 3D 加速 (${err.message})，下方 2D 引脚矩阵仍可正常使用。</span>`;
      }
    }

    _handleResize() {
      if (!this.renderer || !this.camera || !this.canvasHostEl || this.collapsed) return;
      const w = this.canvasHostEl.clientWidth;
      const h = this.canvasHostEl.clientHeight;
      if (w < 40 || h < 40) return;
      this.camera.aspect = w / h;
      this.camera.updateProjectionMatrix();
      this.renderer.setSize(w, h);
    }

    _recomputeModelBounds() {
      if (!this.boardRoot || this.boardRoot.children.length === 0) return;
      this.boardRoot.updateMatrixWorld(true);
      const box = new THREE.Box3().setFromObject(this.boardRoot);
      if (!box.isEmpty()) {
        this.modelBounds.copy(box);
      }
    }

    _computeFrustumDistance(dir, targetVec, tanH, tanVUsable, padX = 0.04, padZ = 0.08) {
      const fwd = dir.clone().negate();
      const worldUp = new THREE.Vector3(0, 1, 0);
      const right = new THREE.Vector3().crossVectors(fwd, worldUp);
      if (right.lengthSq() < 1e-6) {
        right.set(1, 0, 0);
      } else {
        right.normalize();
      }
      const camUp = new THREE.Vector3().crossVectors(right, fwd).normalize();

      const min = this.modelBounds.min;
      const max = this.modelBounds.max;
      const xs = [min.x - padX, max.x + padX];
      const ys = [min.y - 0.02, max.y + 0.03];
      const zs = [min.z - padZ, max.z + padZ];

      let needed = 0.45;
      const rel = new THREE.Vector3();
      for (const x of xs) {
        for (const y of ys) {
          for (const z of zs) {
            rel.set(x - targetVec.x, y - targetVec.y, z - targetVec.z);
            const alongDir = rel.dot(dir);
            const rx = Math.abs(rel.dot(right));
            const ry = Math.abs(rel.dot(camUp));
            needed = Math.max(needed, rx / tanH + alongDir, ry / tanVUsable + alongDir);
          }
        }
      }
      return needed;
    }

    /**
     * Compute exact camera position & target from actual 3D bounding box + canvas aspect ratio
     * so 100% of the horizontal board (Type-C ports on left to RF antenna on right) fits cleanly.
     */
    setCameraPreset(preset, instant = false) {
      if (!this.camera || !this.controls) return;
      this.viewPreset = preset;
      this.cardEl.querySelectorAll("[data-3d-preset]").forEach((b) => {
        b.classList.toggle("active", b.getAttribute("data-3d-preset") === preset);
      });

      const h = Math.max(180, this.canvasHostEl.clientHeight || 380);
      const w = Math.max(300, this.canvasHostEl.clientWidth || 720);
      const aspect = w / h;
      // Reserve bottom HUD strip and top callout headroom
      const usableV = Math.max(0.64, (h - 52) / h);
      const vHalf = THREE.MathUtils.degToRad(this.camera.fov * 0.5);
      const tanV = Math.tan(vHalf);
      const tanH = tanV * aspect;
      const tanVUsable = tanV * usableV;

      const center = this.modelBounds.getCenter(new THREE.Vector3());
      const hasActiveCallouts =
        this.showLabels &&
        this.pinRecords.some((r) => !r.labelEl.classList.contains("hidden"));
      const padZ = hasActiveCallouts
        ? preset === "top" || preset === "bottom"
          ? 0.18
          : 0.13
        : 0.06;

      if (this.gridHelper) {
        this.gridHelper.visible = preset !== "bottom";
      }

      let dir;
      const targetVec = center.clone();

      if (preset === "top") {
        targetVec.z += hasActiveCallouts ? -0.03 : 0.015;
        dir = new THREE.Vector3(0, 1, 0.012).normalize();
      } else if (preset === "bottom") {
        targetVec.z += hasActiveCallouts ? -0.04 : -0.015;
        dir = new THREE.Vector3(0, -1, 0.012).normalize();
      } else if (preset === "side") {
        targetVec.y -= 0.01;
        dir = new THREE.Vector3(-0.08, 0.24, 0.967).normalize();
      } else {
        // Horizontal 3D perspective: board stays laid out left-to-right while revealing 3D pins & connectors
        targetVec.y -= 0.015;
        targetVec.z += 0.015;
        dir = new THREE.Vector3(-0.09, 0.78, 0.62).normalize();
      }

      const dist = this._computeFrustumDistance(dir, targetVec, tanH, tanVUsable, 0.05, padZ) * 1.07;
      const posVec = targetVec.clone().add(dir.multiplyScalar(dist));

      if (instant) {
        this.camera.position.copy(posVec);
        this.controls.target.copy(targetVec);
        this.controls.update();
        this.cameraLerp = null;
      } else {
        this.cameraLerp = { pos: posVec, target: targetVec };
      }
    }

    unmount() {
      if (this.fullscreen) {
        this.toggleFullscreen(false);
      }
      if (this.cardEl.parentElement) {
        this.cardEl.remove();
      }
    }

    async mountInto(hostEl, ev) {
      if (!hostEl || !ev?.board) return;
      const metaMap = await this._ensureMetaLoaded();
      const boardId = ev.board.board;
      const bMeta = metaMap[boardId];
      if (!bMeta) {
        this.unmount();
        return;
      }

      if (this.cardEl.parentElement !== hostEl) {
        hostEl.appendChild(this.cardEl);
        requestAnimationFrame(() => this._handleResize());
      }
      this.lastEv = ev;
      this._ensureThreeInitialized();
      if (!this.renderer) return;

      this.titleEl.textContent = bMeta.title;
      if (bMeta.dimensions_mm) {
        this.subBadgeEl.textContent = `${bMeta.dimensions_mm.width} × ${bMeta.dimensions_mm.length} mm · ${bMeta.pins.length}-Pin`;
      }
      this.fsBoardSwitchEl.querySelectorAll("[data-fs-board]").forEach((b) => {
        b.classList.toggle("active", b.getAttribute("data-fs-board") === boardId);
      });

      if (this.currentBoardId !== boardId) {
        this.currentBoardId = boardId;
        await this._loadBoardScene(boardId, bMeta);
        this._syncPinStates(ev);
        this._recomputeModelBounds();
        this._handleResize();
        this.setCameraPreset("iso", true);
        return;
      }

      this._syncPinStates(ev);
    }

    async _loadBoardScene(boardId, bMeta) {
      this.loadingEl.classList.remove("hidden");
      try {
        let gltfScene = this.gltfCache.get(boardId);
        if (!gltfScene) {
          const loader = new GLTFLoader();
          const gltf = await loader.loadAsync(bMeta.model_url);
          gltfScene = gltf.scene;
          this.gltfCache.set(boardId, gltfScene);
        }

        while (this.boardRoot.children.length > 0) {
          this.boardRoot.remove(this.boardRoot.children[0]);
        }
        this.boardRoot.rotation.set(0, BASE_ROTATION_Y, 0);
        this.labelsLayerEl.innerHTML = "";
        this.pinRecords = [];

        this.gridHelper.position.y = -0.15;
        const pcbClone = gltfScene.clone(true);
        this.boardRoot.add(pcbClone);
        this._buildDevKitInteractivePins(bMeta);
        this._resetHudText();
      } finally {
        if (this.currentBoardId === boardId) {
          this.loadingEl.classList.add("hidden");
        }
      }
    }

    _buildDevKitInteractivePins(bMeta) {
      const collarGeo = new THREE.BoxGeometry(0.046, 0.042, 0.046);
      const collarMat = new THREE.MeshStandardMaterial({
        color: 0x111827,
        roughness: 0.75,
        metalness: 0.05,
      });
      const postGeo = new THREE.BoxGeometry(0.014, 1.0, 0.014);
      const ringGeo = new THREE.RingGeometry(0.013, 0.026, 24);
      ringGeo.rotateX(-Math.PI / 2);
      const hitGeo = new THREE.CylinderGeometry(0.025, 0.025, 0.22, 10);
      const hitMat = new THREE.MeshBasicMaterial({ visible: false });

      for (const p of bMeta.pins) {
        const [px, py, pz] = p.pos;

        const collar = new THREE.Mesh(collarGeo, collarMat);
        collar.position.set(px, py - 0.056, pz);
        this.boardRoot.add(collar);

        const postMat = new THREE.MeshStandardMaterial({
          color: 0xd4af37,
          emissive: 0x000000,
          emissiveIntensity: 0.35,
          metalness: 0.86,
          roughness: 0.22,
        });
        const postMesh = new THREE.Mesh(postGeo, postMat);
        postMesh.scale.y = 0.14;
        postMesh.position.set(px, py - 0.02, pz);
        this.boardRoot.add(postMesh);

        const ringMat = new THREE.MeshBasicMaterial({
          color: 0x38bdf8,
          side: THREE.DoubleSide,
          transparent: true,
          opacity: 0.85,
        });
        const ringMesh = new THREE.Mesh(ringGeo, ringMat);
        ringMesh.position.set(px, py + 0.0025, pz);
        this.boardRoot.add(ringMesh);

        const hitMesh = new THREE.Mesh(hitGeo, hitMat);
        hitMesh.position.set(px, py + 0.01, pz);
        this.boardRoot.add(hitMesh);

        const labelEl = document.createElement("div");
        labelEl.className = "pin3d-callout hidden";
        this.labelsLayerEl.appendChild(labelEl);

        const rec = {
          meta: p,
          postMesh,
          ringMesh,
          hitMesh,
          postMat,
          ringMat,
          labelEl,
          stateKey: p.gpio === null ? (p.label.includes("V") ? "power" : "gnd") : "free",
          owners: [],
          note: "",
        };
        hitMesh.userData.pinRecord = rec;
        this.pinRecords.push(rec);
      }
    }

    _syncPinStates(ev) {
      if (!ev?.peripherals) return;
      const matrixMap = new Map();
      for (const cell of ev.peripherals.pin_matrix || []) {
        matrixMap.set(Number(cell.pin), cell);
      }

      for (const rec of this.pinRecords) {
        const gpio = rec.meta.gpio;
        if (gpio === null) {
          rec.stateKey = rec.meta.label.includes("V") ? "power" : "gnd";
          rec.owners = [rec.meta.label];
          rec.note = rec.stateKey === "power" ? "板载电源轨引脚" : "公共参考地 / 复位引脚";
        } else {
          const cell = matrixMap.get(gpio);
          rec.stateKey = cell ? cell.state : "free";
          rec.owners = cell ? cell.owners : [];
          rec.note = cell ? cell.note : "";
        }

        const style = STATE_COLORS[rec.stateKey] || STATE_COLORS.free;
        const isExtHi =
          this.externalHighlightGpio !== null && rec.meta.gpio === this.externalHighlightGpio;
        const isHov = this.hoveredPinRecord === rec;

        if (isExtHi || isHov) {
          rec.postMat.color.setHex(0xfef08a);
          rec.postMat.emissive.setHex(0xfacc15);
          rec.postMat.emissiveIntensity = 0.95;
          rec.ringMat.color.setHex(0xfacc15);
          rec.ringMat.opacity = 1.0;
          rec.ringMesh.scale.setScalar(1.45);
        } else {
          rec.postMat.color.setHex(style.hex);
          rec.postMat.emissive.setHex(style.emissive);
          rec.postMat.emissiveIntensity =
            rec.stateKey === "custom" || rec.stateKey === "conflict" ? 0.75 : 0.25;
          rec.ringMat.color.setHex(style.hex);
          rec.ringMat.opacity = rec.stateKey === "free" || rec.stateKey === "gnd" ? 0.32 : 0.92;
          rec.ringMesh.scale.setScalar(
            rec.stateKey === "custom" || rec.stateKey === "conflict" ? 1.25 : 1.0
          );
        }

        const topHeight = style.height + (isExtHi || isHov ? 0.035 : 0);
        const totalLen = topHeight + 0.09;
        rec.postMesh.scale.y = totalLen;
        rec.postMesh.position.y = rec.meta.pos[1] + (topHeight - 0.09) * 0.5;

        const showBadge =
          rec.stateKey === "custom" || rec.stateKey === "conflict" || isExtHi || isHov;
        if (showBadge) {
          const shortOwner = (rec.owners[0] || rec.meta.label)
            .replace("板载:", "")
            .replace(/\s*\(source_id=\d+\)/, "");
          rec.labelEl.textContent =
            rec.meta.gpio !== null ? `IO${rec.meta.gpio} · ${shortOwner}` : rec.meta.label;
          rec.labelEl.className = `pin3d-callout state-${rec.stateKey}${isExtHi || isHov ? " is-focus" : ""}`;
        } else {
          rec.labelEl.className = "pin3d-callout hidden";
        }
      }
    }

    highlightGpio(gpioNum) {
      const next = gpioNum === null || gpioNum === undefined ? null : Number(gpioNum);
      if (this.externalHighlightGpio === next) return;
      this.externalHighlightGpio = next;
      if (this.lastEv) this._syncPinStates(this.lastEv);
      if (next !== null) {
        const match = this.pinRecords.find((r) => r.meta.gpio === next);
        if (match) this._updateHudForPin(match);
      } else if (!this.hoveredPinRecord) {
        this._resetHudText();
      }
    }

    _raycastPins() {
      if (!this.camera || this.pinRecords.length === 0) return;
      this.raycaster.setFromCamera(this.pointerNdc, this.camera);
      const hits = this.raycaster.intersectObjects(
        this.pinRecords.map((r) => r.hitMesh),
        false
      );
      const hitRec = hits.length > 0 ? hits[0].object.userData.pinRecord : null;
      this._setHoveredPin(hitRec);
    }

    _setHoveredPin(rec) {
      if (this.hoveredPinRecord === rec) return;
      this.hoveredPinRecord = rec;
      if (this.lastEv) this._syncPinStates(this.lastEv);
      if (rec) {
        this._updateHudForPin(rec);
        this.renderer.domElement.style.cursor = "pointer";
      } else {
        this.renderer.domElement.style.cursor = "grab";
        this._resetHudText();
      }
    }

    _updateHudForPin(rec) {
      const sideZh = rec.meta.side === "left" ? "上侧排针" : "下侧排针";
      const style = STATE_COLORS[rec.stateKey] || STATE_COLORS.free;
      const ownerStr = rec.owners.length > 0 ? rec.owners.join(" / ") : "未占用";
      const noteStr = rec.note ? ` · ${rec.note}` : "";
      this.hudInfoEl.innerHTML = `
        <span>📌 <strong>${sideZh} #${rec.meta.header_index}</strong> · 丝印 <code>${rec.meta.label}</code></span>
        <span class="pin3d-hud-sep">|</span>
        <span>状态: <strong style="color:#7dd3fc">${style.tag}</strong> (${ownerStr})${noteStr}</span>
      `;
    }

    _resetHudText() {
      this.hudInfoEl.innerHTML = `<span class="muted">🖱️ 左键旋转 · 右键平移 · 滚轮缩放 · 双击画布或点「⛶ 全窗视角」放大检视 · 底部边框可拖拽调节高度</span>`;
    }

    _updateProjectedLabels() {
      if (!this.showLabels || !this.camera || !this.canvasHostEl || this.pinRecords.length === 0) {
        return;
      }
      const w = this.canvasHostEl.clientWidth;
      const h = this.canvasHostEl.clientHeight;
      if (w < 20 || h < 20) return;

      const tmpV = new THREE.Vector3();
      const centerProj = this.modelBounds.getCenter(new THREE.Vector3()).project(this.camera);
      const boardMidY = (-centerProj.y * 0.5 + 0.5) * h;

      const topItems = [];
      const bottomItems = [];

      for (const rec of this.pinRecords) {
        if (rec.labelEl.classList.contains("hidden")) continue;
        const yLift = this.viewPreset === "bottom" ? -0.1 : 0.13;
        tmpV.set(rec.meta.pos[0], rec.meta.pos[1] + yLift, rec.meta.pos[2]);
        if (this.boardRoot) {
          tmpV.applyMatrix4(this.boardRoot.matrixWorld);
        }
        tmpV.project(this.camera);
        if (tmpV.z > 1 || tmpV.z < -1) {
          rec.labelEl.style.opacity = "0";
          continue;
        }
        const rawX = (tmpV.x * 0.5 + 0.5) * w;
        const rawY = (-tmpV.y * 0.5 + 0.5) * h;
        const pillW = Math.max(82, rec.labelEl.offsetWidth || rec.labelEl.textContent.length * 7.2 + 18);
        const sx = Math.min(w - pillW * 0.5 - 8, Math.max(pillW * 0.5 + 8, rawX));
        const isUpperRow = rawY <= boardMidY;
        if (isUpperRow) {
          topItems.push({ rec, sx, sy: rawY - 10, pillW });
        } else {
          bottomItems.push({ rec, sx, sy: rawY + 14, pillW });
        }
      }

      // Multi-tier horizontal shelf de-overlap above top pin row
      topItems.sort((a, b) => a.sx - b.sx);
      const topTiers = [];
      for (const item of topItems) {
        const leftEdge = item.sx - item.pillW * 0.5;
        let tier = 0;
        while (tier < topTiers.length && leftEdge < topTiers[tier] + 6) {
          tier++;
        }
        topTiers[tier] = item.sx + item.pillW * 0.5;
        const finalY = Math.max(24, item.sy - tier * 23);
        item.rec.labelEl.style.opacity = "1";
        item.rec.labelEl.style.transform = `translate(-50%, -100%) translate(${item.sx.toFixed(1)}px, ${finalY.toFixed(1)}px)`;
      }

      // Multi-tier horizontal shelf de-overlap below bottom pin row
      bottomItems.sort((a, b) => a.sx - b.sx);
      const bottomTiers = [];
      const maxBottomY = h - 62;
      for (const item of bottomItems) {
        const leftEdge = item.sx - item.pillW * 0.5;
        let tier = 0;
        while (tier < bottomTiers.length && leftEdge < bottomTiers[tier] + 6) {
          tier++;
        }
        bottomTiers[tier] = item.sx + item.pillW * 0.5;
        const finalY = Math.min(maxBottomY, item.sy + tier * 23);
        item.rec.labelEl.style.opacity = "1";
        item.rec.labelEl.style.transform = `translate(-50%, 0%) translate(${item.sx.toFixed(1)}px, ${finalY.toFixed(1)}px)`;
      }
    }

    _startLoop() {
      const tick = (now) => {
        this.rafId = requestAnimationFrame(tick);
        if (this.collapsed || !this.renderer || !this.scene || !this.camera) return;
        if (!this.cardEl.isConnected || this.canvasHostEl.clientWidth === 0) return;

        if (this.cameraLerp && this.controls) {
          this.camera.position.lerp(this.cameraLerp.pos, 0.14);
          this.controls.target.lerp(this.cameraLerp.target, 0.14);
          if (
            this.camera.position.distanceTo(this.cameraLerp.pos) < 0.004 &&
            this.controls.target.distanceTo(this.cameraLerp.target) < 0.004
          ) {
            this.camera.position.copy(this.cameraLerp.pos);
            this.controls.target.copy(this.cameraLerp.target);
            this.cameraLerp = null;
          }
        }

        if (this.autoSpin && this.boardRoot) {
          this.boardRoot.rotation.y += 0.006;
        }

        const pulse = this.reducedMotion ? 0.75 : 0.55 + 0.45 * Math.sin(now * 0.009);
        for (const rec of this.pinRecords) {
          if (rec.stateKey === "conflict") {
            rec.postMat.emissiveIntensity = 0.45 + 0.8 * pulse;
            rec.ringMesh.scale.setScalar(1.15 + 0.35 * pulse);
          }
        }

        this.controls?.update();
        this.renderer.render(this.scene, this.camera);
        this._updateProjectedLabels();
      };
      this.rafId = requestAnimationFrame(tick);
    }
  }

  window.RodakBoard3D = new Board3DController();
  window.dispatchEvent(new CustomEvent("rodak-board3d-ready"));
})();
