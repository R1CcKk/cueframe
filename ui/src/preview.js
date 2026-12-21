// Cueframe UI Controller — works both standalone (file://) and live via C++20 127.0.0.1 WebSocket.
// Orchestrates CueframeChartEngine (dynamic scaling curves & bars), CueframeCameraEngine (GPU pan/zoom
// & hardware dataflow arrows), and Linked Cross-Highlights (Code <-> Chart).
// Strictly uses safe DOM creation (textContent / createElementNS) with zero inline styles for CSP.

const FALLBACK_DECK = {
  schema_version: "1.0",
  id: "hpc-allreduce-scaling",
  title: "Multi-Node GPU Strong Scaling & AllReduce Overlap",
  theme: "studio-dark",
  language: "en",
  slides: [
    {
      id: "slide-01-scaling",
      title: "Strong Scaling Efficiency (1 to 128 A100 GPUs)",
      layout: "split-2",
      elements: [
        {
          id: "code-nccl-step",
          type: "code",
          lang: "cpp",
          source:
            "void train_step_distributed(Tensor& grad, ncclComm_t comm) {\n" +
            "  // 1. Local FP16 Tensor Core GEMM inside NVLink node\n" +
            "  launch_fp16_gemm_buckets(grad, compute_stream);\n\n" +
            "  // 2. Blocking global ring barrier stalls across InfiniBand\n" +
            "  ncclAllReduce(grad.ptr, grad.ptr, grad.n, ncclHalf, ncclSum, comm, compute_stream);\n" +
            "  cudaStreamSynchronize(compute_stream);\n\n" +
            "  // 3. Async bucketed overlap hides IB latency behind backward pass\n" +
            "  for (auto& b : grad.buckets()) {\n" +
            "    ncclAllReduce(b.ptr, b.ptr, b.n, ncclHalf, ncclSum, comm, comm_stream);\n" +
            "  }\n" +
            "}",
          targets: [
            {
              id: "code-nvlink-gemm",
              label: "Local NVLink GEMM",
              triggers: ["tensor core gemm", "nvlink node", "local compute"],
              transition: { action: "spotlight", lines: [2, 3], zoom: 1.08 },
            },
            {
              id: "code-blocking-barrier",
              label: "Blocking Ring Barrier",
              triggers: ["blocking ring", "cudaStreamSynchronize", "stalls across infiniband"],
              transition: { action: "spotlight", lines: [5, 7], zoom: 1.12 },
            },
            {
              id: "code-async-overlap",
              label: "Async Stream Overlap",
              triggers: ["async bucketed", "comm_stream", "overlap hides"],
              transition: { action: "spotlight", lines: [9, 12], zoom: 1.12 },
            },
          ],
        },
        {
          id: "chart-strong-scaling",
          type: "chart",
          chart_kind: "line_scaling",
          x_column: "gpus",
          x_label: "A100 GPUs (8x per NVLink Node)",
          y_label: "Throughput (TFLOP/s)",
          ideal_column: "ideal_tflops",
          series_columns: [
            { id: "blocking_allreduce", label: "Blocking Ring", tone: "accent" },
            { id: "overlap_pipelined", label: "Async Pipelined", tone: "ok" },
          ],
          targets: [
            {
              id: "chart-linear-flow",
              label: "1->16 Linear Flow",
              triggers: ["up to sixteen gpus", "linear scaling regime"],
              transition: {
                action: "trace_segment",
                series: "blocking_allreduce",
                x_range: ["1", "16"],
                linked_targets: ["code-nvlink-gemm"],
                duration_ms: 480,
              },
            },
            {
              id: "chart-ib-knee",
              label: "32->128 IB Saturation Knee",
              triggers: ["infiniband knee", "sixty four gpus bottleneck", "scaling drops"],
              transition: {
                action: "callout_delta",
                series: "blocking_allreduce",
                x_range: ["16", "128"],
                callout_x: "64",
                linked_targets: ["code-blocking-barrier"],
                duration_ms: 520,
              },
            },
            {
              id: "chart-overlap-recovery",
              label: "128-GPU Async Gain",
              triggers: ["pipelined overlap recovery", "one hundred twenty eight gpus"],
              transition: {
                action: "isolate_series",
                series: "overlap_pipelined",
                callout_x: "128",
                linked_targets: ["code-async-overlap"],
                duration_ms: 420,
              },
            },
          ],
        },
      ],
    },
  ],
};

let deck = FALLBACK_DECK;
let activeSlideId = FALLBACK_DECK.slides[0].id;
let activeTargetId = null;
let activeConfidence = null;
let isFrozen = false;
let isAutoAdvanceEnabled = true;
let isPresenting = false;
let hasReceivedInitialSync = false;
let currentMode = "edit";
let openHubOnConnect = false;
let slideJumpActive = false;
let slideJumpBuffer = "";
let slideJumpTimeout = null;
let stageTheme = "studio-dark";
let ws = null;
let isConnected = false;
let sessionTokenValue = "";
let studioEditor = null;
const csvTableCache = new Map();
let elementControllers = [];

// DOM references
const workspaceEl = document.getElementById("workspace");
const slideFrameEl = document.getElementById("slide-frame");
const slideGridEl = document.getElementById("slide-grid");
const slideTitleEl = document.getElementById("slide-title");
const slideIndexEl = document.getElementById("slide-index");
const slidesListEl = document.getElementById("slides-list");
const slidesCountLabelEl = document.getElementById("slides-count-label");
const targetPillsEl = document.getElementById("target-pills");
const deckLabelEl = document.getElementById("deck-label");
const deckFooterEl = document.getElementById("deck-footer-title");
const connBadgeEl = document.getElementById("conn-badge");
const vuMeterEl = document.getElementById("vu-meter");
const latencyLabelEl = document.getElementById("latency-label");
const statusDotEl = document.getElementById("status-dot");
const statusTextEl = document.getElementById("status-text");
const inspIdEl = document.getElementById("insp-id");
const inspRangeEl = document.getElementById("insp-range");
const inspTriggersEl = document.getElementById("insp-triggers");
const inspTransitionEl = document.getElementById("insp-transition");
const inspTranscriptEl = document.getElementById("insp-transcript");
const activeFooterEl = document.getElementById("active-footer");
const preflightScoreEl = document.getElementById("preflight-score");
const preflightDiagEl = document.getElementById("preflight-diag");
const asrEngineLabelEl = document.getElementById("asr-engine-label");
const calibrateBtnEl = document.getElementById("calibrate-btn");
let calibState = "idle"; // "idle" | "armed" | "learned"
let calibResetTimer = null;

function refreshCalibrateButton(label) {
  calibrateBtnEl.classList.remove("is-armed", "is-learned", "is-disabled");
  if (calibState === "armed") {
    calibrateBtnEl.classList.add("is-armed");
    calibrateBtnEl.textContent = "Listening — Click to Cancel (Esc)";
    return;
  }
  if (calibState === "learned") {
    calibrateBtnEl.classList.add("is-learned");
    calibrateBtnEl.textContent = label || "Learned";
    return;
  }
  if (!isConnected || !activeTargetId) {
    calibrateBtnEl.classList.add("is-disabled");
  }
  calibrateBtnEl.textContent = "Calibrate Voice for Selected Cue (C)";
}

function cancelCalibration() {
  if (calibState !== "armed") {
    return;
  }
  calibState = "idle";
  refreshCalibrateButton();
  inspTranscriptEl.textContent = "Calibration cancelled.";
  sendCommand({ type: "cancel_calibration" });
}

