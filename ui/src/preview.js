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
let isAutoAdvanceEnabled = false;
let isPresenting = false;
let hasReceivedInitialSync = false;
let pendingSlideResync = false;
let reconnectTimer = null;
let reconnectDelayMs = 600;
let activeEngineLanguage = "auto";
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
let lastSlidesListSig = "";
const prefersReducedMotion =
  typeof window.matchMedia === "function"
    ? window.matchMedia("(prefers-reduced-motion: reduce)")
    : null;

function syncPresenterTimerAndBlackout() {
  if (currentMode === "edit" && isStageBlackedOut) {
    applyStageBlackout(false);
    sendCommand({ type: "set_blackout", enabled: false });
  }
  if (currentMode === "presenter") {
    if (!talkTimerRunning && talkTimerSeconds === 0) {
      setTalkTimerRunning(true);
    }
  } else if (talkTimerRunning) {
    setTalkTimerRunning(false);
  }
}

// DOM references
const workspaceEl = document.getElementById("workspace");
const slideFrameEl = document.getElementById("slide-frame");
const slideGridEl = document.getElementById("slide-grid");
const slideTitleEl = document.getElementById("slide-title");
const slideIndexEl = document.getElementById("slide-index");
const slidesListEl = document.getElementById("slides-list");
const slidesCountLabelEl = document.getElementById("slides-count-label");
const presenterTimerValEl = document.getElementById("presenter-timer-val");
const presenterTimerToggleBtnEl = document.getElementById("btn-timer-toggle");
const presenterTimerResetBtnEl = document.getElementById("btn-timer-reset");
const presenterNextCardEl = document.getElementById("presenter-next-card");
const presenterNextNumEl = document.getElementById("presenter-next-num");
const presenterNextThumbEl = document.getElementById("presenter-next-thumb");
const presenterNextTitleEl = document.getElementById("presenter-next-title");
const targetPillsEl = document.getElementById("target-pills");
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
const preflightListEl = document.getElementById("preflight-list");
const asrEngineLabelEl = document.getElementById("asr-engine-label");
const calibrateBtnEl = document.getElementById("calibrate-btn");
let calibState = "idle"; // "idle" | "armed" | "learned"
let calibResetTimer = null;

// Zero-ms slide transition cache: preloads Slide N+1 and N-1 PNGs in background
const preloadedSlideCache = new Map();
const MAX_PRELOADED_SLIDES = 24;

function preloadSlideAtIndex(idx) {
  if (!isConnected || !deck || !Array.isArray(deck.slides)) return;
  if (idx < 0 || idx >= deck.slides.length) return;
  const s = deck.slides[idx];
  const pdfEl = (s.elements || []).find(
    (e) => (e.type === "pdf_hotspot" || e.type === "diagram_hotspot") && e.asset_path
  );
  if (!pdfEl) return;
  const pageNum = Math.max(1, Number(pdfEl.page) || 1);
  const url = `/deck-pdf-page?asset=${encodeURIComponent(pdfEl.asset_path)}&page=${pageNum}`;
  if (preloadedSlideCache.has(url)) return;
  if (preloadedSlideCache.size >= MAX_PRELOADED_SLIDES) {
    const oldestKey = preloadedSlideCache.keys().next().value;
    preloadedSlideCache.delete(oldestKey);
  }
  const img = new Image();
  img.decoding = "async";
  img.src = url;
  preloadedSlideCache.set(url, img);
}

function renderPreflight(score, diagCount, diagnostics) {
  if (typeof score === "number" && preflightScoreEl) {
    preflightScoreEl.textContent = `${score}% READY`;
    preflightScoreEl.className = score >= 85 ? "score-ok" : "score-warn";
  }
  const list = Array.isArray(diagnostics) ? diagnostics.filter(Boolean) : [];
  const count = typeof diagCount === "number" ? diagCount : list.length;
  if (preflightDiagEl) {
    preflightDiagEl.textContent =
      count === 0 ? "No trigger conflicts" : `${count} warning${count === 1 ? "" : "s"}`;
  }
  if (preflightListEl) {
    preflightListEl.textContent = "";
    if (list.length > 0) {
      list.forEach((msg) => {
        const li = document.createElement("li");
        li.className = "preflight-item";
        li.textContent = String(msg);
        preflightListEl.appendChild(li);
      });
      preflightListEl.classList.remove("is-hidden");
    } else {
      preflightListEl.classList.add("is-hidden");
    }
  }
}

// Presenter-only Talk Timer (auto-starts in Presenter mode, pause/reset on click)
let talkTimerSeconds = 0;
let talkTimerRunning = false;
let talkTimerHandle = null;

function renderTalkTimer() {
  if (presenterTimerValEl) {
    const mins = Math.floor(talkTimerSeconds / 60);
    const secs = talkTimerSeconds % 60;
    presenterTimerValEl.textContent = `${String(mins).padStart(2, "0")}:${String(secs).padStart(
      2,
      "0"
    )}`;
  }
  if (presenterTimerToggleBtnEl) {
    presenterTimerToggleBtnEl.textContent = talkTimerRunning ? "Pause" : "Start";
  }
}

function setTalkTimerRunning(shouldRun) {
  talkTimerRunning = Boolean(shouldRun);
  if (talkTimerHandle !== null) {
    clearInterval(talkTimerHandle);
    talkTimerHandle = null;
  }
  if (talkTimerRunning) {
    talkTimerHandle = setInterval(() => {
      talkTimerSeconds += 1;
      renderTalkTimer();
    }, 1000);
  }
  renderTalkTimer();
}

