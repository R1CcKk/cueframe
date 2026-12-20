// Cueframe UI Controller — works both standalone (file://) and live via C++20 127.0.0.1 WebSocket.
// Strictly uses safe DOM creation (textContent / createElementNS) with zero inline styles for CSP.

const FALLBACK_DECK = {
  schema_version: "1.0",
  id: "gpu-reduction-kernel",
  title: "CUDA Shared-Memory Reduction Bottlenecks",
  theme: "studio-dark",
  language: "en",
  slides: [
    {
      id: "slide-02-barrier",
      title: "Shared Memory Synchronization & P99 Latency",
      layout: "split-2",
      elements: [
        {
          id: "code-reduction",
          type: "code",
          lang: "cpp",
          source:
            "__global__ void reduce_sum(const float* __restrict__ in, float* out) {\n" +
            "  __shared__ float sdata[256];\n" +
            "  unsigned int tid = threadIdx.x;\n" +
            "  sdata[tid] = in[blockIdx.x * blockDim.x + tid];\n\n" +
            "  __syncthreads();\n\n" +
            "  for (unsigned int s = blockDim.x / 2; s > 0; s >>= 1) {\n" +
            "    if (tid < s) {\n" +
            "      sdata[tid] += sdata[tid + s];\n" +
            "    }\n" +
            "    __syncthreads();\n" +
            "  }\n" +
            "}",
          targets: [
            {
              id: "code-shmem-load",
              label: "Shared Load",
              triggers: ["shared load", "sdata", "coalesced read", "global memory"],
              transition: { action: "spotlight", lines: [2, 4], zoom: 1.1 },
            },
            {
              id: "code-sync-barrier",
              label: "Thread Barrier",
              triggers: ["syncthreads", "barrier", "synchronization"],
              transition: { action: "spotlight", lines: [6, 6], zoom: 1.16 },
            },
            {
              id: "code-tree-loop",
              label: "Tree Reduction",
              triggers: ["tree reduction", "stride loop"],
              transition: { action: "spotlight", lines: [8, 13], zoom: 1.12 },
            },
          ],
        },
        {
          id: "chart-p99",
          type: "chart",
          targets: [
            {
              id: "chart-a100-spike",
              label: "A100 P99 Spike",
              triggers: ["A100", "latency spike", "tail latency"],
              transition: { action: "isolate_series", series: "A100", zoom: 1.15 },
            },
          ],
        },
      ],
    },
  ],
};

const DEFAULT_CHART_ROWS = [
  { label: "Block 128", value: 14.2, unit: "us", isSpike: false },
  { label: "Block 256", value: 21.8, unit: "us", isSpike: false },
  { label: "A100 Block 1024", value: 41.6, unit: "us", isSpike: true },
];

const SVG_NS = "http://www.w3.org/2000/svg";

let deck = FALLBACK_DECK;
let activeSlideId = FALLBACK_DECK.slides[0].id;
let activeTargetId = null;
let activeConfidence = null;
let isFrozen = false;
let currentMode = "edit";
let stageTheme = "studio-dark";
let ws = null;
let isConnected = false;
const csvCache = new Map();

// DOM references
const workspaceEl = document.getElementById("workspace");
const slideFrameEl = document.getElementById("slide-frame");
const slideGridEl = document.getElementById("slide-grid");
const slideTitleEl = document.getElementById("slide-title");
const slideIndexEl = document.getElementById("slide-index");
const slidesListEl = document.getElementById("slides-list");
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
  if (t.transition.lines) {
    return `Lines ${t.transition.lines[0]} – ${t.transition.lines[1]}`;
  }
  if (t.transition.series) {
    return `Series ${t.transition.series}`;
  }
  if (t.transition.region) {
    const r = t.transition.region;
    return `PDF Rect (${r.x.toFixed(2)}, ${r.y.toFixed(2)}, ${r.w.toFixed(2)}, ${r.h.toFixed(2)})`;
  }
  return "Element";
}

function sendCommand(payload) {
  if (ws && ws.readyState === WebSocket.OPEN) {
    ws.send(JSON.stringify({ v: 1, ...payload }));
  }
}