function startCalibration() {
  if (calibState === "armed") {
    cancelCalibration();
    return;
  }
  if (!isConnected || !activeTargetId) {
    return;
  }
  if (studioEditor && typeof studioEditor.syncLiveDeck === "function") {
    studioEditor.syncLiveDeck(true).then(() => {
      sendCommand({ type: "calibrate_target", target_id: activeTargetId });
    });
  } else {
    sendCommand({ type: "calibrate_target", target_id: activeTargetId });
  }
}

function settleCalibration(nextState, label) {
  calibState = nextState;
  refreshCalibrateButton(label);
  if (calibResetTimer !== null) {
    clearTimeout(calibResetTimer);
  }
  calibResetTimer = setTimeout(() => {
    calibState = "idle";
    calibResetTimer = null;
    refreshCalibrateButton();
  }, 2600);
}

function getActiveSlide() {
  return deck.slides.find((s) => s.id === activeSlideId) || deck.slides[0];
}

function getSlideTargetsFlat(slide) {
  const list = [];
  slide.elements.forEach((el) => {
    (el.targets || []).forEach((t) => {
      list.push({ target: t, element: el });
    });
  });
  return list;
}

function formatVu(rms) {
  const norm = Math.min(1, rms * 16);
  const filled = Math.round(norm * 8);
  let s = "MIC [";
  for (let i = 0; i < 8; i += 1) {
    s += i < filled ? "#" : ".";
  }
  return s + "]";
}

function formatScope(t) {
  const tr = t.transition || {};
  const base = [];
  if (tr.lines) {
    base.push(`Lines ${tr.lines[0]}–${tr.lines[1]}`);
  }
  if (tr.x_range) {
    base.push(`Domain [${tr.x_range[0]} -> ${tr.x_range[1]}]`);
  }
  if (tr.series) {
    base.push(`Series ${tr.series}`);
  }
  if (tr.callout_x) {
    base.push(`Knee @${tr.callout_x}`);
  }
  if (Array.isArray(tr.waypoints) && tr.waypoints.length >= 2) {
    base.push(`Dataflow (${tr.waypoints.length} pts)`);
  }
  if (tr.region) {
    const r = tr.region;
    base.push(`Rect (${r.x.toFixed(2)}, ${r.y.toFixed(2)}, ${r.w.toFixed(2)}, ${r.h.toFixed(2)})`);
  }
  if (Array.isArray(tr.linked_targets) && tr.linked_targets.length > 0) {
    base.push(`+Link[${tr.linked_targets.join(", ")}]`);
  }
  return base.length > 0 ? base.join(" · ") : "Element";
}

function sendCommand(payload) {
  if (ws && ws.readyState === WebSocket.OPEN) {
    ws.send(JSON.stringify({ v: 1, ...payload }));
  }
}

function fetchCsvTable(assetPath, callback) {
  if (!assetPath || !isConnected) {
    return;
  }
  if (csvTableCache.has(assetPath)) {
    callback(csvTableCache.get(assetPath));
    return;
  }
  fetch(`/deck-asset/${assetPath}`)
    .then((r) => (r.ok ? r.text() : Promise.reject()))
    .then((txt) => {
      const parsed = window.CueframeChartEngine.parseCsvTable(txt);
      if (parsed) {
        csvTableCache.set(assetPath, parsed);
        callback(parsed);
        updateFocusClasses();
      }
    })
    .catch(() => {});
}

function buildCodeCard(el) {
  const card = document.createElement("div");
  card.className = "code-card";
  card.setAttribute("data-element-card", el.id);

  const tag = document.createElement("div");
  tag.className = "card-tag";
  tag.textContent = el.lang ? `CODE · ${el.lang.toUpperCase()}` : "SOURCE CODE";
  card.appendChild(tag);

  const lines = (el.source || "").split("\n");
  const targets = el.targets || [];

  let lineNo = 1;
  while (lineNo <= lines.length) {
    const matchingTarget = targets.find(
      (t) =>
        t.transition &&
        t.transition.lines &&
        lineNo >= t.transition.lines[0] &&
        lineNo <= t.transition.lines[1]
    );

    const group = document.createElement("div");
    if (matchingTarget) {
      group.className = "code-group";
      group.setAttribute("data-target-el", matchingTarget.id);
      group.addEventListener("click", () => triggerManualFocus(matchingTarget.id));

      const endLine = Math.min(lines.length, matchingTarget.transition.lines[1]);
      for (let l = lineNo; l <= endLine; l += 1) {
        const row = document.createElement("div");
        const ln = document.createElement("span");
        ln.className = "ln";
        ln.textContent = String(l).padStart(2, "0");
        row.appendChild(ln);
        row.appendChild(document.createTextNode(lines[l - 1]));
        group.appendChild(row);
      }
      lineNo = endLine + 1;
    } else {
      group.className = "code-group is-plain";
      const row = document.createElement("div");
      const ln = document.createElement("span");
      ln.className = "ln";
      ln.textContent = String(lineNo).padStart(2, "0");
      row.appendChild(ln);
      row.appendChild(document.createTextNode(lines[lineNo - 1]));
      group.appendChild(row);
      lineNo += 1;
    }
    card.appendChild(group);
  }
  return card;
}

function switchSlideByOffset(delta) {
  if (!deck.slides || deck.slides.length <= 1) {
    return;
  }
  const curIdx = Math.max(
    0,
    deck.slides.findIndex((s) => s.id === activeSlideId)
  );
  const nextIdx = (curIdx + delta + deck.slides.length) % deck.slides.length;
  const nextSlide = deck.slides[nextIdx];
  activeSlideId = nextSlide.id;
  activeTargetId = null;
  activeConfidence = null;
  rebuildSlideDom();
  if (studioEditor && studioEditor.isDirty() && typeof studioEditor.syncLiveDeck === "function") {
    studioEditor.syncLiveDeck(true).then(() => {
      sendCommand({ type: "load_slide", slide_id: nextSlide.id });
    });
  } else {
    sendCommand({ type: "load_slide", slide_id: nextSlide.id });
  }
}

function friendlyActionLabel(action) {
  switch (action) {
    case "zoom":
      return "Zoom";
    case "multi_focus":
      return "Multi";
    case "reveal_curtain":
      return "Reveal";
    case "term_highlight":
      return "Term";
    case "node_pulse":
      return "Pulse";
    case "flow_path":
      return "Flow";
    case "spotlight":
      return "Focus";
    case "trace_segment":
      return "Build";
    case "callout_delta":
      return "Highlight";
    case "threshold_line":
      return "Line";
    case "delta_bracket":
      return "Delta";
    case "isolate_series":
      return "Wave";
    case "next_slide":
      return "Next";
    default:
      return action || "Cue";
  }
}