function resetTalkTimer() {
  talkTimerSeconds = 0;
  renderTalkTimer();
}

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
  if (!isConnected) {
    pendingSlideResync = true;
    return;
  }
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

  // Build left slide navigator thumbnails ONLY when deck structure/titles/connection change;
  // on normal slide navigation, simply toggle `.is-active` so 100-slide decks never flicker!
  const nextSlidesSig =
    `${isConnected ? "1" : "0"}|` +
    deck.slides
      .map((s) => {
        const p = (s.elements || []).find(
          (e) => (e.type === "pdf_hotspot" || e.type === "diagram_hotspot") && e.asset_path
        );
        return `${s.id}:${s.title || ""}:${p ? `${p.asset_path}#${p.page || 1}` : ""}`;
      })
      .join("|");

  let activeSlideBtn = null;
  if (nextSlidesSig !== lastSlidesListSig) {
    lastSlidesListSig = nextSlidesSig;
    const prevSlidesScrollTop = slidesListEl.scrollTop;
    slidesListEl.textContent = "";
    deck.slides.forEach((s, idx) => {
      const btn = document.createElement("button");
      btn.type = "button";
      const isCur = s.id === slide.id;
      btn.className = isCur ? "slide-thumb is-active" : "slide-thumb";
      btn.setAttribute("data-slide-id", s.id);
      if (isCur) {
        activeSlideBtn = btn;
      }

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
        if (!isConnected) {
          pendingSlideResync = true;
          return;
        }
        if (studioEditor && studioEditor.isDirty() && typeof studioEditor.syncLiveDeck === "function") {
          studioEditor.syncLiveDeck(true).then(() => {
            sendCommand({ type: "load_slide", slide_id: s.id });
          });
        } else {
          sendCommand({ type: "load_slide", slide_id: s.id });
        }
      });
      slidesListEl.appendChild(btn);
    });
    slidesListEl.scrollTop = prevSlidesScrollTop;
  } else {
    slidesListEl.querySelectorAll(".slide-thumb").forEach((btn) => {
      const isCur = btn.getAttribute("data-slide-id") === slide.id;
      btn.classList.toggle("is-active", isCur);
      if (isCur) {
        activeSlideBtn = btn;
      }
    });
  }

  if (activeSlideBtn && typeof activeSlideBtn.scrollIntoView === "function") {
    const scrollBeh = prefersReducedMotion && prefersReducedMotion.matches ? "auto" : "smooth";
    activeSlideBtn.scrollIntoView({ block: "nearest", behavior: scrollBeh });
  }

  // Update Presenter-only Next Slide Preview card (never visible in Edit or Stage)
  if (presenterNextCardEl && presenterNextThumbEl) {
    const nextIdx = sIdx + 1;
    const hasNext = nextIdx >= 0 && nextIdx < deck.slides.length;
    presenterNextCardEl.classList.toggle("is-end", !hasNext);
    presenterNextThumbEl.textContent = "";
    if (hasNext) {
      const nextSlide = deck.slides[nextIdx];
      if (presenterNextNumEl) {
        presenterNextNumEl.textContent = `${String(nextIdx + 1).padStart(2, "0")} / ${String(
          deck.slides.length
        ).padStart(2, "0")}`;
      }
      if (presenterNextTitleEl) {
        presenterNextTitleEl.textContent = nextSlide.title || `Slide ${nextIdx + 1}`;
      }
      const nextPdfEl = (nextSlide.elements || []).find(
        (e) => (e.type === "pdf_hotspot" || e.type === "diagram_hotspot") && e.asset_path
      );
      if (nextPdfEl && isConnected) {
        const img = document.createElement("img");
        img.setAttribute(
          "src",
          `/deck-pdf-page?asset=${encodeURIComponent(nextPdfEl.asset_path)}&page=${Math.max(
            1,
            Number(nextPdfEl.page) || 1
          )}&w=420`
        );
        img.setAttribute("alt", nextSlide.title || `Slide ${nextIdx + 1}`);
        img.addEventListener("error", () => {
          if (!presenterNextThumbEl) return;
          presenterNextThumbEl.textContent = "";
          const fallback = document.createElement("span");
          fallback.className = "presenter-next-end mono";
          fallback.textContent = nextSlide.title || `SLIDE ${nextIdx + 1}`;
          presenterNextThumbEl.appendChild(fallback);
        });
        presenterNextThumbEl.appendChild(img);
      } else {
        const label = document.createElement("span");
        label.className = "presenter-next-end mono";
        label.textContent = nextSlide.title || `SLIDE ${nextIdx + 1}`;
        presenterNextThumbEl.appendChild(label);
      }
    } else {
      if (presenterNextNumEl) presenterNextNumEl.textContent = "LAST";
      if (presenterNextTitleEl) presenterNextTitleEl.textContent = "End of presentation";
      const endLbl = document.createElement("span");
      endLbl.className = "presenter-next-end mono";
      endLbl.textContent = "END OF PRESENTATION";
      presenterNextThumbEl.appendChild(endLbl);
    }
  }

  // Preload adjacent slides (N+1, N-1) so stepping forward/backward renders instantaneously
  preloadSlideAtIndex(sIdx + 1);
  preloadSlideAtIndex(sIdx - 1);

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
      ? "No cues on this slide yet. Use 'Spotlight Zoom' above to draw a focus area, or click 'Auto-Detect'."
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

  syncPresenterTimerAndBlackout();
  updateFocusClasses();
  if (window.__cfNotifyHostState) window.__cfNotifyHostState();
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
  const themeTxt = stageTheme === "studio-dark" ? "Dark Stage" : "Paper Stage";
  if (themeLabelEl) {
    themeLabelEl.textContent = themeTxt;
  }
  const settingsThemeBtn = document.getElementById("settings-theme-toggle");
  if (settingsThemeBtn) {
    settingsThemeBtn.textContent = themeTxt;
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

  function notifyNativeHostState() {
    const nativeHost =
      window.webkit && window.webkit.messageHandlers && window.webkit.messageHandlers.cueframeHost;
    if (nativeHost) {
      try {
        nativeHost.postMessage({
          action: "state_heartbeat",
          slide_id: activeSlideId || "",
          mode: currentMode || "edit",
          presenting: Boolean(isPresenting),
        });
      } catch (_) {}
    }
  }
  window.__cfNotifyHostState = notifyNativeHostState;

  function setReconnectBanner(visible, text) {
    const banner = document.getElementById("engine-reconnect-banner");
    const lbl = document.getElementById("engine-reconnect-text");
    if (!banner) return;
    if (text && lbl) lbl.textContent = text;
    banner.classList.toggle("is-hidden", !visible);
  }

  function connectLiveSocket() {
    if (reconnectTimer !== null) {
      clearTimeout(reconnectTimer);
      reconnectTimer = null;
    }
    const socket = new WebSocket(`ws://${window.location.host}/ws`);
    ws = socket;

    socket.addEventListener("open", () => {
      reconnectDelayMs = 600;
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
        const wasDisconnected = !isConnected && hasReceivedInitialSync;
        isConnected = true;
        setReconnectBanner(false);
        connBadgeEl.textContent = "ENGINE LIVE";
        connBadgeEl.classList.add("is-connected");

        // Avoid interrupting text input focus in Edit mode on our own live_sync echo,
        // while ALWAYS keeping Stage & Presenter windows synchronized in real time!
        if (msg.live_sync && hasReceivedInitialSync && currentMode === "edit") {
          const score = typeof msg.readiness_score === "number" ? msg.readiness_score : 100;
          renderPreflight(score, msg.diagnostics_count || 0, msg.diagnostics);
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

        const preservedSlideId = activeSlideId;
        if (!restoredDraft) {
          deck = msg.deck;
          if (
            wasDisconnected &&
            pendingSlideResync &&
            currentMode !== "stage" &&
            preservedSlideId &&
            deck.slides.some((s) => s.id === preservedSlideId)
          ) {
            activeSlideId = preservedSlideId;
          } else {
            activeSlideId = msg.slide_id || deck.slides[0].id;
          }
        }
        stageTheme = deck.theme || "studio-dark";
        activeTargetId = restoredDraft ? null : (msg.target_id || null);
        isFrozen = Boolean(msg.frozen);

        const score = typeof msg.readiness_score === "number" ? msg.readiness_score : 100;
        renderPreflight(score, msg.diagnostics_count || 0, msg.diagnostics);
        if (asrEngineLabelEl && msg.asr_engine) {
          asrEngineLabelEl.textContent = msg.asr_engine;
        }

        rebuildSlideDom();
        notifyNativeHostState();
        // If Presenter navigated locally while engine was restarting, push the current slide back
        // so the engine and Stage synchronize immediately!
        if (wasDisconnected && pendingSlideResync && currentMode !== "stage" && activeSlideId) {
          pendingSlideResync = false;
          sendCommand({ type: "load_slide", slide_id: activeSlideId });
        } else {
          pendingSlideResync = false;
        }
        if (openHubOnConnect) {
          openHubOnConnect = false;
          openProjectHub();
        } else if (window.__cfMaybeStartFirstLaunchTour) {
          window.__cfMaybeStartFirstLaunchTour();
        }
        return;
      }

      if (msg.type === "audio_devices" && Array.isArray(msg.devices)) {
        renderAudioDevicesList(msg);
        return;
      }

      if (msg.type === "stage_blackout") {
        applyStageBlackout(Boolean(msg.enabled));
        return;
      }

      if (msg.type === "noise_calibration_started") {
        if (noiseCalibTextEl) {
          noiseCalibTextEl.textContent = "Stay quiet (2s)…";
        }
        if (settingsNoiseCalibTextEl) {
          settingsNoiseCalibTextEl.textContent = "Stay quiet (2s)…";
        }
        if (calibrateNoiseBtnEl) calibrateNoiseBtnEl.disabled = true;
        if (settingsCalibrateNoiseBtnEl) settingsCalibrateNoiseBtnEl.disabled = true;
        return;
      }

      if (msg.type === "noise_calibrated") {
        if (calibrateNoiseBtnEl) calibrateNoiseBtnEl.disabled = false;
        if (settingsCalibrateNoiseBtnEl) settingsCalibrateNoiseBtnEl.disabled = false;
        const thr = typeof msg.threshold === "number" ? msg.threshold.toFixed(3) : "0.010";
        if (noiseGateLabelEl) noiseGateLabelEl.textContent = `${thr} RMS`;
        if (settingsNoiseGateLabelEl) settingsNoiseGateLabelEl.textContent = `${thr} RMS`;
        if (noiseCalibTextEl) noiseCalibTextEl.textContent = `Calibrated ✓ (${thr})`;
        if (settingsNoiseCalibTextEl) settingsNoiseCalibTextEl.textContent = `Calibrated ✓ (${thr})`;
        setTimeout(() => {
          if (noiseCalibTextEl) noiseCalibTextEl.textContent = "Calibrate Room Noise (2s)";
          if (settingsNoiseCalibTextEl) {
            settingsNoiseCalibTextEl.textContent = "Calibrate Room Noise (2s)";
          }
        }, 2800);
        return;
      }

      if (msg.type === "slide_changed" && msg.slide_id) {
        if (deck && Array.isArray(deck.slides) && deck.slides.some((s) => s.id === msg.slide_id)) {
          const changed = activeSlideId !== msg.slide_id;
          activeSlideId = msg.slide_id;
          activeTargetId = null;
          activeConfidence = null;
          if (typeof msg.readiness_score === "number" || typeof msg.diagnostics_count === "number") {
            renderPreflight(msg.readiness_score, msg.diagnostics_count, msg.diagnostics);
          }
          if (changed) {
            rebuildSlideDom();
          } else {
            updateFocusClasses();
          }
          notifyNativeHostState();
        }
        return;
      }

      if (msg.type === "engine_status") {
        if (typeof msg.rms === "number") {
          const vuStr = formatVu(msg.rms);
          vuMeterEl.textContent = vuStr;
          if (window.__cfOnRehearsalVu) window.__cfOnRehearsalVu(vuStr);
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
          if (settingsAutoAdvanceBtnEl) {
            settingsAutoAdvanceBtnEl.textContent = isAutoAdvanceEnabled ? "ON" : "OFF";
            settingsAutoAdvanceBtnEl.classList.toggle("is-primary", isAutoAdvanceEnabled);
            settingsAutoAdvanceBtnEl.classList.toggle("is-secondary", !isAutoAdvanceEnabled);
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
        if (window.__cfOnRehearsalTranscript) {
          window.__cfOnRehearsalTranscript(msg);
        }
        return;
      }

      if (msg.type === "focus_target") {
        activeTargetId = msg.target_id || null;
        activeConfidence = typeof msg.confidence === "number" ? msg.confidence : null;
        if (typeof msg.latency_us === "number" && msg.latency_us > 0) {
          latencyLabelEl.textContent = `${msg.latency_us} us`;
        }
        if (window.__cfOnRehearsalFocus) {
          window.__cfOnRehearsalFocus(msg);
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
      connBadgeEl.textContent = wasConnected ? "RECONNECTING" : "OFFLINE";
      connBadgeEl.classList.remove("is-connected");
      if (wasConnected || hasReceivedInitialSync) {
        if (currentMode !== "stage") {
          setReconnectBanner(
            true,
            "Engine disconnected — reconnecting automatically… Keyboard & clicker navigation remain active."
          );
        }
        inspTranscriptEl.textContent = "Reconnecting to local engine… Keyboard controls stay active.";
        const delay = reconnectDelayMs;
        reconnectDelayMs = Math.min(4000, Math.round(reconnectDelayMs * 1.7));
        reconnectTimer = setTimeout(connectLiveSocket, delay);
      } else {
        inspTranscriptEl.textContent =
          "Engine offline — Studio & keyboard navigation remain usable.";
      }
    });
  }

  connectLiveSocket();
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
    syncPresenterTimerAndBlackout();
    updateFocusClasses();
    if (window.__cfNotifyHostState) window.__cfNotifyHostState();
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
const audioLangSelectEl = document.getElementById("audio-lang-select");
const audioLangEffectiveEl = document.getElementById("audio-lang-effective");
const audioLangNoteEl = document.getElementById("audio-lang-note");
const settingsAudioLangEffectiveEl = document.getElementById("settings-audio-lang-effective");
const settingsAsrEngineValEl = document.getElementById("settings-asr-engine-val");
const audioMicWarnEl = document.getElementById("audio-mic-warn");
const stageBlackoutCurtainEl = document.getElementById("stage-blackout-curtain");
const voiceRehearsalBtnEl = document.getElementById("btn-voice-rehearsal");
const preflightRehearsalBtnEl = document.getElementById("btn-preflight-rehearsal");
const rehearsalModalEl = document.getElementById("rehearsal-modal");
const rehearsalTimerEl = document.getElementById("rehearsal-timer");
const rehearsalPromptCardEl = document.getElementById("rehearsal-prompt-card");
const rehearsalStepLabelEl = document.getElementById("rehearsal-step-label");
const rehearsalPromptPhraseEl = document.getElementById("rehearsal-prompt-phrase");
const rehearsalPromptHintEl = document.getElementById("rehearsal-prompt-hint");
const rehearsalSkipBtnEl = document.getElementById("btn-rehearsal-skip");
const rehearsalMicLabelEl = document.getElementById("rehearsal-mic-label");
const rehearsalLangLabelEl = document.getElementById("rehearsal-lang-label");
const rehearsalTranscriptEl = document.getElementById("rehearsal-transcript");
const rehearsalStatsEl = document.getElementById("rehearsal-stats");
const rehearsalListEl = document.getElementById("rehearsal-list");
const rehearsalCloseBtnEl = document.getElementById("btn-rehearsal-close");
const rehearsalToggleBtnEl = document.getElementById("btn-rehearsal-toggle");
const calibrateNoiseBtnEl = document.getElementById("btn-calibrate-noise");
const noiseCalibTextEl = document.getElementById("noise-calib-text");
const noiseGateLabelEl = document.getElementById("noise-gate-label");

const projectHubEl = document.getElementById("project-hub");
const hubGridEl = document.getElementById("hub-projects-grid");
const hubWorkspacePathEl = document.getElementById("hub-workspace-path");
const hubStatusBarEl = document.getElementById("hub-status-bar");
const hubImportBtnEl = document.getElementById("btn-hub-import");
const hubSearchInputEl = document.getElementById("hub-search-input");
const settingsAudioSelectEl = document.getElementById("settings-audio-device-select");
const settingsAudioLangSelectEl = document.getElementById("settings-audio-lang-select");
let isStageBlackedOut = false;

function applyStageBlackout(enabled) {
  isStageBlackedOut = Boolean(enabled);
  if (stageBlackoutCurtainEl) {
    stageBlackoutCurtainEl.classList.toggle("is-hidden", !isStageBlackedOut);
  }
}
const settingsCalibrateNoiseBtnEl = document.getElementById("settings-calibrate-noise");
const settingsNoiseCalibTextEl = document.getElementById("settings-noise-calib-text");
const settingsNoiseGateLabelEl = document.getElementById("settings-noise-gate-label");
const settingsAutoAdvanceBtnEl = document.getElementById("settings-auto-advance-toggle");
const settingsThemeBtnEl = document.getElementById("settings-theme-toggle");
const settingsWorkspacePathEl = document.getElementById("settings-workspace-path");
let cachedHubProjectsData = null;

function populateAudioSelect(selectEl, payload) {
  if (!selectEl || !payload || !Array.isArray(payload.devices)) return;
  selectEl.textContent = "";
  const defOpt = document.createElement("option");
  defOpt.value = "";
  defOpt.textContent = "System Default Microphone";
  selectEl.appendChild(defOpt);
  payload.devices.forEach((d) => {
    const opt = document.createElement("option");
    opt.value = d.uid || "";
    opt.textContent = d.is_default ? `${d.name} (Default)` : d.name;
    selectEl.appendChild(opt);
  });
  if (typeof payload.active_uid === "string") {
    selectEl.value = payload.active_uid;
  }
}

function renderAudioDevicesList(payload) {
  if (!payload || !Array.isArray(payload.devices)) {
    return;
  }
  populateAudioSelect(audioDeviceSelectEl, payload);
  populateAudioSelect(settingsAudioSelectEl, payload);
  if (typeof payload.active_language === "string") {
    activeEngineLanguage = payload.active_language || "auto";
    const norm = activeEngineLanguage.toLowerCase();
    const langVal = norm.startsWith("it")
      ? "it"
      : norm.startsWith("en")
        ? "en"
        : "auto";
    if (audioLangSelectEl) audioLangSelectEl.value = langVal;
    if (settingsAudioLangSelectEl) settingsAudioLangSelectEl.value = langVal;
    const effLabel = `Active: ${activeEngineLanguage}`;
    if (audioLangEffectiveEl) audioLangEffectiveEl.textContent = effLabel;
    if (settingsAudioLangEffectiveEl) settingsAudioLangEffectiveEl.textContent = effLabel;
    if (rehearsalLangLabelEl) rehearsalLangLabelEl.textContent = `LANG: ${activeEngineLanguage}`;
  }
  const canSwitchLang = payload.language_switch_supported !== false;
  if (audioLangSelectEl) audioLangSelectEl.disabled = !canSwitchLang;
  if (settingsAudioLangSelectEl) settingsAudioLangSelectEl.disabled = !canSwitchLang;
  if (audioLangNoteEl) {
    const note =
      typeof payload.language_error === "string" && payload.language_error.length > 0
        ? payload.language_error
        : !canSwitchLang
          ? "Language switching unavailable while voice engine is offline."
          : payload.asr_backend === "apple"
            ? "Apple Speech backend: switches recognizer locale on-device."
            : "";
    audioLangNoteEl.textContent = note;
    audioLangNoteEl.classList.toggle("is-hidden", !note);
  }
  if (settingsAsrEngineValEl && payload.asr_label) {
    settingsAsrEngineValEl.textContent =
      payload.asr_backend === "whisper"
        ? `Whisper.cpp · Apple Metal GPU (${activeEngineLanguage})`
        : payload.asr_backend === "apple"
          ? `Apple Neural Engine (${activeEngineLanguage})`
          : "Manual Mode (Voice Engine Offline)";
  }
  if (audioMicWarnEl) {
    const micOff = payload.mic_available === false;
    const asrOff = payload.asr_available === false;
    audioMicWarnEl.classList.toggle("is-hidden", !micOff && !asrOff);
    if (asrOff) {
      audioMicWarnEl.textContent =
        "Speech recognition unavailable — Studio, Presenter & keyboard/clicker controls remain fully usable.";
      statusDotEl.classList.add("is-frozen");
      statusTextEl.textContent = "VOICE OFF";
    } else if (micOff) {
      audioMicWarnEl.textContent =
        "Microphone unavailable — grant access in macOS Privacy & Security, or use keyboard/clicker controls.";
      statusDotEl.classList.add("is-frozen");
      statusTextEl.textContent = "MIC OFF";
    }
  }
  if (typeof payload.noise_threshold === "number") {
    const label = `${payload.noise_threshold.toFixed(3)} RMS`;
    if (noiseGateLabelEl) noiseGateLabelEl.textContent = label;
    if (settingsNoiseGateLabelEl) settingsNoiseGateLabelEl.textContent = label;
  }
}

// ---------------------------------------------------------------------------
// 60-Second Guided Live Voice Check (Step-by-Step Read-Aloud Soundcheck)
// ---------------------------------------------------------------------------
let rehearsalActive = false;
let rehearsalSecondsLeft = 60;
let rehearsalInterval = null;
let rehearsalItems = []; // [{ slideId, slideIdx, targetId, label, triggers, promptPhrase, status, note, bestConf, isMicProbe }]
let rehearsalCurrentIdx = 0;

function formatReadAloudPrompt(label, triggers) {
  const mainTrig =
    Array.isArray(triggers) && triggers.length > 0 && triggers[0].trim()
      ? triggers[0].trim()
      : String(label || "this section").trim();
  const normLang = String(activeEngineLanguage || "auto").toLowerCase();
  if (normLang.startsWith("it")) {
    return `"Qui vediamo ${mainTrig}"`;
  }
  return `"Let's look at ${mainTrig}"`;
}

function buildRehearsalItems() {
  const curSlide = getActiveSlide();
  const items = [];
  if (!curSlide) return items;
  const flat = getSlideTargetsFlat(curSlide);
  const sIdx = deck.slides.findIndex((s) => s.id === curSlide.id);
  flat.forEach(({ target }) => {
    const trigs = Array.isArray(target.triggers) ? target.triggers : [];
    items.push({
      slideId: curSlide.id,
      slideIdx: sIdx,
      targetId: target.id,
      label: target.label || target.id,
      triggers: trigs,
      promptPhrase: formatReadAloudPrompt(target.label || target.id, trigs),
      status: "missed", // "matched" | "ambiguous" | "missed"
      note: "Waiting to be spoken",
      bestConf: 0,
      isMicProbe: false,
    });
  });
  if (items.length === 0) {
    const isIt = String(activeEngineLanguage || "auto").toLowerCase().startsWith("it");
    items.push({
      slideId: curSlide.id,
      slideIdx: sIdx,
      targetId: "__mic_probe__",
      label: "Microphone & Speech Recognition Check",
      triggers: isIt ? ["prova microfono uno due tre"] : ["testing microphone one two three"],
      promptPhrase: isIt
        ? `"Prova microfono uno due tre, siamo pronti per iniziare"`
        : `"Testing microphone one two three, ready to begin the talk"`,
      status: "missed",
      note: "No cues on this slide — verifies live mic & Whisper transcription",
      bestConf: 0,
      isMicProbe: true,
    });
  }
  return items;
}

function advanceRehearsalCursor() {
  if (rehearsalItems.length === 0) return;
  // Find the next item not yet matched (wrapping around)
  for (let offset = 1; offset <= rehearsalItems.length; offset += 1) {
    const idx = (rehearsalCurrentIdx + offset) % rehearsalItems.length;
    if (rehearsalItems[idx].status !== "matched") {
      rehearsalCurrentIdx = idx;
      return;
    }
  }
  // All cues matched! Finish cleanly.
  if (rehearsalActive) {
    stopVoiceRehearsal();
    if (rehearsalTranscriptEl) {
      rehearsalTranscriptEl.textContent = "All cues verified cleanly — you are ready to present!";
    }
  }
}

function renderRehearsalUi() {
  if (!rehearsalModalEl) return;
  if (rehearsalTimerEl) {
    const m = Math.floor(rehearsalSecondsLeft / 60);
    const s = rehearsalSecondsLeft % 60;
    rehearsalTimerEl.textContent = `${String(m).padStart(2, "0")}:${String(s).padStart(2, "0")}`;
    rehearsalTimerEl.classList.toggle("is-running", rehearsalActive);
  }
  if (rehearsalToggleBtnEl) {
    rehearsalToggleBtnEl.textContent = rehearsalActive
      ? "Stop Check"
      : rehearsalSecondsLeft < 60
        ? "Restart 60s Check"
        : "Start 60s Check";
  }
  if (rehearsalLangLabelEl) {
    rehearsalLangLabelEl.textContent = `LANG: ${activeEngineLanguage}`;
  }
  const matched = rehearsalItems.filter((x) => x.status === "matched").length;
  const ambiguous = rehearsalItems.filter((x) => x.status === "ambiguous").length;
  const missed = rehearsalItems.filter((x) => x.status === "missed").length;
  const allDone = rehearsalItems.length > 0 && matched === rehearsalItems.length;

  // Guided read-aloud teleprompter card
  if (rehearsalPromptCardEl && rehearsalStepLabelEl && rehearsalPromptPhraseEl) {
    rehearsalPromptCardEl.classList.toggle("is-complete", allDone);
    if (allDone) {
      rehearsalStepLabelEl.textContent = `COMPLETE · ${matched}/${rehearsalItems.length} VERIFIED`;
      rehearsalPromptPhraseEl.textContent = "All cues recognized cleanly — ready for live stage!";
      if (rehearsalPromptHintEl) {
        rehearsalPromptHintEl.textContent = "Your microphone, room noise gate, and triggers are working.";
      }
      if (rehearsalSkipBtnEl) rehearsalSkipBtnEl.classList.add("is-hidden");
    } else if (rehearsalItems.length > 0) {
      const cur = rehearsalItems[Math.min(rehearsalCurrentIdx, rehearsalItems.length - 1)];
      rehearsalStepLabelEl.textContent = rehearsalActive
        ? `STEP ${rehearsalCurrentIdx + 1} OF ${rehearsalItems.length} · READ ALOUD NOW`
        : `STEP ${rehearsalCurrentIdx + 1} OF ${rehearsalItems.length} · PHRASE TO READ`;
      rehearsalPromptPhraseEl.textContent = cur.promptPhrase;
      if (rehearsalPromptHintEl) {
        const altTrigs =
          cur.triggers.length > 1 ? ` · Alternatives: ${cur.triggers.slice(1).join(", ")}` : "";
        rehearsalPromptHintEl.textContent = `Target: ${cur.label}${altTrigs}`;
      }
      if (rehearsalSkipBtnEl) {
        rehearsalSkipBtnEl.classList.toggle("is-hidden", !rehearsalActive || rehearsalItems.length <= 1);
      }
    }
  }

  if (rehearsalStatsEl) {
    rehearsalStatsEl.textContent = "";
    [
      { text: `${matched} matched`, cls: "is-ok" },
      { text: `${ambiguous} ambiguous`, cls: ambiguous > 0 ? "is-review" : "" },
      { text: `${missed} missed`, cls: missed > 0 ? "is-missed" : "" },
    ].forEach((st) => {
      const pill = document.createElement("span");
      pill.className = `cf-stat-pill mono${st.cls ? ` ${st.cls}` : ""}`;
      pill.textContent = st.text;
      rehearsalStatsEl.appendChild(pill);
    });
  }

  if (rehearsalListEl) {
    rehearsalListEl.textContent = "";
    rehearsalItems.forEach((it, idx) => {
      const isCur = idx === rehearsalCurrentIdx && !allDone;
      const row = document.createElement("div");
      row.className = `cf-modal-row is-clickable${isCur ? " is-current" : ""}`;
      row.addEventListener("click", () => {
        rehearsalCurrentIdx = idx;
        renderRehearsalUi();
      });
      const main = document.createElement("div");
      main.className = "cf-modal-row-main";
      const title = document.createElement("div");
      title.className = "cf-modal-row-title";
      title.textContent = `${idx + 1}. ${it.label}`;
      const sub = document.createElement("div");
      sub.className = "cf-modal-row-sub";
      sub.textContent = `Say: ${it.promptPhrase} · ${it.note}`;
      main.appendChild(title);
      main.appendChild(sub);

      const badge = document.createElement("span");
      badge.className =
        it.status === "matched"
          ? "cf-row-badge is-ok"
          : it.status === "ambiguous"
            ? "cf-row-badge is-review"
            : "cf-row-badge is-missed";
      badge.textContent =
        it.status === "matched"
          ? `MATCHED (${Math.round(it.bestConf * 100)}%)`
          : it.status === "ambiguous"
            ? "AMBIGUOUS"
            : isCur && rehearsalActive
              ? "LISTENING…"
              : "MISSED";
      row.appendChild(main);
      row.appendChild(badge);
      rehearsalListEl.appendChild(row);
    });
  }
}

function stopVoiceRehearsal() {
  rehearsalActive = false;
  if (rehearsalInterval !== null) {
    clearInterval(rehearsalInterval);
    rehearsalInterval = null;
  }
  renderRehearsalUi();
}

function startVoiceRehearsal() {
  if (!isConnected) {
    if (rehearsalTranscriptEl) {
      rehearsalTranscriptEl.textContent = "Engine offline — connect live microphone to run check.";
    }
    return;
  }
  rehearsalItems = buildRehearsalItems();
  rehearsalCurrentIdx = 0;
  rehearsalSecondsLeft = 60;
  rehearsalActive = true;
  if (isFrozen) {
    toggleFreeze();
  }
  if (rehearsalTranscriptEl) {
    rehearsalTranscriptEl.textContent = "Listening — read the highlighted phrase above aloud…";
  }
  if (rehearsalInterval !== null) clearInterval(rehearsalInterval);
  rehearsalInterval = setInterval(() => {
    rehearsalSecondsLeft -= 1;
    if (rehearsalSecondsLeft <= 0) {
      rehearsalSecondsLeft = 0;
      stopVoiceRehearsal();
      if (rehearsalTranscriptEl) {
        rehearsalTranscriptEl.textContent = "60s Voice Check complete — review missed or ambiguous cues below.";
      }
      return;
    }
    renderRehearsalUi();
  }, 1000);
  renderRehearsalUi();
}

function openVoiceRehearsalModal() {
  closeTopbarPopovers();
  rehearsalItems = buildRehearsalItems();
  rehearsalCurrentIdx = 0;
  rehearsalSecondsLeft = 60;
  rehearsalActive = false;
  if (rehearsalModalEl) {
    rehearsalModalEl.classList.remove("is-hidden");
  }
  renderRehearsalUi();
}

function closeVoiceRehearsalModal() {
  stopVoiceRehearsal();
  if (rehearsalModalEl) {
    rehearsalModalEl.classList.add("is-hidden");
  }
}

window.__cfOnRehearsalVu = (vuStr) => {
  if (rehearsalMicLabelEl && rehearsalModalEl && !rehearsalModalEl.classList.contains("is-hidden")) {
    rehearsalMicLabelEl.textContent = vuStr;
  }
};

window.__cfOnRehearsalTranscript = (msg) => {
  if (!rehearsalActive) return;
  if (rehearsalTranscriptEl && msg.text) {
    rehearsalTranscriptEl.textContent = `"${msg.text}"`;
  }
  // Built-in mic & ASR probe when slide has no cues yet: passes once Whisper hears >= 3 words
  const probe = rehearsalItems.find((x) => x.isMicProbe);
  if (probe && msg.text && msg.text.trim().split(/\s+/).length >= 3 && probe.status !== "matched") {
    probe.status = "matched";
    probe.bestConf = 1.0;
    probe.note = `Heard cleanly: "${msg.text.trim().slice(0, 44)}"`;
    advanceRehearsalCursor();
    renderRehearsalUi();
    return;
  }
  if (msg.target_id) {
    const idx = rehearsalItems.findIndex((x) => x.targetId === msg.target_id);
    if (idx >= 0) {
      const item = rehearsalItems[idx];
      const conf = typeof msg.confidence === "number" ? msg.confidence : 0;
      const margin = typeof msg.margin === "number" ? msg.margin : 1.0;
      item.bestConf = Math.max(item.bestConf, conf);
      if (margin < 0.08 && item.status !== "matched") {
        item.status = "ambiguous";
        item.note = `Low separation margin (${margin.toFixed(2)}) — overlaps another cue`;
      } else if (conf >= 0.55 && margin >= 0.08) {
        const wasMatched = item.status === "matched";
        item.status = "matched";
        item.note = `Matched via "${(msg.text || "").slice(0, 36)}"`;
        if (!wasMatched && idx === rehearsalCurrentIdx) {
          advanceRehearsalCursor();
        }
      } else if (conf >= 0.35 && item.status === "missed") {
        item.status = "ambiguous";
        item.note = `Weak match (${Math.round(conf * 100)}%) — refine or calibrate trigger`;
      }
      renderRehearsalUi();
    }
  }
};

window.__cfOnRehearsalFocus = (msg) => {
  if (!rehearsalActive || !msg.target_id) return;
  const idx = rehearsalItems.findIndex((x) => x.targetId === msg.target_id);
  if (idx >= 0) {
    const item = rehearsalItems[idx];
    const conf = typeof msg.confidence === "number" ? msg.confidence : 0.85;
    item.bestConf = Math.max(item.bestConf, conf);
    const wasMatched = item.status === "matched";
    if (item.status !== "ambiguous") {
      item.status = "matched";
      item.note = "Triggered live on Stage";
      if (!wasMatched && idx === rehearsalCurrentIdx) {
        advanceRehearsalCursor();
      }
    }
    renderRehearsalUi();
  }
};

if (voiceRehearsalBtnEl) voiceRehearsalBtnEl.addEventListener("click", openVoiceRehearsalModal);
if (preflightRehearsalBtnEl) {
  preflightRehearsalBtnEl.addEventListener("click", openVoiceRehearsalModal);
}
if (rehearsalCloseBtnEl) rehearsalCloseBtnEl.addEventListener("click", closeVoiceRehearsalModal);
if (rehearsalSkipBtnEl) {
  rehearsalSkipBtnEl.addEventListener("click", () => {
    const cur = rehearsalItems[rehearsalCurrentIdx];
    if (cur && cur.status !== "matched") {
      cur.note = "Skipped — try simplifying or calibrating its trigger";
    }
    advanceRehearsalCursor();
    renderRehearsalUi();
  });
}
if (rehearsalToggleBtnEl) {
  rehearsalToggleBtnEl.addEventListener("click", () => {
    if (rehearsalActive) {
      stopVoiceRehearsal();
    } else {
      startVoiceRehearsal();
    }
  });
}

if (audioDeviceSelectEl) {
  audioDeviceSelectEl.addEventListener("change", () => {
    sendCommand({ type: "select_audio_device", device_uid: audioDeviceSelectEl.value || "" });
  });
}
if (settingsAudioSelectEl) {
  settingsAudioSelectEl.addEventListener("change", () => {
    sendCommand({ type: "select_audio_device", device_uid: settingsAudioSelectEl.value || "" });
  });
}
if (audioLangSelectEl) {
  audioLangSelectEl.addEventListener("change", () => {
    const lang = audioLangSelectEl.value || "auto";
    if (settingsAudioLangSelectEl) settingsAudioLangSelectEl.value = lang;
    sendCommand({ type: "set_language", language: lang });
  });
}
if (settingsAudioLangSelectEl) {
  settingsAudioLangSelectEl.addEventListener("change", () => {
    const lang = settingsAudioLangSelectEl.value || "auto";
    if (audioLangSelectEl) audioLangSelectEl.value = lang;
    sendCommand({ type: "set_language", language: lang });
  });
}

if (calibrateNoiseBtnEl) {
  calibrateNoiseBtnEl.addEventListener("click", () => {
    sendCommand({ type: "calibrate_noise_floor" });
  });
}
if (settingsCalibrateNoiseBtnEl) {
  settingsCalibrateNoiseBtnEl.addEventListener("click", () => {
    sendCommand({ type: "calibrate_noise_floor" });
  });
}
if (settingsAutoAdvanceBtnEl) {
  settingsAutoAdvanceBtnEl.addEventListener("click", () => {
    isAutoAdvanceEnabled = !isAutoAdvanceEnabled;
    if (autoAdvanceBtnEl) autoAdvanceBtnEl.classList.toggle("is-active", isAutoAdvanceEnabled);
    if (autoAdvanceStateEl) autoAdvanceStateEl.textContent = isAutoAdvanceEnabled ? "ON" : "OFF";
    settingsAutoAdvanceBtnEl.textContent = isAutoAdvanceEnabled ? "ON" : "OFF";
    settingsAutoAdvanceBtnEl.classList.toggle("is-primary", isAutoAdvanceEnabled);
    settingsAutoAdvanceBtnEl.classList.toggle("is-secondary", !isAutoAdvanceEnabled);
    sendCommand({ type: "set_auto_advance", enabled: isAutoAdvanceEnabled });
  });
}
if (settingsThemeBtnEl) {
  settingsThemeBtnEl.addEventListener("click", () => {
    stageTheme = stageTheme === "studio-dark" ? "paper-crisp" : "studio-dark";
    updateFocusClasses();
  });
}

function setHubTab(tabName) {
  document.querySelectorAll("[data-hub-tab]").forEach((btn) => {
    btn.classList.toggle("is-active", btn.getAttribute("data-hub-tab") === tabName);
  });
  document.querySelectorAll("[data-hub-panel]").forEach((panel) => {
    panel.classList.toggle("is-hidden", panel.getAttribute("data-hub-panel") !== tabName);
  });
  if (tabName === "settings" && isConnected) {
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

document.querySelectorAll("[data-hub-tab]").forEach((btn) => {
  btn.addEventListener("click", () => {
    setHubTab(btn.getAttribute("data-hub-tab") || "projects");
  });
});

if (hubSearchInputEl) {
  hubSearchInputEl.addEventListener("input", () => {
    if (cachedHubProjectsData) {
      renderHubProjects(cachedHubProjectsData);
    }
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
  document.body.classList.remove("is-hub-open");
  if (projectHubEl) {
    projectHubEl.classList.add("is-hidden");
  }
  if (window.__cfMaybeStartFirstLaunchTour) {
    window.__cfMaybeStartFirstLaunchTour();
  }
}

function renderHubProjects(data) {
  if (!hubGridEl) return;
  cachedHubProjectsData = data;
  if (hubWorkspacePathEl && data.workspace_dir) {
    hubWorkspacePathEl.textContent = data.workspace_dir;
  }
  if (settingsWorkspacePathEl && data.workspace_dir) {
    settingsWorkspacePathEl.textContent = data.workspace_dir;
  }
  hubGridEl.textContent = "";
  const query = hubSearchInputEl ? hubSearchInputEl.value.trim().toLowerCase() : "";
  const rawList = Array.isArray(data.projects) ? data.projects : [];
  const list = query
    ? rawList.filter(
        (p) =>
          (p.title || "").toLowerCase().includes(query) ||
          (p.filename || "").toLowerCase().includes(query)
      )
    : rawList;
  if (list.length === 0) {
    const empty = document.createElement("div");
    empty.className = "hub-empty";
    empty.textContent = query
      ? `No projects matching "${query}".`
      : "No Cueframe projects yet — click '+ Import PPTX / PDF' or drag a file here.";
    hubGridEl.appendChild(empty);
    return;
  }

  list.forEach((p) => {
    const card = document.createElement("article");
    card.className = p.is_active ? "hub-card is-active" : "hub-card";

    const thumb = document.createElement("div");
    thumb.className = "hub-card-thumb";

    const buildVectorCover = () => {
      const cover = document.createElement("div");
      cover.className = "hub-cover-art";

      const topRow = document.createElement("div");
      topRow.className = "hub-cover-top";
      const ns = "http://www.w3.org/2000/svg";
      const logo = document.createElementNS(ns, "svg");
      logo.setAttribute("viewBox", "0 0 100 70");
      logo.setAttribute("class", "hub-cover-logo");
      const p1 = document.createElementNS(ns, "polygon");
      p1.setAttribute("points", "0,0 72,0 39,49 0,49");
      p1.setAttribute("fill", "#f4f4f5");
      const p2 = document.createElementNS(ns, "polygon");
      p2.setAttribute("points", "68,19 100,19 100,70 34,70");
      p2.setAttribute("fill", "#f4f4f5");
      logo.appendChild(p1);
      logo.appendChild(p2);

      const kindTag = document.createElement("span");
      kindTag.className = "hub-cover-tag mono";
      kindTag.textContent = `${p.slide_count || 1} SLIDES · ${p.target_count || 0} CUES`;
      topRow.appendChild(logo);
      topRow.appendChild(kindTag);

      const slideTitle = document.createElement("div");
      slideTitle.className = "hub-cover-heading";
      slideTitle.textContent = p.first_slide_title || p.title || p.filename;

      const graphic = document.createElementNS(ns, "svg");
      graphic.setAttribute("viewBox", "0 0 240 54");
      graphic.setAttribute("class", "hub-cover-graphic");
      if (p.preview_kind === "chart") {
        const heights = [12, 22, 34, 44, 40, 28];
        heights.forEach((h, i) => {
          const bar = document.createElementNS(ns, "rect");
          bar.setAttribute("x", String(12 + i * 36));
          bar.setAttribute("y", String(50 - h));
          bar.setAttribute("width", "24");
          bar.setAttribute("height", String(h));
          bar.setAttribute("rx", "3");
          bar.setAttribute("fill", i === 3 ? "#2563eb" : "#1e293b");
          graphic.appendChild(bar);
        });
      } else {
        const widths = [148, 196, 118, 174];
        widths.forEach((w, i) => {
          const ln = document.createElementNS(ns, "rect");
          ln.setAttribute("x", "8");
          ln.setAttribute("y", String(6 + i * 12));
          ln.setAttribute("width", String(w));
          ln.setAttribute("height", "6");
          ln.setAttribute("rx", "3");
          ln.setAttribute("fill", i === 1 ? "#2563eb" : "#1e293b");
          graphic.appendChild(ln);
        });
      }

      cover.appendChild(topRow);
      cover.appendChild(slideTitle);
      cover.appendChild(graphic);
      return cover;
    };

    if (p.preview_asset) {
      const img = document.createElement("img");
      img.setAttribute(
        "src",
        `/deck-pdf-page?asset=${encodeURIComponent(p.preview_asset)}&page=${p.preview_page || 1}&w=480`
      );
      img.setAttribute("alt", p.title || p.filename);
      img.addEventListener("error", () => {
        img.remove();
        thumb.insertBefore(buildVectorCover(), thumb.firstChild);
      });
      thumb.appendChild(img);
    } else {
      thumb.appendChild(buildVectorCover());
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
  // Auto-save any pending edits to the active .cfm before returning to the Project Hub
  if (isConnected && studioEditor && studioEditor.isDirty() && typeof studioEditor.saveDeck === "function") {
    await studioEditor.saveDeck();
  }
  projectHubEl.classList.remove("is-hidden");
  document.body.classList.add("is-hub-open");
  setHubTab("projects");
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
  if (window.__cfNotifyHostState) window.__cfNotifyHostState();
  if (!isConnected) {
    pendingSlideResync = true;
    return;
  }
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
  syncPresenterTimerAndBlackout();
  updateFocusClasses();
  if (window.__cfNotifyHostState) window.__cfNotifyHostState();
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

if (presenterTimerToggleBtnEl) {
  presenterTimerToggleBtnEl.addEventListener("click", () => {
    setTalkTimerRunning(!talkTimerRunning);
  });
}
if (presenterTimerResetBtnEl) {
  presenterTimerResetBtnEl.addEventListener("click", () => {
    resetTalkTimer();
  });
}

if (presenterNextCardEl) {
  const advanceFromNextCard = () => {
    if (!presenterNextCardEl.classList.contains("is-end")) {
      switchSlideByOffset(1);
    }
  };
  presenterNextCardEl.addEventListener("click", advanceFromNextCard);
  presenterNextCardEl.addEventListener("keydown", (ev) => {
    if (ev.key === "Enter" || ev.key === " ") {
      ev.preventDefault();
      advanceFromNextCard();
    }
  });
}

document.getElementById("freeze-toggle").addEventListener("click", toggleFreeze);
calibrateBtnEl.addEventListener("click", startCalibration);

document.getElementById("theme-toggle").addEventListener("click", () => {
  stageTheme = stageTheme === "studio-dark" ? "paper-crisp" : "studio-dark";
  syncPresenterTimerAndBlackout();
  updateFocusClasses();
  if (window.__cfNotifyHostState) window.__cfNotifyHostState();
});

function getTopOpenModal() {
  const candidates = [
    document.getElementById("tour-overlay"),
    document.getElementById("rehearsal-modal"),
    document.getElementById("update-deck-modal"),
  ];
  for (const el of candidates) {
    if (el && !el.classList.contains("is-hidden")) {
      return el;
    }
  }
  return null;
}

function trapFocusInModal(modalEl, ev) {
  const focusables = Array.from(
    modalEl.querySelectorAll(
      'button:not([disabled]):not(.is-hidden), [href], input:not([disabled]), select:not([disabled]), textarea:not([disabled]), [tabindex]:not([tabindex="-1"])'
    )
  ).filter((node) => node.offsetParent !== null);
  if (focusables.length === 0) {
    return;
  }
  const first = focusables[0];
  const last = focusables[focusables.length - 1];
  if (ev.shiftKey && (document.activeElement === first || !modalEl.contains(document.activeElement))) {
    ev.preventDefault();
    last.focus();
  } else if (!ev.shiftKey && (document.activeElement === last || !modalEl.contains(document.activeElement))) {
    ev.preventDefault();
    first.focus();
  }
}

window.addEventListener("keydown", (ev) => {
  // 1. Guard active modals (60s Voice Check, Update Deck, Guided Tour): trap Tab, close on Esc,
  //    and NEVER let presentation shortcuts (Space, arrows, 1-9, C, G, B) leak underneath!
  const openModal = getTopOpenModal();
  if (openModal) {
    if (ev.key === "Tab") {
      trapFocusInModal(openModal, ev);
      return;
    }
    if (ev.key === "Escape") {
      ev.preventDefault();
      if (openModal.id === "rehearsal-modal") {
        closeVoiceRehearsalModal();
      } else if (openModal.id === "update-deck-modal") {
        const cancelBtn = document.getElementById("btn-update-cancel");
        if (cancelBtn) cancelBtn.click();
      }
    }
    return;
  }

  // 2. Guard Project Hub Home overlay: block canvas/presentation hotkeys while browsing projects/settings
  if (document.body.classList.contains("is-hub-open")) {
    if (ev.key === "Escape") {
      closeTopbarPopovers();
    }
    return;
  }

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
  if ((ev.key === "b" || ev.key === "B") && !ev.metaKey && !ev.ctrlKey && !ev.altKey) {
    if (currentMode === "presenter" || currentMode === "stage") {
      ev.preventDefault();
      const nextState = !isStageBlackedOut;
      applyStageBlackout(nextState);
      sendCommand({ type: "set_blackout", enabled: nextState });
      return;
    }
  }
  if (ev.code === "Space") {
    ev.preventDefault();
    toggleFreeze();
    return;
  }
  if (ev.key === "c" || ev.key === "C") {
    ev.preventDefault();
    startCalibration();
    return;
  }
  if (ev.key === "ArrowRight" || ev.key === "ArrowDown") {
    ev.preventDefault();
    switchSlideByOffset(1);
    return;
  }
  if (ev.key === "ArrowLeft" || ev.key === "ArrowUp") {
    ev.preventDefault();
    switchSlideByOffset(-1);
    return;
  }
  if (ev.key === "Escape") {
    ev.preventDefault();
    closeTopbarPopovers();
    if (isStageBlackedOut) {
      applyStageBlackout(false);
      sendCommand({ type: "set_blackout", enabled: false });
      return;
    }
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
    ev.preventDefault();
    activeTargetId = null;
    activeConfidence = null;
    updateFocusClasses();
    sendCommand({ type: "manual_reset" });
    return;
  }
  const num = Number(ev.key);
  if (num >= 1 && num <= 9) {
    ev.preventDefault();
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
    onReadinessUpdated: (score, diagCount, diagnostics) => {
      renderPreflight(score, diagCount, diagnostics);
    },
    isConnected: () => isConnected,
    getSessionToken: () => sessionTokenValue,
    closeProjectHub,
  });
}

// ---------------------------------------------------------------------------
// Interactive First-Launch Spotlight Tour (100% strict CSP, WAAPI + SVG mask)
// ---------------------------------------------------------------------------
const TOUR_STORAGE_KEY = "cf_onboarding_v1_done";
const tourOverlayEl = document.getElementById("tour-overlay");
const tourSvgEl = document.getElementById("tour-svg");
const tourCutoutEl = document.getElementById("tour-cutout");
const tourRingEl = document.getElementById("tour-ring");
const tourCardEl = document.getElementById("tour-card");
const tourStepBadgeEl = document.getElementById("tour-step-badge");
const tourTitleEl = document.getElementById("tour-title");
const tourBodyEl = document.getElementById("tour-body");
const tourDotsEl = document.getElementById("tour-dots");
const tourSkipBtnEl = document.getElementById("btn-tour-skip");
const tourPrevBtnEl = document.getElementById("btn-tour-prev");
const tourNextBtnEl = document.getElementById("btn-tour-next");
const menuTourBtnEl = document.getElementById("btn-menu-tour");
const guideTourBtnEl = document.getElementById("btn-guide-tour");

const TOUR_STEPS = [
  {
    selector: "#btn-file-menu",
    title: "Import, Save & Update Decks",
    body: "Import .pptx or .pdf decks without overwriting existing projects, save portable .cfm files, or use 'Update Deck' to apply slide revisions while keeping your voice cues.",
  },
  {
    selector: "#app-ribbon",
    title: "Add Voice-Driven Effects & Charts",
    body: "Draw Spotlight Zooms, Multi-Focus comparisons, Reveal Curtains, or Flow Connectors on your slides — or open the Charts tab to animate PowerPoint bar and line charts in-place.",
  },
  {
    selector: "#target-pills",
    title: "Voice Cues & Calibration",
    body: "Every effect creates a cue here. Edit its spoken triggers in the inspector or press C (Calibrate) to teach Cueframe how you naturally pronounce technical terms.",
  },
  {
    selector: "#btn-audio-menu",
    title: "Microphone, Language & Voice Navigation",
    body: "Choose your input microphone, calibrate room noise, switch speech language (Auto / EN / IT), and toggle hands-free Auto-Slide Navigation whenever you want voice slide control.",
  },
  {
    selector: "#preflight-box",
    title: "Pre-Flight & 60s Live Voice Check",
    body: "Spot overlapping triggers automatically before your talk and run the 60s Live Voice Check to read each cue aloud with your real microphone.",
  },
  {
    selector: "#btn-present",
    title: "Present with Dual-Monitor Stage",
    body: "Start your talk fullscreen on an external projector (Stage) with Talk Timer & Next Slide Preview on your Mac (Presenter). Keyboard (1–9, arrows, G+N+Enter, B blackout) always works.",
  },
];

let tourActive = false;
let tourStepIdx = 0;

function positionTourStep(animateCard = true) {
  if (!tourActive || !tourOverlayEl || !tourCardEl) return;
  const step = TOUR_STEPS[tourStepIdx];
  if (!step) return;

  const vw = window.innerWidth;
  const vh = window.innerHeight;
  if (tourSvgEl) {
    tourSvgEl.setAttribute("viewBox", `0 0 ${vw} ${vh}`);
  }

  const targetEl = document.querySelector(step.selector);
  let rx = vw / 2 - 140;
  let ry = vh / 2 - 40;
  let rw = 280;
  let rh = 60;

  if (targetEl) {
    const rect = targetEl.getBoundingClientRect();
    if (rect.width > 0 && rect.height > 0) {
      const pad = 6;
      rx = Math.max(4, rect.left - pad);
      ry = Math.max(4, rect.top - pad);
      rw = Math.min(vw - rx - 4, rect.width + pad * 2);
      rh = Math.min(vh - ry - 4, rect.height + pad * 2);
    }
  }

  [tourCutoutEl, tourRingEl].forEach((node) => {
    if (!node) return;
    node.setAttribute("x", rx.toFixed(1));
    node.setAttribute("y", ry.toFixed(1));
    node.setAttribute("width", Math.max(0, rw).toFixed(1));
    node.setAttribute("height", Math.max(0, rh).toFixed(1));
  });

  if (tourStepBadgeEl) {
    tourStepBadgeEl.textContent = `STEP ${tourStepIdx + 1} OF ${TOUR_STEPS.length}`;
  }
  if (tourTitleEl) tourTitleEl.textContent = step.title;
  if (tourBodyEl) tourBodyEl.textContent = step.body;
  if (tourPrevBtnEl) tourPrevBtnEl.disabled = tourStepIdx === 0;
  if (tourNextBtnEl) {
    tourNextBtnEl.textContent = tourStepIdx === TOUR_STEPS.length - 1 ? "Finish" : "Next";
  }
  if (tourDotsEl) {
    tourDotsEl.textContent = "";
    TOUR_STEPS.forEach((_, idx) => {
      const d = document.createElement("span");
      d.className = idx === tourStepIdx ? "tour-dot is-active" : "tour-dot";
      tourDotsEl.appendChild(d);
    });
  }

  // Compute smart card placement (below -> above -> left -> right) clamped inside viewport
  const cardRect = tourCardEl.getBoundingClientRect();
  const cw = cardRect.width || 340;
  const ch = cardRect.height || 180;
  const gap = 14;
  let cx = rx;
  let cy = ry + rh + gap;

  if (cy + ch > vh - 16) {
    // Try placing above the highlighted element
    if (ry - gap - ch >= 16) {
      cy = ry - gap - ch;
    } else if (rx - gap - cw >= 16) {
      // Place to the left (ideal for right-hand sidebar panels!)
      cx = rx - gap - cw;
      cy = Math.max(16, Math.min(vh - ch - 16, ry));
    } else {
      cx = Math.min(vw - cw - 16, rx + rw + gap);
      cy = Math.max(16, Math.min(vh - ch - 16, ry));
    }
  }
  cx = Math.max(16, Math.min(vw - cw - 16, cx));
  cy = Math.max(16, Math.min(vh - ch - 16, cy));

  if (typeof tourCardEl.animate === "function") {
    tourCardEl.animate([{ transform: `translate3d(${cx.toFixed(1)}px, ${cy.toFixed(1)}px, 0)` }], {
      duration: animateCard ? 220 : 0,
      easing: "cubic-bezier(0.16, 1, 0.3, 1)",
      fill: "forwards",
    });
  }
}

function finishOnboardingTour() {
  tourActive = false;
  if (tourOverlayEl) tourOverlayEl.classList.add("is-hidden");
  try {
    localStorage.setItem(TOUR_STORAGE_KEY, "1");
  } catch (_) {}
}

function startOnboardingTour(force = false) {
  if (!tourOverlayEl) return;
  if (!force) {
    if (currentMode !== "edit" || document.body.classList.contains("is-hub-open")) {
      return;
    }
    try {
      if (localStorage.getItem(TOUR_STORAGE_KEY) === "1") {
        return;
      }
    } catch (_) {}
  } else {
    if (document.body.classList.contains("is-hub-open")) {
      document.body.classList.remove("is-hub-open");
      if (projectHubEl) projectHubEl.classList.add("is-hidden");
    }
    if (currentMode !== "edit") {
      applyPresentingUiState(false, "edit");
    }
  }
  closeTopbarPopovers();
  tourActive = true;
  tourStepIdx = 0;
  tourOverlayEl.classList.remove("is-hidden");
  requestAnimationFrame(() => positionTourStep(false));
}

window.__cfMaybeStartFirstLaunchTour = () => {
  setTimeout(() => startOnboardingTour(false), 380);
};

if (tourSkipBtnEl) tourSkipBtnEl.addEventListener("click", finishOnboardingTour);
if (tourPrevBtnEl) {
  tourPrevBtnEl.addEventListener("click", () => {
    if (tourStepIdx > 0) {
      tourStepIdx -= 1;
      positionTourStep(true);
    }
  });
}
if (tourNextBtnEl) {
  tourNextBtnEl.addEventListener("click", () => {
    if (tourStepIdx < TOUR_STEPS.length - 1) {
      tourStepIdx += 1;
      positionTourStep(true);
    } else {
      finishOnboardingTour();
    }
  });
}
if (menuTourBtnEl) {
  menuTourBtnEl.addEventListener("click", () => startOnboardingTour(true));
}
if (guideTourBtnEl) {
  guideTourBtnEl.addEventListener("click", () => startOnboardingTour(true));
}
window.addEventListener("resize", () => {
  if (tourActive) positionTourStep(false);
});
window.addEventListener(
  "keydown",
  (ev) => {
    if (!tourActive) return;
    if (ev.key === "Escape") {
      ev.preventDefault();
      ev.stopImmediatePropagation();
      finishOnboardingTour();
    } else if (ev.key === "ArrowRight" || ev.key === "Enter") {
      ev.preventDefault();
      ev.stopImmediatePropagation();
      if (tourStepIdx < TOUR_STEPS.length - 1) {
        tourStepIdx += 1;
        positionTourStep(true);
      } else {
        finishOnboardingTour();
      }
    } else if (ev.key === "ArrowLeft") {
      ev.preventDefault();
      ev.stopImmediatePropagation();
      if (tourStepIdx > 0) {
        tourStepIdx -= 1;
        positionTourStep(true);
      }
    }
  },
  true
);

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