function buildCodeCard(el) {
  const card = document.createElement("div");
  card.className = "code-card";

  const tag = document.createElement("div");
  tag.className = "card-tag";
  tag.textContent = el.lang ? `CODE (${el.lang.toUpperCase()})` : "SOURCE CODE";
  card.appendChild(tag);

  const lines = (el.source || "").split("\n");
  const targets = el.targets || [];

  let lineNo = 1;
  while (lineNo <= lines.length) {
    const matchingTarget = targets.find(
      (t) => t.transition.lines && lineNo >= t.transition.lines[0] && lineNo <= t.transition.lines[1]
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

function createSvgBar(ratio, isAccent) {
  const svg = document.createElementNS(SVG_NS, "svg");
  svg.setAttribute("viewBox", "0 0 1000 10");
  svg.setAttribute("preserveAspectRatio", "none");
  svg.setAttribute("class", "bar-svg");

  const bg = document.createElementNS(SVG_NS, "rect");
  bg.setAttribute("x", "0");
  bg.setAttribute("y", "0");
  bg.setAttribute("width", "1000");
  bg.setAttribute("height", "10");
  bg.setAttribute("class", "bar-bg-rect");
  svg.appendChild(bg);

  const fg = document.createElementNS(SVG_NS, "rect");
  fg.setAttribute("x", "0");
  fg.setAttribute("y", "0");
  fg.setAttribute("width", String(Math.max(20, Math.round(ratio * 1000))));
  fg.setAttribute("height", "10");
  fg.setAttribute("class", isAccent ? "bar-fg-rect is-accent" : "bar-fg-rect");
  svg.appendChild(fg);

  return svg;
}

function parseCsvRows(csvText) {
  const lines = csvText.trim().split(/\r?\n/);
  if (lines.length < 2) {
    return DEFAULT_CHART_ROWS;
  }
  const rows = [];
  for (let i = 1; i < lines.length; i += 1) {
    const cols = lines[i].split(",");
    if (cols.length >= 4) {
      const val = parseFloat(cols[3]);
      if (!Number.isNaN(val)) {
        rows.push({
          label: `${cols[1]} Block ${cols[0]}`,
          value: val,
          unit: "us",
          isSpike: i === lines.length - 1,
        });
      }
    }
  }
  return rows.length > 0 ? rows : DEFAULT_CHART_ROWS;
}

function buildChartCard(el) {
  const card = document.createElement("div");
  card.className = "chart-card";

  const tag = document.createElement("div");
  tag.className = "card-tag";
  tag.textContent = el.asset_path ? `BENCHMARK (${el.asset_path})` : "DYNAMIC METRICS";
  card.appendChild(tag);

  const barsWrap = document.createElement("div");
  barsWrap.className = "chart-bars";
  card.appendChild(barsWrap);

  const primaryTarget = (el.targets || [])[0] || null;

  const populateBars = (rows) => {
    barsWrap.textContent = "";
    const maxVal = Math.max(...rows.map((r) => r.value), 1);
    rows.forEach((r, idx) => {
      const rowEl = document.createElement("div");
      rowEl.className = "bar-row";
      if (primaryTarget && (r.isSpike || idx === rows.length - 1)) {
        rowEl.setAttribute("data-target-el", primaryTarget.id);
        rowEl.addEventListener("click", () => triggerManualFocus(primaryTarget.id));
      }

      const meta = document.createElement("div");
      meta.className = "bar-meta";
      const left = document.createElement("span");
      left.textContent = r.label;
      const right = document.createElement("span");
      right.textContent = `${r.value} ${r.unit}`;
      meta.appendChild(left);
      meta.appendChild(right);

      rowEl.appendChild(meta);
      rowEl.appendChild(createSvgBar(r.value / maxVal, r.isSpike));
      barsWrap.appendChild(rowEl);
    });
    updateFocusClasses();
  };

  if (isConnected && el.asset_path) {
    if (csvCache.has(el.asset_path)) {
      populateBars(csvCache.get(el.asset_path));
    } else {
      populateBars(DEFAULT_CHART_ROWS);
      fetch(`/deck-asset/${el.asset_path}`)
        .then((r) => (r.ok ? r.text() : Promise.reject()))
        .then((txt) => {
          const parsed = parseCsvRows(txt);
          csvCache.set(el.asset_path, parsed);
          populateBars(parsed);
        })
        .catch(() => {});
    }
  } else {
    populateBars(DEFAULT_CHART_ROWS);
  }

  return card;
}

function buildPdfHotspotCard(el) {
  const card = document.createElement("div");
  card.className = "pdf-card";

  const tag = document.createElement("div");
  tag.className = "card-tag";
  tag.textContent = el.asset_path ? `PDF SLIDE (${el.asset_path})` : "PDF HOTSPOT STAGE";
  card.appendChild(tag);

  const stageWrap = document.createElement("div");
  stageWrap.className = "pdf-stage-wrap";

  if (el.asset_path) {
    const obj = document.createElement("object");
    obj.setAttribute("type", "application/pdf");
    const pdfSrc = isConnected ? `/deck-asset/${el.asset_path}` : `../examples/${el.asset_path}`;
    obj.setAttribute("data", `${pdfSrc}#toolbar=0&navpanes=0&scrollbar=0&view=Fit`);
    obj.className = "pdf-embed";
    stageWrap.appendChild(obj);
  }

  const svg = document.createElementNS(SVG_NS, "svg");
  svg.setAttribute("viewBox", "0 0 1000 562");
  svg.setAttribute("preserveAspectRatio", "none");
  svg.setAttribute("class", "hotspot-overlay-svg");

  (el.targets || []).forEach((t) => {
    if (!t.transition.region) {
      return;
    }
    const r = t.transition.region;
    const g = document.createElementNS(SVG_NS, "g");

    const rect = document.createElementNS(SVG_NS, "rect");
    rect.setAttribute("x", String(Math.round(r.x * 1000)));
    rect.setAttribute("y", String(Math.round(r.y * 562)));
    rect.setAttribute("width", String(Math.round(r.w * 1000)));
    rect.setAttribute("height", String(Math.round(r.h * 562)));
    rect.setAttribute("rx", "8");
    rect.setAttribute("class", "hotspot-rect");
    rect.setAttribute("data-target-el", t.id);
    rect.addEventListener("click", () => triggerManualFocus(t.id));

    const lbl = document.createElementNS(SVG_NS, "text");
    lbl.setAttribute("x", String(Math.round(r.x * 1000) + 14));
    lbl.setAttribute("y", String(Math.round(r.y * 562) + 26));
    lbl.setAttribute("class", "hotspot-label");
    lbl.textContent = t.label;

    g.appendChild(rect);
    g.appendChild(lbl);
    svg.appendChild(g);
  });

  stageWrap.appendChild(svg);
  card.appendChild(stageWrap);
  return card;
}

function rebuildSlideDom() {
  const slide = getActiveSlide();
  deckLabelEl.textContent = deck.id;
  deckFooterEl.textContent = deck.title.toUpperCase();
  slideTitleEl.textContent = slide.title;

  const sIdx = deck.slides.findIndex((s) => s.id === slide.id);
  slideIndexEl.textContent = `${String(sIdx + 1).padStart(2, "0")} / ${String(
    deck.slides.length
  ).padStart(2, "0")}`;
  slideGridEl.setAttribute("data-layout", slide.layout || "single");

  // Rebuild left slide list
  slidesListEl.textContent = "";
  deck.slides.forEach((s, idx) => {
    const btn = document.createElement("button");
    btn.type = "button";
    btn.className = s.id === slide.id ? "slide-thumb is-active" : "slide-thumb";
    const num = document.createElement("span");
    num.textContent = String(idx + 1).padStart(2, "0");
    const name = document.createElement("span");
    name.textContent = s.title.slice(0, 10);
    btn.appendChild(num);
    btn.appendChild(name);
    btn.addEventListener("click", () => {
      activeSlideId = s.id;
      activeTargetId = null;
      rebuildSlideDom();
      sendCommand({ type: "load_slide", slide_id: s.id });
    });
    slidesListEl.appendChild(btn);
  });

  // Rebuild center elements
  slideGridEl.textContent = "";
  slide.elements.forEach((el) => {
    if (el.type === "code") {
      slideGridEl.appendChild(buildCodeCard(el));
    } else if (el.type === "chart") {
      slideGridEl.appendChild(buildChartCard(el));
    } else if (el.type === "pdf_hotspot" || el.type === "diagram_hotspot") {
      slideGridEl.appendChild(buildPdfHotspotCard(el));
    }
  });

  // Rebuild right target pills
  targetPillsEl.textContent = "";
  const flat = getSlideTargetsFlat(slide);
  flat.forEach((entry, idx) => {
    const btn = document.createElement("button");
    btn.type = "button";
    btn.className = "target-pill";
    btn.setAttribute("data-pill", entry.target.id);

    const left = document.createElement("span");
    left.textContent = `${idx + 1}  ${entry.target.label}`;
    const right = document.createElement("span");
    right.textContent = entry.target.transition.action;
    btn.appendChild(left);
    btn.appendChild(right);

    btn.addEventListener("click", () => triggerManualFocus(entry.target.id));
    targetPillsEl.appendChild(btn);
  });

  updateFocusClasses();
}

function updateFocusClasses() {
  workspaceEl.setAttribute("data-mode", currentMode);
  slideFrameEl.setAttribute("data-stage-theme", stageTheme);

  document.querySelectorAll("[data-mode-btn]").forEach((btn) => {
    btn.classList.toggle("is-active", btn.getAttribute("data-mode-btn") === currentMode);
  });

  document.getElementById("theme-toggle").textContent =
    stageTheme === "studio-dark" ? "STAGE: DARK" : "STAGE: PAPER";

  statusDotEl.classList.toggle("is-frozen", isFrozen);
  statusTextEl.textContent = isFrozen ? "FROZEN" : "LIVE";
  slideFrameEl.classList.toggle("has-focus", activeTargetId !== null);

  document.querySelectorAll("[data-target-el]").forEach((el) => {
    el.classList.toggle("is-focused", el.getAttribute("data-target-el") === activeTargetId);
  });

  document.querySelectorAll("[data-pill]").forEach((pill) => {
    pill.classList.toggle("is-active", pill.getAttribute("data-pill") === activeTargetId);
  });

  const slide = getActiveSlide();
  const flat = getSlideTargetsFlat(slide);
  const found = flat.find((e) => e.target.id === activeTargetId);

  if (found) {
    const t = found.target;
    inspIdEl.textContent = t.id;
    inspRangeEl.textContent = formatScope(t);
    inspTriggersEl.textContent = (t.triggers || []).join(", ");
    inspTransitionEl.textContent = `${t.transition.action} ${(t.transition.zoom || 1.12).toFixed(
      2
    )}x`;
    const confStr = activeConfidence !== null ? ` (${Number(activeConfidence).toFixed(2)})` : "";
    activeFooterEl.textContent = `FOCUS: ${t.id}${confStr}`;
  } else {
    inspIdEl.textContent = "overview (none)";
    inspRangeEl.textContent = "Full Slide";
    inspTriggersEl.textContent = "—";
    inspTransitionEl.textContent = "Overview 1.00x";
    activeFooterEl.textContent = "FOCUS: OVERVIEW";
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
  const token = params.get("token") || sessionStorage.getItem("cf_session_token");
  if (!token) {
    return;
  }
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

      deck = msg.deck;
      stageTheme = deck.theme || "studio-dark";
      activeSlideId = msg.slide_id || deck.slides[0].id;
      activeTargetId = msg.target_id || null;
      isFrozen = Boolean(msg.frozen);

      const score = typeof msg.readiness_score === "number" ? msg.readiness_score : 100;
      preflightScoreEl.textContent = `${score}% READY`;
      preflightScoreEl.className = score >= 85 ? "score-ok" : "score-warn";
      preflightDiagEl.textContent = `${msg.diagnostics_count || 0} warnings`;

      rebuildSlideDom();
      return;
    }

    if (msg.type === "engine_status") {
      isFrozen = Boolean(msg.frozen);
      if (typeof msg.rms === "number") {
        vuMeterEl.textContent = formatVu(msg.rms);
      }
      updateFocusClasses();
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

    if (msg.type === "reset_focus") {
      activeTargetId = null;
      activeConfidence = null;
      updateFocusClasses();
    }
  });

  socket.addEventListener("close", () => {
    isConnected = false;
    connBadgeEl.textContent = "DISCONNECTED";
    connBadgeEl.classList.remove("is-connected");
  });
}

// UI event bindings
document.querySelectorAll("[data-mode-btn]").forEach((btn) => {
  btn.addEventListener("click", () => {
    currentMode = btn.getAttribute("data-mode-btn");
    updateFocusClasses();
  });
});

document.getElementById("freeze-toggle").addEventListener("click", toggleFreeze);

document.getElementById("theme-toggle").addEventListener("click", () => {
  stageTheme = stageTheme === "studio-dark" ? "paper-crisp" : "studio-dark";
  updateFocusClasses();
});

window.addEventListener("keydown", (ev) => {
  if (ev.code === "Space") {
    ev.preventDefault();
    toggleFreeze();
    return;
  }
  if (ev.key === "Escape" || ev.key === "0") {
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

rebuildSlideDom();
initLiveBridge();