function rebuildSlideDom() {
  const slide = getActiveSlide();
  if (deckLabelEl) {
    deckLabelEl.textContent = deck.title || deck.id;
  }
  deckFooterEl.textContent = deck.title.toUpperCase();
  slideTitleEl.textContent = slide.title;

  // Original imported slides (PPTX / PDF) fill the entire 16:9 stage edge-to-edge
  // with zero Cueframe header/footer/card chrome so original graphics stay 100% intact.
  const isOriginalSlide =
    Array.isArray(slide.elements) &&
    slide.elements.length === 1 &&
    (slide.elements[0].type === "pdf_hotspot" || slide.elements[0].type === "diagram_hotspot") &&
    Boolean(slide.elements[0].asset_path);
  slideFrameEl.classList.toggle("is-original-slide", isOriginalSlide);

  const sIdx = deck.slides.findIndex((s) => s.id === slide.id);
  slideIndexEl.textContent = `${String(sIdx + 1).padStart(2, "0")} / ${String(
    deck.slides.length
  ).padStart(2, "0")}`;
  if (slidesCountLabelEl) {
    slidesCountLabelEl.textContent = `SLIDES (${deck.slides.length})`;
  }
  slideGridEl.setAttribute("data-layout", slide.layout || "single");

  // Rebuild left scrollable slide navigator with live slide thumbnails for PDF/PPTX slides
  slidesListEl.textContent = "";
  deck.slides.forEach((s, idx) => {
    const btn = document.createElement("button");
    btn.type = "button";
    btn.className = s.id === slide.id ? "slide-thumb is-active" : "slide-thumb";

    const pdfEl = (s.elements || []).find(
      (e) => (e.type === "pdf_hotspot" || e.type === "diagram_hotspot") && e.asset_path
    );
    if (pdfEl && isConnected) {
      const thumbWrap = document.createElement("div");
      thumbWrap.className = "slide-thumb-preview";
      const thumbImg = document.createElement("img");
      thumbImg.className = "slide-thumb-img";
      thumbImg.setAttribute("loading", "lazy");
      thumbImg.setAttribute("alt", s.title || `Slide ${idx + 1}`);
      thumbImg.setAttribute(
        "src",
        `/deck-pdf-page?asset=${encodeURIComponent(pdfEl.asset_path)}&page=${Math.max(
          1,
          Number(pdfEl.page) || 1
        )}&w=420`
      );
      thumbWrap.appendChild(thumbImg);
      btn.appendChild(thumbWrap);
    }

    const meta = document.createElement("div");
    meta.className = "slide-thumb-meta";
    const num = document.createElement("span");
    num.className = "slide-thumb-num mono";
    num.textContent = String(idx + 1).padStart(2, "0");
    const name = document.createElement("span");
    name.className = "slide-thumb-title";
    name.textContent = s.title || `Slide ${idx + 1}`;
    meta.appendChild(num);
    meta.appendChild(name);
    btn.appendChild(meta);

    btn.addEventListener("click", () => {
      activeSlideId = s.id;
      activeTargetId = null;
      activeConfidence = null;
      rebuildSlideDom();
      if (studioEditor && studioEditor.isDirty() && typeof studioEditor.syncLiveDeck === "function") {
        studioEditor.syncLiveDeck(true);
      } else {
        sendCommand({ type: "load_slide", slide_id: s.id });
      }
    });
    slidesListEl.appendChild(btn);
  });

  // Rebuild center elements & bind dynamic visual engines
  slideGridEl.textContent = "";
  elementControllers = [];
  slide.elements.forEach((el) => {
    if (el.type === "code") {
      slideGridEl.appendChild(buildCodeCard(el));
    } else if (el.type === "chart") {
      const built = window.CueframeChartEngine.buildChartElement(el, {
        onTargetClick: triggerManualFocus,
        fetchCsvTable,
      });
      slideGridEl.appendChild(built.card);
      elementControllers.push(built.controller);
    } else if (el.type === "pdf_hotspot" || el.type === "diagram_hotspot") {
      const built = window.CueframeCameraEngine.buildPdfStageElement(el, {
        isConnected,
        onTargetClick: triggerManualFocus,
        getEditTool: () => (studioEditor ? studioEditor.getEditTool() : "select"),
        onCreateBoxRegion: (elId, reg, tool) =>
          studioEditor && studioEditor.onCreateBoxRegion(elId, reg, tool),
        onCreateMultiFocus: (elId, regs) =>
          studioEditor && studioEditor.onCreateMultiFocus(elId, regs),
        onMultiFocusProgress: (n) =>
          studioEditor && studioEditor.onMultiFocusProgress(n),
        onCreateFlowPath: (elId, wps) => studioEditor && studioEditor.onCreateFlowPath(elId, wps),
        onFlowPathProgress: (n) => studioEditor && studioEditor.onFlowPathProgress(n),
        onPickSlideColor: (hex, tool) => studioEditor && studioEditor.onPickSlideColor(hex, tool),
      });
      slideGridEl.appendChild(built.card);
      elementControllers.push(built.controller);
    }
  });

  // Rebuild right voice-cue pills (or helpful empty-state prompt on freshly imported slides)
  targetPillsEl.textContent = "";
  const flat = getSlideTargetsFlat(slide);
  if (flat.length === 0) {
    const empty = document.createElement("div");
    empty.className = "empty-cues-hint";
    empty.textContent = isOriginalSlide
      ? "No cues on this slide yet. Click '+ Zoom Box' to draw a focus area, or 'Auto-Detect M2'."
      : "No cues on this slide yet. Click '+ Add Cue' above.";
    targetPillsEl.appendChild(empty);
  } else {
    flat.forEach((entry, idx) => {
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = "target-pill";
      btn.setAttribute("data-pill", entry.target.id);

      const left = document.createElement("span");
      left.className = "pill-name";
      left.textContent = `${idx + 1}. ${entry.target.label}`;
      const right = document.createElement("span");
      right.className = "pill-badge mono";
      right.textContent = friendlyActionLabel(entry.target.transition.action);
      btn.appendChild(left);
      btn.appendChild(right);

      btn.addEventListener("click", () => triggerManualFocus(entry.target.id));
      targetPillsEl.appendChild(btn);
    });
  }

  updateFocusClasses();
}

function updateFocusClasses() {
  workspaceEl.setAttribute("data-mode", currentMode);
  const ribbonEl = document.getElementById("app-ribbon");
  if (ribbonEl) {
    ribbonEl.classList.toggle("is-hidden", currentMode !== "edit");
  }
  slideFrameEl.setAttribute("data-stage-theme", stageTheme);

  document.querySelectorAll("[data-mode-btn]").forEach((btn) => {
    btn.classList.toggle("is-active", btn.getAttribute("data-mode-btn") === currentMode);
  });

  const themeLabelEl = document.getElementById("theme-toggle-label");
  if (themeLabelEl) {
    themeLabelEl.textContent = stageTheme === "studio-dark" ? "Dark Stage" : "Paper Stage";
  }

  statusDotEl.classList.toggle("is-frozen", isFrozen);
  statusTextEl.textContent = isFrozen ? "FROZEN" : "LIVE";
  const freezeBtn = document.getElementById("freeze-toggle");
  if (freezeBtn) {
    freezeBtn.classList.toggle("is-active", !isFrozen);
  }
  slideFrameEl.classList.toggle("has-focus", activeTargetId !== null);

  const slide = getActiveSlide();
  const flat = getSlideTargetsFlat(slide);
  const found = flat.find((e) => e.target.id === activeTargetId);
  const activeTargetObj = found ? found.target : null;
  const linkedSet = new Set(
    activeTargetObj &&
      activeTargetObj.transition &&
      Array.isArray(activeTargetObj.transition.linked_targets)
      ? activeTargetObj.transition.linked_targets
      : []
  );

  // Handle Next Slide transition action automatically if triggered by voice
  if (activeTargetObj && activeTargetObj.transition.action === "next_slide") {
    switchSlideByOffset(1);
    return;
  }

  // Stage card choreography: elevate active card, coordinate linked card, softly recede unrelated cards
  const focusedElementId = found ? found.element.id : null;
  const linkedElementIds = new Set();
  flat.forEach((entry) => {
    if (linkedSet.has(entry.target.id)) {
      linkedElementIds.add(entry.element.id);
    }
  });

  document.querySelectorAll("[data-element-card]").forEach((cardNode) => {
    const cid = cardNode.getAttribute("data-element-card");
    const isPrimary = activeTargetObj !== null && cid === focusedElementId;
    const isLinkedCard = activeTargetObj !== null && !isPrimary && linkedElementIds.has(cid);
    const isReceded = activeTargetObj !== null && !isPrimary && !isLinkedCard;
    cardNode.classList.toggle("is-card-focused", isPrimary);
    cardNode.classList.toggle("is-card-linked", isLinkedCard);
    cardNode.classList.toggle("is-card-receded", isReceded);
  });

  document.querySelectorAll("[data-target-el]").forEach((node) => {
    const tid = node.getAttribute("data-target-el");
    const isFocused = tid === activeTargetId;
    const isLinked = linkedSet.has(tid);
    node.classList.toggle("is-focused", isFocused);
    node.classList.toggle("is-linked-focus", isLinked);

    // Apply genuine WAAPI zoom to focused code blocks directly honoring target.transition.zoom!
    if (node.classList.contains("code-group") && typeof node.animate === "function") {
      if (isFocused && activeTargetObj) {
        const z = Math.max(1.0, Math.min(1.45, Number(activeTargetObj.transition.zoom) || 1.1));
        node.animate([{ transform: `translateX(8px) scale(${z.toFixed(3)})` }], {
          duration: 420,
          easing: "cubic-bezier(0.16, 1, 0.3, 1)",
          fill: "forwards",
        });
      } else if (isLinked) {
        node.animate([{ transform: "translateX(5px) scale(1.03)" }], {
          duration: 420,
          easing: "cubic-bezier(0.16, 1, 0.3, 1)",
          fill: "forwards",
        });
      } else {
        node.animate([{ transform: "translateX(0px) scale(1)" }], {
          duration: 380,
          easing: "cubic-bezier(0.16, 1, 0.3, 1)",
          fill: "forwards",
        });
      }
    }
  });

  document.querySelectorAll("[data-pill]").forEach((pill) => {
    const tid = pill.getAttribute("data-pill");
    pill.classList.toggle("is-active", tid === activeTargetId);
    pill.classList.toggle("is-linked", linkedSet.has(tid));
  });

  // Dispatch active target to SVG Chart Engine & GPU Camera Engine
  elementControllers.forEach((ctrl) => {
    ctrl.applyTransition(activeTargetObj);
  });

  if (activeTargetObj) {
    inspIdEl.textContent = activeTargetObj.id;
    inspRangeEl.textContent = formatScope(activeTargetObj);
    inspTriggersEl.textContent = (activeTargetObj.triggers || []).join(", ");
    inspTransitionEl.textContent = `${activeTargetObj.transition.action} ${(
      activeTargetObj.transition.zoom || 1.12
    ).toFixed(2)}x`;
    const confStr = activeConfidence !== null ? ` (${Number(activeConfidence).toFixed(2)})` : "";
    const linkStr = linkedSet.size > 0 ? ` + LINKED` : "";
    activeFooterEl.textContent = `FOCUS: ${activeTargetObj.id}${confStr}${linkStr}`;
  } else {
    inspIdEl.textContent = "overview (none)";
    inspRangeEl.textContent = "Full Slide";
    inspTriggersEl.textContent = "—";
    inspTransitionEl.textContent = "Overview 1.00x";
    activeFooterEl.textContent = "FOCUS: OVERVIEW";
  }
  refreshCalibrateButton();
  if (studioEditor) {
    studioEditor.syncInspector();
  }
}

function triggerManualFocus(targetId) {
  if (activeTargetId === targetId) {
    activeTargetId = null;
    activeConfidence = null;
    updateFocusClasses();
    sendCommand({ type: "manual_reset" });
  } else {
    activeTargetId = targetId;
    activeConfidence = 1.0;
    updateFocusClasses();
    sendCommand({ type: "manual_focus", target_id: targetId });
  }
}

function toggleFreeze() {
  isFrozen = !isFrozen;
  updateFocusClasses();
  sendCommand({ type: "set_freeze", frozen: isFrozen });
}

// Connect to C++20 LocalBridgeServer if served over http://127.0.0.1:<port>/?token=...
function initLiveBridge() {
  if (window.location.protocol !== "http:") {
    return;
  }
  const params = new URLSearchParams(window.location.search);
  const initialMode = params.get("mode");
  if (initialMode === "stage" || initialMode === "presenter" || initialMode === "edit") {
    currentMode = initialMode;
  }
  if (params.get("view") === "hub" && currentMode === "edit") {
    openHubOnConnect = true;
  }
  if (params.get("presenting") === "1") {
    isPresenting = true;
    document.body.classList.toggle("is-presenting-stage", currentMode === "stage");
  }
  const token = params.get("token") || sessionStorage.getItem("cf_session_token");
  if (!token) {
    return;
  }
  sessionTokenValue = token;
  sessionStorage.setItem("cf_session_token", token);
  if (params.has("token")) {
    window.history.replaceState(null, "", window.location.pathname);
  }

  const socket = new WebSocket(`ws://${window.location.host}/ws`);
  ws = socket;

  socket.addEventListener("open", () => {
    socket.send(JSON.stringify({ v: 1, type: "auth", token }));
  });

  socket.addEventListener("message", (ev) => {
    if (typeof ev.data !== "string") {
      return;
    }
    const msg = JSON.parse(ev.data);
    if (msg.v !== 1) {
      return;
    }

    if (msg.type === "deck_sync" && msg.deck) {
      isConnected = true;
      connBadgeEl.textContent = "ENGINE LIVE";
      connBadgeEl.classList.add("is-connected");

      // Avoid interrupting text input focus in Edit mode on our own live_sync echo,
      // while ALWAYS keeping Stage & Presenter windows synchronized in real time!
      if (msg.live_sync && hasReceivedInitialSync && currentMode === "edit") {
        const score = typeof msg.readiness_score === "number" ? msg.readiness_score : 100;
        preflightScoreEl.textContent = `${score}% READY`;
        preflightScoreEl.className = score >= 85 ? "score-ok" : "score-warn";
        preflightDiagEl.textContent = `${msg.diagnostics_count || 0} warnings`;
        return;
      }

      // Restore unsaved Cmd+R draft ONCE on initial Edit boot only (never override Stage/Presenter sync!)
      let restoredDraft = false;
      if (!hasReceivedInitialSync && currentMode === "edit") {
        try {
          const rawDraft = sessionStorage.getItem(`cf_draft_${sessionTokenValue}`);
          if (rawDraft) {
            const parsedDraft = JSON.parse(rawDraft);
            if (
              parsedDraft &&
              parsedDraft.deck &&
              Array.isArray(parsedDraft.deck.slides) &&
              parsedDraft.deck.slides.length > 0
            ) {
              deck = parsedDraft.deck;
              activeSlideId = parsedDraft.activeSlideId || deck.slides[0].id;
              restoredDraft = true;
              if (studioEditor) {
                studioEditor.markDirty(true);
              }
            }
          }
        } catch (_) {}
      }
      hasReceivedInitialSync = true;

      if (!restoredDraft) {
        deck = msg.deck;
        activeSlideId = msg.slide_id || deck.slides[0].id;
      }
      stageTheme = deck.theme || "studio-dark";
      activeTargetId = restoredDraft ? null : (msg.target_id || null);
      isFrozen = Boolean(msg.frozen);

      const score = typeof msg.readiness_score === "number" ? msg.readiness_score : 100;
      preflightScoreEl.textContent = `${score}% READY`;
      preflightScoreEl.className = score >= 85 ? "score-ok" : "score-warn";
      preflightDiagEl.textContent = `${msg.diagnostics_count || 0} warnings`;
      if (asrEngineLabelEl && msg.asr_engine) {
        asrEngineLabelEl.textContent = msg.asr_engine;
      }

      rebuildSlideDom();
      if (openHubOnConnect) {
        openHubOnConnect = false;
        openProjectHub();
      }
      return;
    }

    if (msg.type === "audio_devices" && Array.isArray(msg.devices)) {
      renderAudioDevicesList(msg);
      return;
    }

    if (msg.type === "noise_calibration_started") {
      if (noiseCalibTextEl) {
        noiseCalibTextEl.textContent = "Stay quiet (2s)…";
      }
      if (calibrateNoiseBtnEl) {
        calibrateNoiseBtnEl.disabled = true;
      }
      return;
    }

    if (msg.type === "noise_calibrated") {
      if (calibrateNoiseBtnEl) {
        calibrateNoiseBtnEl.disabled = false;
      }
      const thr = typeof msg.threshold === "number" ? msg.threshold.toFixed(3) : "0.010";
      if (noiseGateLabelEl) {
        noiseGateLabelEl.textContent = `${thr} RMS`;
      }
      if (noiseCalibTextEl) {
        noiseCalibTextEl.textContent = `Calibrated ✓ (${thr})`;
        setTimeout(() => {
          if (noiseCalibTextEl) {
            noiseCalibTextEl.textContent = "Calibrate Room Noise (2s)";
          }
        }, 2800);
      }
      return;
    }

    if (msg.type === "slide_changed" && msg.slide_id) {
      if (deck && Array.isArray(deck.slides) && deck.slides.some((s) => s.id === msg.slide_id)) {
        const changed = activeSlideId !== msg.slide_id;
        activeSlideId = msg.slide_id;
        activeTargetId = null;
        activeConfidence = null;
        if (typeof msg.readiness_score === "number") {
          preflightScoreEl.textContent = `${msg.readiness_score}% READY`;
          preflightScoreEl.className = msg.readiness_score >= 85 ? "score-ok" : "score-warn";
        }
        if (typeof msg.diagnostics_count === "number") {
          preflightDiagEl.textContent = `${msg.diagnostics_count} warnings`;
        }
        if (changed) {
          rebuildSlideDom();
        } else {
          updateFocusClasses();
        }
      }
      return;
    }

    if (msg.type === "engine_status") {
      if (typeof msg.rms === "number") {
        vuMeterEl.textContent = formatVu(msg.rms);
      }
      const nextFrozen = Boolean(msg.frozen);
      if (nextFrozen !== isFrozen) {
        isFrozen = nextFrozen;
        statusDotEl.classList.toggle("is-frozen", isFrozen);
        statusTextEl.textContent = isFrozen ? "FROZEN" : "LIVE";
        const freezeBtn = document.getElementById("freeze-toggle");
        if (freezeBtn) {
          freezeBtn.classList.toggle("is-active", !isFrozen);
        }
      }
      if (typeof msg.auto_advance === "boolean") {
        isAutoAdvanceEnabled = msg.auto_advance;
        if (autoAdvanceBtnEl) {
          autoAdvanceBtnEl.classList.toggle("is-active", isAutoAdvanceEnabled);
        }
        if (autoAdvanceStateEl) {
          autoAdvanceStateEl.textContent = isAutoAdvanceEnabled ? "ON" : "OFF";
        }
      }
      if (readyNextBadgeEl) {
        const showReady = Boolean(msg.ready_for_next) && isAutoAdvanceEnabled && !isFrozen;
        readyNextBadgeEl.classList.toggle("is-hidden", !showReady);
      }
      return;
    }

    if (msg.type === "transcript_partial") {
      inspTranscriptEl.textContent = msg.text ? `"${msg.text}"` : "Listening...";
      if (typeof msg.latency_us === "number") {
        latencyLabelEl.textContent = `${msg.latency_us} us`;
      }
      return;
    }

    if (msg.type === "focus_target") {
      activeTargetId = msg.target_id || null;
      activeConfidence = typeof msg.confidence === "number" ? msg.confidence : null;
      if (typeof msg.latency_us === "number" && msg.latency_us > 0) {
        latencyLabelEl.textContent = `${msg.latency_us} us`;
      }
      updateFocusClasses();
      return;
    }

    if (msg.type === "calibration_armed") {
      calibState = "armed";
      refreshCalibrateButton();
      inspTranscriptEl.textContent = "Calibrating — speak naturally...";
      return;
    }

    if (msg.type === "calibration_learned") {
      if (msg.target_id && msg.phrase) {
        const flat = getSlideTargetsFlat(getActiveSlide());
        const hit = flat.find((e) => e.target.id === msg.target_id);
        if (hit && Array.isArray(hit.target.triggers) && !hit.target.triggers.includes(msg.phrase)) {
          hit.target.triggers.push(msg.phrase);
          if (studioEditor) {
            studioEditor.markDirty(true);
          }
          updateFocusClasses();
        }
      }
      settleCalibration("learned", `LEARNED "${(msg.phrase || "").slice(0, 28)}"`);
      return;
    }

    if (msg.type === "calibration_cancelled") {
      if (calibState === "armed") {
        settleCalibration("learned", "Calibration Cancelled");
      } else {
        calibState = "idle";
        refreshCalibrateButton();
      }
      return;
    }

    if (msg.type === "reset_focus") {
      activeTargetId = null;
      activeConfidence = null;
      updateFocusClasses();
    }
  });

  socket.addEventListener("close", () => {
    const wasConnected = isConnected;
    isConnected = false;
    connBadgeEl.textContent = wasConnected ? "DISCONNECTED" : "TOKEN EXPIRED";
    connBadgeEl.classList.remove("is-connected");
    inspTranscriptEl.textContent = wasConnected
      ? "Engine stopped — restart CLI and Cmd+Click the new OPEN UI link."
      : "Old session token — Cmd+Click the latest OPEN UI link printed in terminal!";
  });
}

// UI event bindings
document.querySelectorAll("[data-mode-btn]").forEach((btn) => {
  btn.addEventListener("click", () => {
    currentMode = btn.getAttribute("data-mode-btn");
    if (currentMode !== "edit" && studioEditor) {
      if (typeof studioEditor.exitEditTools === "function") {
        studioEditor.exitEditTools();
      }
      if (typeof studioEditor.syncLiveDeck === "function") {
        studioEditor.syncLiveDeck(true);
      }
    }
    updateFocusClasses();
  });
});

const presentBtnEl = document.getElementById("btn-present");
const autoAdvanceBtnEl = document.getElementById("auto-advance-toggle");
const autoAdvanceStateEl = document.getElementById("auto-advance-state");
const readyNextBadgeEl = document.getElementById("ready-next-badge");
const slideJumpHudEl = document.getElementById("slide-jump-hud");
const fileMenuBtnEl = document.getElementById("btn-file-menu");
const fileMenuPopoverEl = document.getElementById("file-menu-popover");
const audioMenuBtnEl = document.getElementById("btn-audio-menu");
const audioPopoverEl = document.getElementById("audio-popover");
const menuImportBtnEl = document.getElementById("btn-menu-import");
const menuHubBtnEl = document.getElementById("btn-menu-hub");
const brandHubBtnEl = document.getElementById("btn-brand-hub");
const audioDeviceSelectEl = document.getElementById("audio-device-select");
const calibrateNoiseBtnEl = document.getElementById("btn-calibrate-noise");
const noiseCalibTextEl = document.getElementById("noise-calib-text");
const noiseGateLabelEl = document.getElementById("noise-gate-label");

const projectHubEl = document.getElementById("project-hub");
const hubGridEl = document.getElementById("hub-projects-grid");
const hubWorkspacePathEl = document.getElementById("hub-workspace-path");
const hubStatusBarEl = document.getElementById("hub-status-bar");
const hubCloseBtnEl = document.getElementById("btn-hub-close");
const hubImportBtnEl = document.getElementById("btn-hub-import");

function renderAudioDevicesList(payload) {
  if (!audioDeviceSelectEl || !payload || !Array.isArray(payload.devices)) {
    return;
  }
  audioDeviceSelectEl.textContent = "";
  const defOpt = document.createElement("option");
  defOpt.value = "";
  defOpt.textContent = "System Default Microphone";
  audioDeviceSelectEl.appendChild(defOpt);

  payload.devices.forEach((d) => {
    const opt = document.createElement("option");
    opt.value = d.uid || "";
    opt.textContent = d.is_default ? `${d.name} (Default)` : d.name;
    audioDeviceSelectEl.appendChild(opt);
  });
  if (typeof payload.active_uid === "string") {
    audioDeviceSelectEl.value = payload.active_uid;
  }
  if (noiseGateLabelEl && typeof payload.noise_threshold === "number") {
    noiseGateLabelEl.textContent = `${payload.noise_threshold.toFixed(3)} RMS`;
  }
}

if (audioDeviceSelectEl) {
  audioDeviceSelectEl.addEventListener("change", () => {
    sendCommand({ type: "select_audio_device", device_uid: audioDeviceSelectEl.value || "" });
  });
}

if (calibrateNoiseBtnEl) {
  calibrateNoiseBtnEl.addEventListener("click", () => {
    sendCommand({ type: "calibrate_noise_floor" });
  });
}

function setHubStatus(text) {
  if (!hubStatusBarEl) return;
  if (!text) {
    hubStatusBarEl.classList.add("is-hidden");
    hubStatusBarEl.textContent = "";
  } else {
    hubStatusBarEl.textContent = text;
    hubStatusBarEl.classList.remove("is-hidden");
  }
}

function formatBytesShort(n) {
  if (!n || n < 1024) return `${n || 0} B`;
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(0)} KB`;
  return `${(n / (1024 * 1024)).toFixed(1)} MB`;
}

function closeProjectHub() {
  if (projectHubEl) {
    projectHubEl.classList.add("is-hidden");
  }
}

function renderHubProjects(data) {
  if (!hubGridEl) return;
  if (hubWorkspacePathEl && data.workspace_dir) {
    hubWorkspacePathEl.textContent = data.workspace_dir;
  }
  hubGridEl.textContent = "";
  const list = Array.isArray(data.projects) ? data.projects : [];
  if (list.length === 0) {
    const empty = document.createElement("div");
    empty.className = "hub-empty";
    empty.textContent = "No Cueframe projects yet — click '+ Import PPTX / PDF' or drag a file here.";
    hubGridEl.appendChild(empty);
    return;
  }

  list.forEach((p) => {
    const card = document.createElement("article");
    card.className = p.is_active ? "hub-card is-active" : "hub-card";

    const thumb = document.createElement("div");
    thumb.className = "hub-card-thumb";
    if (p.preview_asset) {
      const img = document.createElement("img");
      img.setAttribute(
        "src",
        `/deck-pdf-page?asset=${encodeURIComponent(p.preview_asset)}&page=${p.preview_page || 1}&w=420`
      );
      img.setAttribute("alt", p.title || p.filename);
      thumb.appendChild(img);
    } else {
      const ph = document.createElement("span");
      ph.className = "hub-card-placeholder";
      ph.textContent = `${p.slide_count || 1} SLIDE DECK`;
      thumb.appendChild(ph);
    }
    if (p.is_portable) {
      const badge = document.createElement("span");
      badge.className = "hub-badge-portable";
      badge.textContent = "PORTABLE .CFM";
      thumb.appendChild(badge);
    }

    const openThis = async () => {
      setHubStatus(`Opening ${p.filename}…`);
      try {
        const resp = await fetch(`/api/projects/open?file=${encodeURIComponent(p.filename)}`, {
          method: "POST",
          headers: { "X-Cueframe-Token": sessionTokenValue },
        });
        const res = await resp.json();
        if (!resp.ok || !res.ok) {
          setHubStatus(`Open failed: ${res.error || resp.status}`);
          return;
        }
        try {
          sessionStorage.removeItem(`cf_draft_${sessionTokenValue}`);
        } catch (_) {}
        if (studioEditor) {
          studioEditor.markDirty(false);
        }
        setHubStatus("");
        closeProjectHub();
      } catch (err) {
        setHubStatus(`Open error: ${String(err)}`);
      }
    };

    thumb.addEventListener("click", openThis);

    const body = document.createElement("div");
    body.className = "hub-card-body";
    const titleEl = document.createElement("div");
    titleEl.className = "hub-card-title";
    titleEl.textContent = p.title || p.filename;
    const metaEl = document.createElement("div");
    metaEl.className = "hub-card-meta";
    metaEl.textContent = `${p.filename} · ${p.slide_count || 0} slides · ${formatBytesShort(p.size_bytes)}`;
    body.appendChild(titleEl);
    body.appendChild(metaEl);
    body.addEventListener("click", openThis);

    const actions = document.createElement("div");
    actions.className = "hub-card-actions";

    const btnOpen = document.createElement("button");
    btnOpen.type = "button";
    btnOpen.className = "hub-act-btn is-open";
    btnOpen.textContent = "Open";
    btnOpen.addEventListener("click", openThis);

    const btnRename = document.createElement("button");
    btnRename.type = "button";
    btnRename.className = "hub-act-btn";
    btnRename.textContent = "Rename";
    btnRename.addEventListener("click", async () => {
      const base = p.filename.replace(/(\.cfm|\.deck\.json)$/i, "");
      const nextName = window.prompt("Rename project (.cfm):", base);
      if (!nextName || !nextName.trim()) return;
      const resp = await fetch(
        `/api/projects/rename?file=${encodeURIComponent(p.filename)}&to=${encodeURIComponent(nextName.trim())}`,
        { method: "POST", headers: { "X-Cueframe-Token": sessionTokenValue } }
      );
      const res = await resp.json();
      if (!resp.ok || !res.ok) {
        setHubStatus(`Rename failed: ${res.error || resp.status}`);
        return;
      }
      setHubStatus("");
      renderHubProjects(res);
    });

    const btnDup = document.createElement("button");
    btnDup.type = "button";
    btnDup.className = "hub-act-btn";
    btnDup.textContent = "Copy";
    btnDup.addEventListener("click", async () => {
      const resp = await fetch(`/api/projects/duplicate?file=${encodeURIComponent(p.filename)}`, {
        method: "POST",
        headers: { "X-Cueframe-Token": sessionTokenValue },
      });
      const res = await resp.json();
      if (resp.ok && res.ok) {
        renderHubProjects(res);
      }
    });

    const btnDel = document.createElement("button");
    btnDel.type = "button";
    btnDel.className = "hub-act-btn is-del";
    btnDel.textContent = "Delete";
    btnDel.addEventListener("click", async () => {
      if (!window.confirm(`Delete "${p.filename}" permanently?`)) return;
      const resp = await fetch(`/api/projects/delete?file=${encodeURIComponent(p.filename)}`, {
        method: "POST",
        headers: { "X-Cueframe-Token": sessionTokenValue },
      });
      const res = await resp.json();
      if (!resp.ok || !res.ok) {
        setHubStatus(`Delete failed: ${res.error || resp.status}`);
        return;
      }
      setHubStatus("");
      renderHubProjects(res);
    });

    actions.appendChild(btnOpen);
    actions.appendChild(btnRename);
    actions.appendChild(btnDup);
    actions.appendChild(btnDel);

    card.appendChild(thumb);
    card.appendChild(body);
    card.appendChild(actions);
    hubGridEl.appendChild(card);
  });
}

async function openProjectHub() {
  if (!projectHubEl) return;
  closeTopbarPopovers();
  projectHubEl.classList.remove("is-hidden");
  setHubStatus("");
  if (!isConnected) {
    renderHubProjects({ workspace_dir: "Offline preview", projects: [] });
    return;
  }
  try {
    const resp = await fetch("/api/projects", {
      method: "POST",
      headers: { "X-Cueframe-Token": sessionTokenValue },
    });
    const data = await resp.json();
    if (resp.ok && data.ok) {
      renderHubProjects(data);
    } else {
      setHubStatus(`Could not list projects: ${data.error || resp.status}`);
    }
  } catch (err) {
    setHubStatus(`Projects error: ${String(err)}`);
  }
}

if (menuHubBtnEl) menuHubBtnEl.addEventListener("click", openProjectHub);
if (brandHubBtnEl) brandHubBtnEl.addEventListener("click", openProjectHub);
if (hubCloseBtnEl) hubCloseBtnEl.addEventListener("click", closeProjectHub);
if (hubImportBtnEl) {
  hubImportBtnEl.addEventListener("click", () => {
    if (studioEditor && typeof studioEditor.triggerImportDialog === "function") {
      studioEditor.triggerImportDialog();
    }
  });
}
if (projectHubEl) {
  projectHubEl.addEventListener("dragover", (ev) => {
    ev.preventDefault();
    projectHubEl.classList.add("is-drag-over");
  });
  projectHubEl.addEventListener("dragleave", () => {
    projectHubEl.classList.remove("is-drag-over");
  });
  projectHubEl.addEventListener("drop", (ev) => {
    ev.preventDefault();
    projectHubEl.classList.remove("is-drag-over");
    if (
      ev.dataTransfer &&
      ev.dataTransfer.files &&
      ev.dataTransfer.files[0] &&
      studioEditor &&
      typeof studioEditor.importFile === "function"
    ) {
      studioEditor.importFile(ev.dataTransfer.files[0]);
    }
  });
}

function closeTopbarPopovers() {
  if (fileMenuPopoverEl) fileMenuPopoverEl.classList.add("is-hidden");
  if (fileMenuBtnEl) fileMenuBtnEl.setAttribute("aria-expanded", "false");
  if (audioPopoverEl) audioPopoverEl.classList.add("is-hidden");
  if (audioMenuBtnEl) audioMenuBtnEl.setAttribute("aria-expanded", "false");
}

if (fileMenuBtnEl && fileMenuPopoverEl) {
  fileMenuBtnEl.addEventListener("click", (ev) => {
    ev.stopPropagation();
    const opening = fileMenuPopoverEl.classList.contains("is-hidden");
    closeTopbarPopovers();
    if (opening) {
      fileMenuPopoverEl.classList.remove("is-hidden");
      fileMenuBtnEl.setAttribute("aria-expanded", "true");
    }
  });
  fileMenuPopoverEl.addEventListener("click", (ev) => {
    const clickedBtn = ev.target && ev.target.closest ? ev.target.closest("button") : null;
    if (clickedBtn && !clickedBtn.disabled) {
      setTimeout(closeTopbarPopovers, 0);
    }
  });
}

if (audioMenuBtnEl && audioPopoverEl) {
  audioMenuBtnEl.addEventListener("click", (ev) => {
    ev.stopPropagation();
    const opening = audioPopoverEl.classList.contains("is-hidden");
    closeTopbarPopovers();
    if (opening) {
      audioPopoverEl.classList.remove("is-hidden");
      audioMenuBtnEl.setAttribute("aria-expanded", "true");
      if (isConnected) {
        fetch("/api/audio-devices", {
          method: "POST",
          headers: { "X-Cueframe-Token": sessionTokenValue },
        })
          .then((r) => r.json())
          .then((d) => {
            if (d && d.ok) renderAudioDevicesList(d);
          })
          .catch(() => {});
      }
    }
  });
  audioPopoverEl.addEventListener("click", (ev) => {
    ev.stopPropagation();
  });
}

if (menuImportBtnEl) {
  menuImportBtnEl.addEventListener("click", () => {
    if (studioEditor && typeof studioEditor.triggerImportDialog === "function") {
      studioEditor.triggerImportDialog();
    }
  });
}

document.addEventListener("click", (ev) => {
  if (
    ev.target &&
    ev.target.closest &&
    (ev.target.closest("#file-dropdown") || ev.target.closest("#audio-dropdown"))
  ) {
    return;
  }
  closeTopbarPopovers();
});

function cancelSlideJump() {
  slideJumpActive = false;
  slideJumpBuffer = "";
  if (slideJumpTimeout) {
    clearTimeout(slideJumpTimeout);
    slideJumpTimeout = null;
  }
  if (slideJumpHudEl) {
    slideJumpHudEl.classList.add("is-hidden");
    slideJumpHudEl.textContent = "";
  }
}

function renderSlideJumpHud() {
  if (!slideJumpHudEl) {
    return;
  }
  const total = deck && Array.isArray(deck.slides) ? deck.slides.length : 1;
  const typed = slideJumpBuffer || "_";
  slideJumpHudEl.textContent = `GO TO SLIDE: ${typed} / ${total}  [Enter]`;
  slideJumpHudEl.classList.remove("is-hidden");
  if (slideJumpTimeout) {
    clearTimeout(slideJumpTimeout);
  }
  slideJumpTimeout = setTimeout(cancelSlideJump, 4500);
}

function jumpToSlideNumber(oneBasedNum) {
  if (!deck || !Array.isArray(deck.slides) || deck.slides.length === 0) {
    return;
  }
  const idx = Math.max(0, Math.min(deck.slides.length - 1, oneBasedNum - 1));
  const targetSlide = deck.slides[idx];
  activeSlideId = targetSlide.id;
  activeTargetId = null;
  activeConfidence = null;
  rebuildSlideDom();
  if (studioEditor && studioEditor.isDirty() && typeof studioEditor.syncLiveDeck === "function") {
    studioEditor.syncLiveDeck(true).then(() => {
      sendCommand({ type: "load_slide", slide_id: targetSlide.id });
    });
  } else {
    sendCommand({ type: "load_slide", slide_id: targetSlide.id });
  }
}

if (autoAdvanceBtnEl) {
  autoAdvanceBtnEl.addEventListener("click", () => {
    isAutoAdvanceEnabled = !isAutoAdvanceEnabled;
    autoAdvanceBtnEl.classList.toggle("is-active", isAutoAdvanceEnabled);
    if (autoAdvanceStateEl) {
      autoAdvanceStateEl.textContent = isAutoAdvanceEnabled ? "ON" : "OFF";
    }
    if (!isAutoAdvanceEnabled && readyNextBadgeEl) {
      readyNextBadgeEl.classList.add("is-hidden");
    }
    sendCommand({ type: "set_auto_advance", enabled: isAutoAdvanceEnabled });
  });
}

function applyPresentingUiState(active, mode) {
  isPresenting = Boolean(active);
  if (mode === "edit" || mode === "presenter" || mode === "stage") {
    currentMode = mode;
  }
  document.body.classList.toggle("is-presenting-stage", isPresenting && currentMode === "stage");
  if (presentBtnEl) {
    presentBtnEl.classList.toggle("is-presenting", isPresenting);
    presentBtnEl.textContent = isPresenting ? "■ End Present" : "▶ Present";
  }
  if (currentMode !== "edit" && studioEditor) {
    if (typeof studioEditor.exitEditTools === "function") {
      studioEditor.exitEditTools();
    }
    if (typeof studioEditor.syncLiveDeck === "function") {
      studioEditor.syncLiveDeck(true);
    }
  }
  updateFocusClasses();
}

function startPresenting() {
  if (studioEditor) {
    if (typeof studioEditor.exitEditTools === "function") {
      studioEditor.exitEditTools();
    }
    if (typeof studioEditor.syncLiveDeck === "function") {
      studioEditor.syncLiveDeck(true);
    }
  }
  // Reset focus to clean un-spoiled overview when starting talk
  activeTargetId = null;
  activeConfidence = null;
  sendCommand({ type: "manual_reset" });

  const nativeHost =
    window.webkit && window.webkit.messageHandlers && window.webkit.messageHandlers.cueframeHost;
  if (nativeHost) {
    nativeHost.postMessage({ action: "start_present" });
    return;
  }
  applyPresentingUiState(true, "stage");
  if (document.documentElement.requestFullscreen && !document.fullscreenElement) {
    document.documentElement.requestFullscreen().catch(() => {});
  }
}

function stopPresenting() {
  const nativeHost =
    window.webkit && window.webkit.messageHandlers && window.webkit.messageHandlers.cueframeHost;
  if (nativeHost) {
    nativeHost.postMessage({ action: "stop_present" });
  }
  applyPresentingUiState(false, "edit");
  if (document.fullscreenElement && document.exitFullscreen) {
    document.exitFullscreen().catch(() => {});
  }
}

if (presentBtnEl) {
  presentBtnEl.addEventListener("click", () => {
    if (isPresenting) {
      stopPresenting();
    } else {
      startPresenting();
    }
  });
}

document.addEventListener("fullscreenchange", () => {
  if (!document.fullscreenElement && isPresenting && currentMode === "stage") {
    applyPresentingUiState(false, "edit");
  }
});

document.getElementById("freeze-toggle").addEventListener("click", toggleFreeze);
calibrateBtnEl.addEventListener("click", startCalibration);

document.getElementById("theme-toggle").addEventListener("click", () => {
  stageTheme = stageTheme === "studio-dark" ? "paper-crisp" : "studio-dark";
  updateFocusClasses();
});

window.addEventListener("keydown", (ev) => {
  const tag = ev.target && ev.target.tagName ? ev.target.tagName.toUpperCase() : "";
  if (tag === "INPUT" || tag === "TEXTAREA" || tag === "SELECT") {
    return;
  }
  if ((ev.metaKey || ev.ctrlKey) && ev.key.toLowerCase() === "z") {
    ev.preventDefault();
    if (studioEditor) {
      if (ev.shiftKey) {
        studioEditor.redo();
      } else {
        studioEditor.undo();
      }
    }
    return;
  }
  if ((ev.metaKey || ev.ctrlKey) && ev.key.toLowerCase() === "s") {
    ev.preventDefault();
    if (studioEditor) {
      studioEditor.saveDeck();
    }
    return;
  }
  if (slideJumpActive) {
    if (ev.key === "Escape") {
      ev.preventDefault();
      cancelSlideJump();
      return;
    }
    if (ev.key === "Enter") {
      ev.preventDefault();
      const parsed = Number.parseInt(slideJumpBuffer, 10);
      cancelSlideJump();
      if (Number.isFinite(parsed) && parsed >= 1) {
        jumpToSlideNumber(parsed);
      }
      return;
    }
    if (ev.key === "Backspace") {
      ev.preventDefault();
      slideJumpBuffer = slideJumpBuffer.slice(0, -1);
      renderSlideJumpHud();
      return;
    }
    if (/^[0-9]$/.test(ev.key) && slideJumpBuffer.length < 3) {
      ev.preventDefault();
      slideJumpBuffer += ev.key;
      renderSlideJumpHud();
      return;
    }
    cancelSlideJump();
  }
  if ((ev.key === "g" || ev.key === "G") && !ev.metaKey && !ev.ctrlKey && !ev.altKey) {
    ev.preventDefault();
    slideJumpActive = true;
    slideJumpBuffer = "";
    renderSlideJumpHud();
    return;
  }
  if (ev.code === "Space") {
    ev.preventDefault();
    toggleFreeze();
    return;
  }
  if (ev.key === "c" || ev.key === "C") {
    startCalibration();
    return;
  }
  if (ev.key === "ArrowRight") {
    ev.preventDefault();
    switchSlideByOffset(1);
    return;
  }
  if (ev.key === "ArrowLeft") {
    ev.preventDefault();
    switchSlideByOffset(-1);
    return;
  }
  if (ev.key === "Escape") {
    closeTopbarPopovers();
    if (calibState === "armed") {
      cancelCalibration();
      return;
    }
    if (isPresenting) {
      stopPresenting();
      return;
    }
    if (studioEditor && studioEditor.getEditTool() !== "select") {
      studioEditor.exitEditTools();
      return;
    }
    activeTargetId = null;
    activeConfidence = null;
    updateFocusClasses();
    sendCommand({ type: "manual_reset" });
    return;
  }
  if (ev.key === "0") {
    activeTargetId = null;
    activeConfidence = null;
    updateFocusClasses();
    sendCommand({ type: "manual_reset" });
    return;
  }
  const num = Number(ev.key);
  if (num >= 1 && num <= 9) {
    const flat = getSlideTargetsFlat(getActiveSlide());
    if (num <= flat.length) {
      const tid = flat[num - 1].target.id;
      activeTargetId = tid;
      activeConfidence = 1.0;
      updateFocusClasses();
      sendCommand({ type: "manual_focus", target_id: tid });
    }
  }
});

if (window.CueframeStudioEditor) {
  studioEditor = window.CueframeStudioEditor.create({
    getDeck: () => deck,
    getActiveSlide,
    getSlideTargetsFlat,
    getActiveTargetId: () => activeTargetId,
    setActiveTarget: (tid) => {
      activeTargetId = tid;
      activeConfidence = tid ? 1.0 : null;
    },
    selectSlide: (sid) => {
      activeSlideId = sid;
      activeTargetId = null;
      activeConfidence = null;
      rebuildSlideDom();
      if (!studioEditor || !studioEditor.isDirty()) {
        sendCommand({ type: "load_slide", slide_id: sid });
      }
    },
    rebuildAndKeepFocus: () => rebuildSlideDom(),
    replayTargetAnimation: (tid) => {
      activeTargetId = null;
      updateFocusClasses();
      requestAnimationFrame(() => {
        activeTargetId = tid;
        activeConfidence = 1.0;
        updateFocusClasses();
      });
    },
    setProposedRegions: (regions) => {
      elementControllers.forEach((ctrl) => {
        if (typeof ctrl.setProposedRegions === "function") {
          ctrl.setProposedRegions(regions);
        }
      });
    },
    clearDrafts: () => {
      elementControllers.forEach((ctrl) => {
        if (typeof ctrl.clearDrafts === "function") {
          ctrl.clearDrafts();
        }
      });
    },
    finishDraftFlowPath: () => {
      elementControllers.forEach((ctrl) => {
        if (typeof ctrl.finishDraftFlowPath === "function") {
          ctrl.finishDraftFlowPath();
        }
      });
    },
    onReadinessUpdated: (score, diagCount) => {
      if (typeof score === "number") {
        preflightScoreEl.textContent = `${score}% READY`;
        preflightScoreEl.className = score >= 85 ? "score-ok" : "score-warn";
      }
      if (typeof diagCount === "number") {
        preflightDiagEl.textContent = `${diagCount} warnings`;
      }
    },
    isConnected: () => isConnected,
    getSessionToken: () => sessionTokenValue,
    closeProjectHub,
  });
}

rebuildSlideDom();
initLiveBridge();

// Expose clean native macOS menu bar hooks for Cueframe.app WKWebView bridge
window.CueframeAppBridge = {
  setMode(mode) {
    if (mode === "edit" || mode === "presenter" || mode === "stage") {
      applyPresentingUiState(isPresenting && mode !== "edit", mode);
    }
  },
  setPresenting(active, mode) {
    applyPresentingUiState(active, mode);
  },
  startPresenting() {
    startPresenting();
  },
  stopPresenting() {
    stopPresenting();
  },
  undo() {
    if (studioEditor) studioEditor.undo();
  },
  redo() {
    if (studioEditor) studioEditor.redo();
  },
  save() {
    if (studioEditor) studioEditor.saveDeck();
  },
  openImport() {
    if (studioEditor) studioEditor.triggerImportDialog();
  },
  toggleFreeze() {
    toggleFreeze();
  },
};
