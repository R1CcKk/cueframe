// Deckavox UI Controller — works both standalone (file://) and live via C++20 127.0.0.1 WebSocket.
// Orchestrates DeckavoxChartEngine (dynamic scaling curves & bars), DeckavoxCameraEngine (GPU pan/zoom
// & hardware dataflow arrows), and Linked Cross-Highlights (Code <-> Chart).
// Strictly uses safe DOM creation (textContent / createElementNS) with zero inline styles for CSP.

const FALLBACK_DECK = {
  schema_version: "1.0",
  id: "deckavox-loading",
  title: "Deckavox Studio",
  theme: "studio-dark",
  language: "en",
  slides: [
    {
      id: "slide-loading",
      title: "Connecting to local Deckavox engine…",
      layout: "single",
      elements: [
        {
          id: "el-loading",
          type: "code",
          lang: "text",
          source: "Waiting for local engine sync…",
          targets: [],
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
let activeEngineLanguage = "en";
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
const presenterNotesBodyEl = document.getElementById("presenter-notes-body");
const notesSmallerBtnEl = document.getElementById("btn-notes-smaller");
const notesLargerBtnEl = document.getElementById("btn-notes-larger");
const NOTES_SIZE_STORAGE_KEY = "deckavox_notes_size";
const NOTES_SIZE_CLASSES = ["is-size-sm", "is-size-md", "is-size-lg"];
let presenterNotesSizeIdx = 1;
try {
  const savedSz = Number.parseInt(localStorage.getItem(NOTES_SIZE_STORAGE_KEY) || "1", 10);
  if (savedSz >= 0 && savedSz < NOTES_SIZE_CLASSES.length) {
    presenterNotesSizeIdx = savedSz;
  }
} catch (_) {}

function applyPresenterNotesFontSize() {
  if (!presenterNotesBodyEl) return;
  NOTES_SIZE_CLASSES.forEach((cls, idx) => {
    presenterNotesBodyEl.classList.toggle(cls, idx === presenterNotesSizeIdx);
  });
  if (notesSmallerBtnEl) notesSmallerBtnEl.disabled = presenterNotesSizeIdx <= 0;
  if (notesLargerBtnEl) notesLargerBtnEl.disabled = presenterNotesSizeIdx >= NOTES_SIZE_CLASSES.length - 1;
}

if (notesSmallerBtnEl) {
  notesSmallerBtnEl.addEventListener("click", () => {
    if (presenterNotesSizeIdx > 0) {
      presenterNotesSizeIdx -= 1;
      try {
        localStorage.setItem(NOTES_SIZE_STORAGE_KEY, String(presenterNotesSizeIdx));
      } catch (_) {}
      applyPresenterNotesFontSize();
    }
  });
}
if (notesLargerBtnEl) {
  notesLargerBtnEl.addEventListener("click", () => {
    if (presenterNotesSizeIdx < NOTES_SIZE_CLASSES.length - 1) {
      presenterNotesSizeIdx += 1;
      try {
        localStorage.setItem(NOTES_SIZE_STORAGE_KEY, String(presenterNotesSizeIdx));
      } catch (_) {}
      applyPresenterNotesFontSize();
    }
  });
}
applyPresenterNotesFontSize();

function foldForNoteMatch(str) {
  let out = "";
  for (let i = 0; i < str.length; i += 1) {
    const base = str[i].normalize("NFD").replace(/[\u0300-\u036f]/g, "");
    out += (base[0] || str[i]).toLowerCase();
  }
  return out;
}

function isNoteWordChar(ch) {
  return Boolean(ch) && /[a-z0-9]/i.test(ch);
}

function renderPresenterNotes(slide, flat, nextUpId) {
  if (!presenterNotesBodyEl) return;
  presenterNotesBodyEl.textContent = "";
  const rawNotes = slide && typeof slide.notes === "string" ? slide.notes.trim() : "";
  if (!rawNotes) {
    const empty = document.createElement("span");
    empty.className = "presenter-notes-empty";
    empty.textContent =
      "No speaker notes for this slide — add notes in Edit Studio or import a .pptx with notes.";
    presenterNotesBodyEl.appendChild(empty);
    return;
  }

  // Collect cue trigger phrases sorted longest-first for greedy non-overlapping highlighting
  const triggerSpecs = [];
  (flat || []).forEach(({ target }) => {
    (target.triggers || []).forEach((tr) => {
      const cleaned = foldForNoteMatch(String(tr || "").trim());
      if (cleaned.length >= 3) {
        triggerSpecs.push({ phrase: cleaned, targetId: target.id, label: target.label || target.id });
      }
    });
  });
  triggerSpecs.sort((a, b) => b.phrase.length - a.phrase.length);

  rawNotes.split(/\n+/).forEach((paraText) => {
    const trimmed = paraText.trim();
    if (!trimmed) return;
    const p = document.createElement("p");
    p.className = "presenter-note-para";
    const folded = foldForNoteMatch(trimmed);

    // Find non-overlapping matches left-to-right
    let cursor = 0;
    while (cursor < trimmed.length) {
      let bestMatch = null;
      for (let ti = 0; ti < triggerSpecs.length; ti += 1) {
        const spec = triggerSpecs[ti];
        const idx = folded.indexOf(spec.phrase, cursor);
        if (idx < 0) continue;
        const beforeOk = idx === 0 || !isNoteWordChar(folded[idx - 1]);
        const endIdx = idx + spec.phrase.length;
        const afterOk = endIdx === folded.length || !isNoteWordChar(folded[endIdx]);
        if (!beforeOk || !afterOk) continue;
        if (
          !bestMatch ||
          idx < bestMatch.start ||
          (idx === bestMatch.start && spec.phrase.length > bestMatch.len)
        ) {
          bestMatch = { start: idx, len: spec.phrase.length, spec };
        }
      }

      if (!bestMatch) {
        p.appendChild(document.createTextNode(trimmed.slice(cursor)));
        break;
      }
      if (bestMatch.start > cursor) {
        p.appendChild(document.createTextNode(trimmed.slice(cursor, bestMatch.start)));
      }
      const mark = document.createElement("button");
      mark.type = "button";
      const tid = bestMatch.spec.targetId;
      const isAct = tid === activeTargetId;
      const isVis = !isAct && visitedTargetsOnSlide.has(tid);
      const isNext = !isAct && tid === nextUpId;
      mark.className =
        "note-trigger-mark" +
        (isAct ? " is-active" : isNext ? " is-next-up" : isVis ? " is-visited" : "");
      mark.textContent = trimmed.slice(bestMatch.start, bestMatch.start + bestMatch.len);
      mark.title = `Cue: ${bestMatch.spec.label} (click to trigger manually)`;
      mark.addEventListener("click", () => triggerManualFocus(tid));
      p.appendChild(mark);
      cursor = bestMatch.start + bestMatch.len;
    }
    presenterNotesBodyEl.appendChild(p);
  });
}
const targetPillsEl = document.getElementById("target-pills");
const guidesToggleBtnEl = document.getElementById("btn-toggle-guides");
const guidesToggleLabelEl = document.getElementById("guides-toggle-label");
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

// Zero-ms adjacent slide cache: keeps ONLY N-1/N+1 decoded in GPU RAM (~66 MB max on 8 GB Macs)
const preloadedSlideCache = new Map();
const MAX_PRELOADED_SLIDES = 3;
let deckAssetRev = 1;
let guidesAllVisible = true;
const visibleGuideIds = new Set(); // used when guidesAllVisible === false
const hiddenGuideIds = new Set(); // used when guidesAllVisible === true
const visitedTargetsOnSlide = new Set(); // tracks cues already triggered on the current slide
let pendingManualSlideId = null;
let lastManualSlideAtMs = 0;
let lastRenderedVuStr = "";
let lastRenderedAutoAdvance = null;
let lastRenderedReadyNext = null;

function isGuideVisibleForTarget(targetId) {
  if (!targetId) return false;
  return guidesAllVisible ? !hiddenGuideIds.has(targetId) : visibleGuideIds.has(targetId);
}

function applyGuideVisibilityDom() {
  const slide = getActiveSlide();
  const flat = getSlideTargetsFlat(slide);
  const visMap = new Map();
  let visibleCount = 0;
  flat.forEach((entry) => {
    const tid = entry.target.id;
    const vis = isGuideVisibleForTarget(tid);
    visMap.set(tid, vis);
    if (vis) visibleCount += 1;
  });
  document.querySelectorAll("[data-guide-id]").forEach((node) => {
    const tid = node.getAttribute("data-guide-id");
    const vis = visMap.has(tid) ? visMap.get(tid) : isGuideVisibleForTarget(tid);
    node.classList.toggle("is-guide-hidden", !vis);
  });
  if (targetPillsEl) {
    targetPillsEl.querySelectorAll("[data-guide-eye]").forEach((eyeBtn) => {
      const tid = eyeBtn.getAttribute("data-guide-eye");
      const vis = visMap.has(tid) ? visMap.get(tid) : isGuideVisibleForTarget(tid);
      eyeBtn.classList.toggle("is-on", vis);
      eyeBtn.setAttribute("aria-pressed", vis ? "true" : "false");
    });
  }
  if (guidesToggleBtnEl) {
    const anyOn = visibleCount > 0;
    guidesToggleBtnEl.classList.toggle("is-active", anyOn);
    guidesToggleBtnEl.setAttribute("aria-pressed", anyOn ? "true" : "false");
  }
  if (guidesToggleLabelEl) {
    guidesToggleLabelEl.textContent = visibleCount > 0 ? "Guides" : "Guides Off";
  }
}

if (guidesToggleBtnEl) {
  guidesToggleBtnEl.addEventListener("click", () => {
    const flat = getSlideTargetsFlat(getActiveSlide());
    const anyVisible = flat.some((entry) => isGuideVisibleForTarget(entry.target.id));
    if (anyVisible) {
      guidesAllVisible = false;
      visibleGuideIds.clear();
      hiddenGuideIds.clear();
    } else {
      guidesAllVisible = true;
      visibleGuideIds.clear();
      hiddenGuideIds.clear();
    }
    applyGuideVisibilityDom();
  });
}

function bumpDeckAssetRev() {
  deckAssetRev += 1;
  preloadedSlideCache.forEach((img) => {
    try {
      img.src = "";
    } catch (_) {}
  });
  preloadedSlideCache.clear();
  lastSlidesListSig = "";
}

function pdfPageUrl(assetPath, pageNum, widthPx) {
  const wPart = widthPx ? `&w=${widthPx}` : "";
  return `/deck-pdf-page?asset=${encodeURIComponent(assetPath)}&page=${Math.max(
    1,
    Number(pageNum) || 1
  )}${wPart}&rev=${deckAssetRev}`;
}

function preloadSlideAtIndex(idx) {
  if (!isConnected || !deck || !Array.isArray(deck.slides)) return;
  if (idx < 0 || idx >= deck.slides.length) return;
  const s = deck.slides[idx];
  const pdfEl = (s.elements || []).find(
    (e) => (e.type === "pdf_hotspot" || e.type === "diagram_hotspot") && e.asset_path
  );
  if (!pdfEl) return;
  const url = pdfPageUrl(pdfEl.asset_path, pdfEl.page);
  if (preloadedSlideCache.has(url)) return;
  if (preloadedSlideCache.size >= MAX_PRELOADED_SLIDES) {
    const oldestKey = preloadedSlideCache.keys().next().value;
    const oldImg = preloadedSlideCache.get(oldestKey);
    if (oldImg) {
      try {
        oldImg.src = "";
      } catch (_) {}
    }
    preloadedSlideCache.delete(oldestKey);
  }
  const img = new Image();
  img.decoding = "async";
  img.src = url;
  if (typeof img.decode === "function") {
    img.decode().catch(() => {});
  }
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
      const parsed = window.DeckavoxChartEngine.parseCsvTable(txt);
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
  const nextIdx = Math.max(0, Math.min(deck.slides.length - 1, curIdx + delta));
  if (nextIdx === curIdx) {
    return;
  }
  const nextSlide = deck.slides[nextIdx];
  activeSlideId = nextSlide.id;
  activeTargetId = null;
  activeConfidence = null;
  pendingManualSlideId = nextSlide.id;
  lastManualSlideAtMs = Date.now();
  rebuildSlideDom();
  if (window.__cfNotifyHostState) window.__cfNotifyHostState();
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

function buildSyntheticSlideThumb(s) {
  const ns = "http://www.w3.org/2000/svg";
  const svg = document.createElementNS(ns, "svg");
  svg.setAttribute("class", "slide-thumb-svg");
  svg.setAttribute("viewBox", "0 0 160 90");
  svg.setAttribute("aria-hidden", "true");

  const mk = (tag, attrs) => {
    const el = document.createElementNS(ns, tag);
    Object.keys(attrs).forEach((k) => el.setAttribute(k, String(attrs[k])));
    return el;
  };

  // Dark stage backdrop + title bar
  svg.appendChild(mk("rect", { x: 0, y: 0, width: 160, height: 90, fill: "#0f1117" }));
  svg.appendChild(mk("rect", { x: 8, y: 7, width: 76, height: 4, rx: 2, fill: "#64748b" }));
  svg.appendChild(mk("line", { x1: 8, y1: 16, x2: 152, y2: 16, stroke: "#232836", "stroke-width": 1 }));

  const elems = Array.isArray(s.elements) ? s.elements : [];
  const hasCode = elems.some((e) => e.type === "code");
  const hasChart = elems.some((e) => e.type === "chart");

  if (hasCode && hasChart) {
    // Left mini code panel
    svg.appendChild(mk("rect", { x: 8, y: 22, width: 72, height: 60, rx: 4, fill: "#161a23", stroke: "#262c3a", "stroke-width": 0.8 }));
    const codeLines = [
      { y: 31, w: 46, c: "#64748b" },
      { y: 38, w: 54, c: "#38bdf8" },
      { y: 44, w: 40, c: "#38bdf8" },
      { y: 52, w: 48, c: "#64748b" },
      { y: 59, w: 58, c: "#f59e0b" },
      { y: 65, w: 50, c: "#f59e0b" },
      { y: 72, w: 34, c: "#64748b" },
    ];
    codeLines.forEach((l) => {
      svg.appendChild(mk("rect", { x: 14, y: l.y, width: l.w, height: 2.5, rx: 1.2, fill: l.c, opacity: 0.85 }));
    });
    // Right mini chart panel
    svg.appendChild(mk("rect", { x: 86, y: 22, width: 66, height: 60, rx: 4, fill: "#161a23", stroke: "#262c3a", "stroke-width": 0.8 }));
    svg.appendChild(mk("line", { x1: 94, y1: 72, x2: 144, y2: 72, stroke: "#334155", "stroke-width": 1 }));
    svg.appendChild(mk("line", { x1: 94, y1: 30, x2: 94, y2: 72, stroke: "#334155", "stroke-width": 1 }));
    svg.appendChild(mk("polyline", { points: "96,68 110,60 124,48 142,34", fill: "none", stroke: "#10b981", "stroke-width": 2, "stroke-linecap": "round", "stroke-linejoin": "round" }));
    svg.appendChild(mk("polyline", { points: "96,69 110,66 124,62 142,58", fill: "none", stroke: "#64748b", "stroke-width": 1.5, "stroke-dasharray": "3 2" }));
  } else if (hasCode) {
    svg.appendChild(mk("rect", { x: 8, y: 22, width: 144, height: 60, rx: 4, fill: "#161a23", stroke: "#262c3a", "stroke-width": 0.8 }));
    [32, 41, 50, 59, 68].forEach((y, i) => {
      svg.appendChild(mk("rect", { x: 16, y, width: 70 + ((i * 23) % 50), height: 3, rx: 1.5, fill: i === 2 ? "#38bdf8" : "#64748b", opacity: 0.85 }));
    });
  } else {
    svg.appendChild(mk("rect", { x: 8, y: 22, width: 144, height: 60, rx: 4, fill: "#161a23", stroke: "#262c3a", "stroke-width": 0.8 }));
    svg.appendChild(mk("polyline", { points: "20,70 55,58 95,42 138,30", fill: "none", stroke: "#38bdf8", "stroke-width": 2.2, "stroke-linecap": "round" }));
  }
  return svg;
}

function rebuildSlideDom() {
  const slide = getActiveSlide();
  deckFooterEl.textContent = deck.title.toUpperCase();
  slideTitleEl.textContent = slide.title;

  // Original imported slides (PPTX / PDF) fill the entire 16:9 stage edge-to-edge
  // with zero Deckavox header/footer/card chrome so original graphics stay 100% intact.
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
      const thumbWrap = document.createElement("div");
      thumbWrap.className = "slide-thumb-preview";
      if (pdfEl && isConnected) {
        const thumbImg = document.createElement("img");
        thumbImg.className = "slide-thumb-img";
        thumbImg.setAttribute("loading", "lazy");
        thumbImg.setAttribute("alt", s.title || `Slide ${idx + 1}`);
        thumbImg.setAttribute("src", pdfPageUrl(pdfEl.asset_path, pdfEl.page, 420));
        thumbWrap.appendChild(thumbImg);
      } else {
        thumbWrap.appendChild(buildSyntheticSlideThumb(s));
      }
      btn.appendChild(thumbWrap);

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
        pendingManualSlideId = s.id;
        lastManualSlideAtMs = Date.now();
        rebuildSlideDom();
        if (window.__cfNotifyHostState) window.__cfNotifyHostState();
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

  if (currentMode === "edit" && activeSlideBtn && typeof activeSlideBtn.scrollIntoView === "function") {
    activeSlideBtn.scrollIntoView({ block: "nearest", behavior: "auto" });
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
        img.setAttribute("src", pdfPageUrl(nextPdfEl.asset_path, nextPdfEl.page, 420));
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
        presenterNextThumbEl.appendChild(buildSyntheticSlideThumb(nextSlide));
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

  // Pre-decode ONLY immediate neighbors (N+1, N-1) to keep WebKit GPU RAM tiny while staying instant
  preloadSlideAtIndex(sIdx + 1);
  preloadSlideAtIndex(sIdx - 1);

  // Tear down previous slide controllers cleanly so zero rAF loops or animations leak
  elementControllers.forEach((ctrl) => {
    if (ctrl && typeof ctrl.destroy === "function") {
      ctrl.destroy();
    }
  });
  slideGridEl.textContent = "";
  elementControllers = [];
  const flatForIdx = getSlideTargetsFlat(slide);
  const targetIndexMap = new Map(flatForIdx.map((entry, idx) => [entry.target.id, idx + 1]));

  slide.elements.forEach((el) => {
    if (el.type === "code") {
      slideGridEl.appendChild(buildCodeCard(el));
    } else if (el.type === "chart") {
      const built = window.DeckavoxChartEngine.buildChartElement(el, {
        onTargetClick: triggerManualFocus,
        fetchCsvTable,
      });
      slideGridEl.appendChild(built.card);
      elementControllers.push(built.controller);
    } else if (el.type === "pdf_hotspot" || el.type === "diagram_hotspot") {
      const built = window.DeckavoxCameraEngine.buildPdfStageElement(el, {
        isConnected,
        assetRev: deckAssetRev,
        getTargetIndex: (tid) => targetIndexMap.get(tid) || 1,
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
  visitedTargetsOnSlide.clear();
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
      const row = document.createElement("div");
      row.className = "target-pill-row";

      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = "target-pill";
      btn.setAttribute("data-pill", entry.target.id);

      const topRow = document.createElement("span");
      topRow.className = "pill-main-row";

      const left = document.createElement("span");
      left.className = "pill-name";
      left.textContent = `${idx + 1}. ${entry.target.label}`;
      const right = document.createElement("span");
      right.className = "pill-badge mono";
      right.textContent = friendlyActionLabel(entry.target.transition.action);
      topRow.appendChild(left);
      topRow.appendChild(right);
      btn.appendChild(topRow);

      // Presenter teleprompter row: shows spoken trigger keywords BEFORE you need to say them
      const trigs = Array.isArray(entry.target.triggers)
        ? entry.target.triggers.filter((s) => typeof s === "string" && s.trim().length > 0)
        : [];
      if (trigs.length > 0) {
        const trigRow = document.createElement("span");
        trigRow.className = "pill-triggers";
        const shown = trigs.slice(0, 3);
        shown.forEach((phrase) => {
          const chip = document.createElement("span");
          chip.className = "pill-trigger-chip";
          chip.textContent = `"${phrase}"`;
          trigRow.appendChild(chip);
        });
        if (trigs.length > shown.length) {
          const more = document.createElement("span");
          more.className = "pill-trigger-more mono";
          more.textContent = `+${trigs.length - shown.length}`;
          trigRow.appendChild(more);
        }
        btn.appendChild(trigRow);
      }

      btn.addEventListener("click", () => triggerManualFocus(entry.target.id));
      row.appendChild(btn);

      // Per-cue Edit guide visibility toggle (inspect a single filter box/path cleanly alone)
      const tr = entry.target.transition || {};
      const hasGuide =
        Boolean(tr.region) ||
        (Array.isArray(tr.regions) && tr.regions.length > 0) ||
        (tr.action === "flow_path" && Array.isArray(tr.waypoints) && tr.waypoints.length >= 2);
      if (hasGuide) {
        const eyeBtn = document.createElement("button");
        eyeBtn.type = "button";
        eyeBtn.className = "pill-eye-btn";
        eyeBtn.setAttribute("data-guide-eye", entry.target.id);
        eyeBtn.setAttribute("title", "Show or hide this filter guide on the slide");
        eyeBtn.setAttribute("aria-label", `Toggle guide for ${entry.target.label}`);
        const svgNs = "http://www.w3.org/2000/svg";
        const svg = document.createElementNS(svgNs, "svg");
        svg.setAttribute("viewBox", "0 0 16 16");
        svg.setAttribute("class", "guides-eye-svg");
        svg.setAttribute("aria-hidden", "true");
        const p = document.createElementNS(svgNs, "path");
        p.setAttribute("d", "M1.5 8C3.2 4.8 5.4 3.5 8 3.5C10.6 3.5 12.8 4.8 14.5 8C12.8 11.2 10.6 12.5 8 12.5C5.4 12.5 3.2 11.2 1.5 8Z");
        const c = document.createElementNS(svgNs, "circle");
        c.setAttribute("cx", "8");
        c.setAttribute("cy", "8");
        c.setAttribute("r", "2.1");
        svg.appendChild(p);
        svg.appendChild(c);
        eyeBtn.appendChild(svg);
        eyeBtn.addEventListener("click", (ev) => {
          ev.stopPropagation();
          const tid = entry.target.id;
          if (guidesAllVisible) {
            if (hiddenGuideIds.has(tid)) {
              hiddenGuideIds.delete(tid);
            } else {
              hiddenGuideIds.add(tid);
            }
          } else {
            if (visibleGuideIds.has(tid)) {
              visibleGuideIds.delete(tid);
            } else {
              visibleGuideIds.add(tid);
            }
          }
          applyGuideVisibilityDom();
        });
        row.appendChild(eyeBtn);
      }

      targetPillsEl.appendChild(row);
    });
  }

  syncPresenterTimerAndBlackout();
  updateFocusClasses();
  applyGuideVisibilityDom();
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

    // Apply clean non-stacking WAAPI zoom to focused code blocks honoring target.transition.zoom
    if (node.classList.contains("code-group") && typeof node.animate === "function") {
      const nextTf =
        isFocused && activeTargetObj
          ? `translateX(6px) scale(${Math.max(1.0, Math.min(1.25, Number(activeTargetObj.transition.zoom) || 1.08)).toFixed(3)})`
          : isLinked
            ? "translateX(4px) scale(1.02)"
            : "translateX(0px) scale(1)";
      if (node.__cfLastTf !== nextTf) {
        if (node.__cfAnim) {
          try {
            node.__cfAnim.cancel();
          } catch (_) {}
        }
        node.__cfLastTf = nextTf;
        node.__cfAnim = node.animate([{ transform: nextTf }], {
          duration: 220,
          easing: "cubic-bezier(0.22, 1, 0.36, 1)",
          fill: "forwards",
        });
      }
    }
  });

  if (activeTargetId) {
    visitedTargetsOnSlide.add(activeTargetId);
  }
  const nextUpEntry = flat.find(
    (entry) => entry.target.id !== activeTargetId && !visitedTargetsOnSlide.has(entry.target.id)
  );
  const nextUpId = nextUpEntry ? nextUpEntry.target.id : null;

  document.querySelectorAll("[data-pill]").forEach((pill) => {
    const tid = pill.getAttribute("data-pill");
    const isAct = tid === activeTargetId;
    const isVis = !isAct && visitedTargetsOnSlide.has(tid);
    const isNext = !isAct && tid === nextUpId;
    pill.classList.toggle("is-active", isAct);
    pill.classList.toggle("is-linked", linkedSet.has(tid));
    pill.classList.toggle("is-visited", isVis);
    pill.classList.toggle("is-next-up", isNext);
  });

  renderPresenterNotes(slide, flat, nextUpId);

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
      window.webkit && window.webkit.messageHandlers && window.webkit.messageHandlers.deckavoxHost;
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
          if (!msg.live_sync && hasReceivedInitialSync) {
            bumpDeckAssetRev();
          }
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
        renderDeckLanguageMismatchBanner();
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

      if (msg.type === "voice_profile") {
        renderVoiceProfile(msg);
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
          // Ignore stale echo from an earlier manual arrow keypress so rapid navigation never snaps back
          if (
            msg.reason === "manual_load_slide" &&
            pendingManualSlideId &&
            msg.slide_id !== pendingManualSlideId &&
            Date.now() - lastManualSlideAtMs < 750
          ) {
            return;
          }
          if (msg.slide_id === pendingManualSlideId) {
            pendingManualSlideId = null;
          }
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
        if (typeof msg.rms === "number" && currentMode !== "stage") {
          const vuStr = formatVu(msg.rms);
          if (vuStr !== lastRenderedVuStr) {
            lastRenderedVuStr = vuStr;
            vuMeterEl.textContent = vuStr;
          }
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
        if (typeof msg.auto_advance === "boolean" && msg.auto_advance !== lastRenderedAutoAdvance) {
          lastRenderedAutoAdvance = msg.auto_advance;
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
          if (showReady !== lastRenderedReadyNext) {
            lastRenderedReadyNext = showReady;
            readyNextBadgeEl.classList.toggle("is-hidden", !showReady);
          }
        }
        return;
      }

      if (msg.type === "transcript_partial") {
        inspTranscriptEl.textContent = msg.text
          ? (msg.negated ? `"${msg.text}"  ⊘ ignored` : `"${msg.text}"`)
          : "Listening...";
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
    closeTopbarPopovers();
    if (document.activeElement && typeof document.activeElement.blur === "function") {
      document.activeElement.blur();
    }
    if (currentMode !== "edit" && studioEditor) {
      if (typeof studioEditor.exitEditTools === "function") {
        studioEditor.exitEditTools();
      }
      if (studioEditor.isDirty() && typeof studioEditor.syncLiveDeck === "function") {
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
const settingsAsrEngineValEl = document.getElementById("settings-asr-engine-val");
const audioMicWarnEl = document.getElementById("audio-mic-warn");
const stageBlackoutCurtainEl = document.getElementById("stage-blackout-curtain");
const speakerLockBtnEl = document.getElementById("speaker-lock-toggle");
const speakerLockLabelEl = document.getElementById("speaker-lock-label");
const speakerLockStateEl = document.getElementById("speaker-lock-state");
const settingsSpeakerLockBtnEl = document.getElementById("settings-speaker-lock-toggle");
const settingsVoiceprintStatusEl = document.getElementById("settings-voiceprint-status");
const settingsEnrollSpeakerBtnEl = document.getElementById("settings-enroll-speaker-btn");
const settingsClearVoiceprintBtnEl = document.getElementById("settings-clear-voiceprint-btn");
const settingsSpeakerThresholdEl = document.getElementById("settings-speaker-threshold");
const settingsPronunciationsListEl = document.getElementById("settings-pronunciations-list");
const settingsClearPronsBtnEl = document.getElementById("settings-clear-prons-btn");
let latestVoiceProfile = {
  loaded: false,
  onboarding_completed: false,
  has_voiceprint: false,
  speaker_lock_enabled: false,
  speaker_threshold: 0.78,
  is_enrolling: false,
  enroll_progress: 0,
  pronunciations: [],
};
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
const audioLangEnBtnEl = document.getElementById("audio-lang-en");
const audioLangItBtnEl = document.getElementById("audio-lang-it");
const audioItModelBoxEl = document.getElementById("audio-it-model-box");
const audioItModelStatusEl = document.getElementById("audio-it-model-status");
const audioItModelProgressEl = document.getElementById("audio-it-model-progress");
const audioItDownloadBtnEl = document.getElementById("btn-audio-it-download");
const audioItCancelBtnEl = document.getElementById("btn-audio-it-cancel");
const audioPopHintEl = document.getElementById("audio-pop-hint");
const settingsLangEnBtnEl = document.getElementById("settings-lang-en");
const settingsLangItBtnEl = document.getElementById("settings-lang-it");
const settingsItModelStatusEl = document.getElementById("settings-it-model-status");
const settingsItModelProgressEl = document.getElementById("settings-it-model-progress");
const settingsItDownloadBtnEl = document.getElementById("btn-settings-it-download");
const settingsItCancelBtnEl = document.getElementById("btn-settings-it-cancel");
const settingsItRemoveBtnEl = document.getElementById("btn-settings-it-remove");
const hubItBannerEl = document.getElementById("hub-it-pack-banner");
const hubItTitleEl = document.getElementById("hub-it-pack-title");
const hubItSubEl = document.getElementById("hub-it-pack-sub");
const hubItProgressEl = document.getElementById("hub-it-pack-progress");
const hubItDownloadBtnEl = document.getElementById("btn-hub-it-download");
const hubItCancelBtnEl = document.getElementById("btn-hub-it-cancel");
const hubItDismissBtnEl = document.getElementById("btn-hub-it-dismiss");
const guideSubtitleEl = document.getElementById("guide-subtitle");
const guideVoiceCardTitleEl = document.getElementById("guide-voice-card-title");
const guideVoiceCommandsListEl = document.getElementById("guide-voice-commands-list");
const langMismatchBannerEl = document.getElementById("lang-mismatch-banner");
const langMismatchTextEl = document.getElementById("lang-mismatch-text");
const langMismatchFixBtnEl = document.getElementById("btn-lang-mismatch-fix");
let cachedHubProjectsData = null;

const IT_BANNER_DISMISSED_KEY = "deckavox_it_banner_dismissed";
let isSwitchingModel = false;
let activeWhisperModelName = "";
let lastLanguageError = "";
let showAudioItPrompt = false;
let pendingSwitchToItalianAfterDownload = false;
let pendingDeleteItalianAfterEnSwap = false;
let italianModelState = {
  status: "not_installed",
  installed: false,
  progress: 0,
  bytes_written: 0,
  total_bytes: 190085487,
  error: "",
};

const VOICE_GUIDE_COMMANDS = {
  en: {
    subtitle: "Hands-free presentation commands (English) and presenter keys",
    cardTitle: "Hands-Free Voice Commands (English)",
    hintPrefix: "Voice (EN): ",
    hintCmds: ['"go to page N"', '"next slide"', '"moving on"', '"go back"'],
    hintKeysLabel: " · Keys: ",
    hintKeysVal: "G + N + Enter",
    rows: [
      { cmd: '"go to page 4" / "slide 4"', desc: "Jump directly to any slide number" },
      { cmd: '"back to roofline" / "jump to …"', desc: "Q&A topic jump across all slides" },
      { cmd: '"moving on" / "let\'s move on"', desc: "Advance naturally once slide is READY" },
      { cmd: '"next slide" / "skip this"', desc: "Time-crunch skip even before finishing cues" },
      { cmd: '"go back" / "previous slide"', desc: "Undo and return to previous slide" },
    ],
  },
  it: {
    subtitle: "Comandi vocali hands-free (Italiano) e scorciatoie da tastiera",
    cardTitle: "Comandi Vocali Hands-Free (Italiano)",
    hintPrefix: "Voce (IT): ",
    hintCmds: ['"vai a pagina N"', '"prossima slide"', '"andiamo avanti"', '"torna indietro"'],
    hintKeysLabel: " · Tasti: ",
    hintKeysVal: "G + N + Invio",
    rows: [
      { cmd: '"vai a pagina 4" / "slide 4"', desc: "Salta direttamente al numero di slide" },
      { cmd: '"torna a roofline" / "andiamo alla …"', desc: "Salto Q&A per argomento in tutto il deck" },
      { cmd: '"andiamo avanti" / "passiamo oltre"', desc: "Avanza in modo naturale quando la slide è READY" },
      { cmd: '"prossima slide" / "saltiamo questa"', desc: "Passa subito alla prossima anche prima di finire i cue" },
      { cmd: '"torna indietro" / "slide precedente"', desc: "Torna alla slide precedente" },
    ],
  },
};

function getNativeDeckavoxHost() {
  return window.webkit && window.webkit.messageHandlers && window.webkit.messageHandlers.deckavoxHost
    ? window.webkit.messageHandlers.deckavoxHost
    : null;
}

function isHubItBannerDismissed() {
  try {
    return localStorage.getItem(IT_BANNER_DISMISSED_KEY) === "1";
  } catch (_) {
    return false;
  }
}

function formatMb(bytes) {
  const mb = (Number(bytes) || 0) / (1024 * 1024);
  return `${mb.toFixed(0)} MB`;
}

function renderVoiceCommandsGuide() {
  const langKey = activeEngineLanguage === "it" ? "it" : "en";
  const copy = VOICE_GUIDE_COMMANDS[langKey];
  if (guideSubtitleEl) guideSubtitleEl.textContent = copy.subtitle;
  if (guideVoiceCardTitleEl) guideVoiceCardTitleEl.textContent = copy.cardTitle;
  if (guideVoiceCommandsListEl) {
    guideVoiceCommandsListEl.textContent = "";
    copy.rows.forEach((r) => {
      const row = document.createElement("div");
      row.className = "guide-row";
      const cmd = document.createElement("span");
      cmd.className = "guide-cmd mono";
      cmd.textContent = r.cmd;
      const desc = document.createElement("span");
      desc.className = "guide-desc";
      desc.textContent = r.desc;
      row.appendChild(cmd);
      row.appendChild(desc);
      guideVoiceCommandsListEl.appendChild(row);
    });
  }
  if (audioPopHintEl) {
    audioPopHintEl.textContent = "";
    audioPopHintEl.appendChild(document.createTextNode(copy.hintPrefix));
    copy.hintCmds.forEach((c, idx) => {
      if (idx > 0) audioPopHintEl.appendChild(document.createTextNode(" · "));
      const strong = document.createElement("strong");
      strong.textContent = c;
      audioPopHintEl.appendChild(strong);
    });
    audioPopHintEl.appendChild(document.createTextNode(copy.hintKeysLabel));
    const keyStrong = document.createElement("strong");
    keyStrong.textContent = copy.hintKeysVal;
    audioPopHintEl.appendChild(keyStrong);
  }
}

function renderLanguageAndItalianPackUi() {
  const isItActive = activeEngineLanguage === "it";
  const st = italianModelState.status || (italianModelState.installed ? "ready" : "not_installed");
  const isDownloading = st === "downloading";
  const isVerifying = st === "verifying";
  const isBusy = isDownloading || isVerifying || isSwitchingModel;
  const pct = Math.round(Math.max(0, Math.min(1, Number(italianModelState.progress) || 0)) * 100);
  const bytesDone = formatMb(italianModelState.bytes_written);
  const bytesTot = formatMb(italianModelState.total_bytes || 190085487);

  [
    [audioLangEnBtnEl, !isItActive],
    [audioLangItBtnEl, isItActive],
    [settingsLangEnBtnEl, !isItActive],
    [settingsLangItBtnEl, isItActive],
  ].forEach(([btn, active]) => {
    if (!btn) return;
    btn.classList.toggle("is-active", active);
    btn.setAttribute("aria-pressed", active ? "true" : "false");
    btn.disabled = isSwitchingModel;
  });

  // 1. Audio popover inline Italian model status/download strip
  const showAudioBox =
    isDownloading ||
    isVerifying ||
    isSwitchingModel ||
    st === "error" ||
    Boolean(lastLanguageError) ||
    (showAudioItPrompt && !italianModelState.installed);
  if (audioItModelBoxEl) {
    audioItModelBoxEl.classList.toggle("is-hidden", !showAudioBox);
  }
  if (audioItModelStatusEl) {
    const isErr = st === "error" || Boolean(lastLanguageError);
    audioItModelStatusEl.classList.toggle("is-error", isErr);
    if (isSwitchingModel) {
      audioItModelStatusEl.textContent = "Swapping Whisper model in RAM…";
    } else if (isDownloading) {
      audioItModelStatusEl.textContent = `Downloading Italian model… ${pct}% (${bytesDone} / ${bytesTot})`;
    } else if (isVerifying) {
      audioItModelStatusEl.textContent = "Verifying SHA-256 checksum…";
    } else if (st === "error" && italianModelState.error) {
      audioItModelStatusEl.textContent = italianModelState.error;
    } else if (lastLanguageError) {
      audioItModelStatusEl.textContent = lastLanguageError;
    } else {
      audioItModelStatusEl.textContent =
        "Italiano requires Whisper Small Q5 (~190 MB, one-time local download).";
    }
  }
  if (audioItModelProgressEl) {
    audioItModelProgressEl.classList.toggle("is-hidden", !isDownloading && !isVerifying);
    audioItModelProgressEl.value = isVerifying ? 100 : pct;
  }
  if (audioItDownloadBtnEl) {
    audioItDownloadBtnEl.classList.toggle(
      "is-hidden",
      italianModelState.installed || isDownloading || isVerifying || isSwitchingModel
    );
  }
  if (audioItCancelBtnEl) {
    audioItCancelBtnEl.classList.toggle("is-hidden", !isDownloading);
  }

  // 2. Settings Italian Voice Pack row
  if (settingsItModelStatusEl) {
    settingsItModelStatusEl.classList.toggle("is-error", st === "error");
    if (isSwitchingModel) {
      settingsItModelStatusEl.textContent = "Swapping Whisper model in RAM (1 model resident)…";
    } else if (isDownloading) {
      settingsItModelStatusEl.textContent = `Downloading… ${pct}% (${bytesDone} / ${bytesTot})`;
    } else if (isVerifying) {
      settingsItModelStatusEl.textContent = "Verifying SHA-256 checksum…";
    } else if (st === "error" && italianModelState.error) {
      settingsItModelStatusEl.textContent = italianModelState.error;
    } else if (italianModelState.installed) {
      settingsItModelStatusEl.textContent = isItActive
        ? "Installed · 190 MB (Active in Metal RAM)"
        : "Installed · 190 MB (Ready to switch)";
    } else {
      settingsItModelStatusEl.textContent = "Not installed · ~190 MB one-time download";
    }
  }
  if (settingsItModelProgressEl) {
    settingsItModelProgressEl.classList.toggle("is-hidden", !isDownloading && !isVerifying);
    settingsItModelProgressEl.value = isVerifying ? 100 : pct;
  }
  if (settingsItDownloadBtnEl) {
    settingsItDownloadBtnEl.classList.toggle(
      "is-hidden",
      italianModelState.installed || isDownloading || isVerifying
    );
    settingsItDownloadBtnEl.disabled = isBusy;
  }
  if (settingsItCancelBtnEl) {
    settingsItCancelBtnEl.classList.toggle("is-hidden", !isDownloading);
  }
  if (settingsItRemoveBtnEl) {
    settingsItRemoveBtnEl.classList.toggle(
      "is-hidden",
      !italianModelState.installed || isDownloading || isVerifying || !getNativeDeckavoxHost()
    );
    settingsItRemoveBtnEl.disabled = isSwitchingModel;
  }

  // 3. Project Hub first-launch Italian pack banner (hidden once installed or dismissed)
  const showHubBanner =
    isDownloading ||
    isVerifying ||
    (!italianModelState.installed && !isHubItBannerDismissed());
  if (hubItBannerEl) {
    hubItBannerEl.classList.toggle("is-hidden", !showHubBanner);
  }
  if (hubItTitleEl) {
    if (isDownloading) {
      hubItTitleEl.textContent = `Downloading Italian Voice Pack… ${pct}%`;
    } else if (isVerifying) {
      hubItTitleEl.textContent = "Verifying Italian Voice Pack (SHA-256)…";
    } else {
      hubItTitleEl.textContent = "Voice Language: English (default) — Need Italian?";
    }
  }
  if (hubItSubEl) {
    hubItSubEl.classList.toggle("is-error", st === "error");
    if (isDownloading) {
      hubItSubEl.textContent = `${bytesDone} / ${bytesTot} saved to ~/Library/Application Support/Deckavox/models/`;
    } else if (isVerifying) {
      hubItSubEl.textContent = "Checking official ggml-small-q5_1.bin integrity before activating Italiano…";
    } else if (st === "error" && italianModelState.error) {
      hubItSubEl.textContent = italianModelState.error;
    } else {
      hubItSubEl.textContent =
        "Download the local Whisper Small Q5 pack (~190 MB, SHA-256 verified) to present and test in Italian offline.";
    }
  }
  if (hubItProgressEl) {
    hubItProgressEl.classList.toggle("is-hidden", !isDownloading && !isVerifying);
    hubItProgressEl.value = isVerifying ? 100 : pct;
  }
  if (hubItDownloadBtnEl) {
    hubItDownloadBtnEl.classList.toggle("is-hidden", isDownloading || isVerifying);
  }
  if (hubItCancelBtnEl) {
    hubItCancelBtnEl.classList.toggle("is-hidden", !isDownloading);
  }
  if (hubItDismissBtnEl) {
    hubItDismissBtnEl.classList.toggle("is-hidden", isDownloading || isVerifying);
  }

  renderVoiceCommandsGuide();
  renderDeckLanguageMismatchBanner();
}

function getActiveDeckLanguage() {
  if (!deck || deck.id === "deckavox-loading") return "";
  if (deck.language === "it" || deck.language === "en") return deck.language;
  return "";
}

function renderDeckLanguageMismatchBanner() {
  if (!langMismatchBannerEl) return;
  const deckLang = getActiveDeckLanguage();
  const mismatch =
    Boolean(deckLang) &&
    !isSwitchingModel &&
    (activeEngineLanguage === "en" || activeEngineLanguage === "it") &&
    deckLang !== activeEngineLanguage;
  langMismatchBannerEl.classList.toggle("is-hidden", !mismatch);
  if (!mismatch) return;
  const deckLabel = deckLang === "it" ? "Italiano" : "English";
  const voiceLabel = activeEngineLanguage === "it" ? "Italiano" : "English";
  if (langMismatchTextEl) {
    langMismatchTextEl.textContent = `Deck: ${deckLabel} · Voice: ${voiceLabel}`;
  }
  if (langMismatchFixBtnEl) {
    if (deckLang === "it" && !italianModelState.installed) {
      langMismatchFixBtnEl.textContent = "Download IT";
    } else {
      langMismatchFixBtnEl.textContent = `Use ${deckLabel}`;
    }
  }
}

function triggerItalianModelDownload() {
  lastLanguageError = "";
  pendingSwitchToItalianAfterDownload = true;
  const host = getNativeDeckavoxHost();
  if (host) {
    try {
      host.postMessage({ action: "download_italian_model" });
      return;
    } catch (_) {}
  }
  // Standalone browser / CLI fallback without native Deckavox.app host
  pendingSwitchToItalianAfterDownload = false;
  italianModelState = {
    ...italianModelState,
    status: "error",
    error:
      "In CLI mode, run 'bash scripts/setup_whisper_m2.sh --with-it' in Terminal, then select Italiano.",
  };
  renderLanguageAndItalianPackUi();
}

function cancelItalianModelDownload() {
  pendingSwitchToItalianAfterDownload = false;
  const host = getNativeDeckavoxHost();
  if (host) {
    try {
      host.postMessage({ action: "cancel_italian_model_download" });
    } catch (_) {}
  }
}

function requestVoiceLanguageSwitch(lang, options = {}) {
  const norm = lang === "it" ? "it" : "en";
  const skipConfirm = Boolean(options.skipConfirm);
  lastLanguageError = "";

  if (norm === "it" && !italianModelState.installed) {
    showAudioItPrompt = true;
    renderLanguageAndItalianPackUi();
    return;
  }
  if (activeEngineLanguage === norm) {
    showAudioItPrompt = false;
    renderLanguageAndItalianPackUi();
    return;
  }

  if (!skipConfirm) {
    const deckLang = getActiveDeckLanguage();
    const inStudio = !document.body.classList.contains("is-hub-open");
    const targetLabel = norm === "it" ? "Italiano" : "English";
    const deckLabel = deckLang === "it" ? "Italian" : "English";
    if (isPresenting) {
      const ok = window.confirm(
        `Switch voice language to ${targetLabel} during presentation?\n\nWhisper will reload in RAM (~1s) and voice recognition will briefly pause.`
      );
      if (!ok) return;
    } else if (inStudio && deckLang && deckLang !== norm) {
      const ok = window.confirm(
        `Switch voice language to ${targetLabel}?\n\nThis deck's cues are set to ${deckLabel} — triggers on these slides may not match reliably until you switch back or open a ${targetLabel} deck. Whisper will briefly reload in RAM (~1s).`
      );
      if (!ok) return;
    }
  }

  showAudioItPrompt = false;
  if (norm === "en") {
    pendingSwitchToItalianAfterDownload = false;
  }
  sendCommand({ type: "set_language", language: norm });
  renderLanguageAndItalianPackUi();
}

function applyItalianModelStatusFromHost(info) {
  if (!info || typeof info !== "object") return;
  const prevStatus = italianModelState.status;
  italianModelState = {
    ...italianModelState,
    ...info,
    installed: Boolean(info.installed || info.status === "ready"),
  };
  if (italianModelState.installed && italianModelState.status === "ready") {
    showAudioItPrompt = false;
    if (
      pendingSwitchToItalianAfterDownload ||
      prevStatus === "verifying" ||
      prevStatus === "downloading"
    ) {
      pendingSwitchToItalianAfterDownload = false;
      if (isConnected && activeEngineLanguage !== "it") {
        sendCommand({ type: "set_language", language: "it" });
      }
      if (isConnected && document.body.classList.contains("is-hub-open")) {
        fetch("/api/projects", {
          method: "POST",
          headers: { "X-Deckavox-Token": sessionTokenValue },
        })
          .then((r) => r.json())
          .then((data) => {
            if (data && data.ok) renderHubProjects(data);
          })
          .catch(() => {});
      }
    }
  }
  renderLanguageAndItalianPackUi();
}

[audioLangEnBtnEl, settingsLangEnBtnEl].forEach((btn) => {
  if (btn) btn.addEventListener("click", () => requestVoiceLanguageSwitch("en"));
});
[audioLangItBtnEl, settingsLangItBtnEl].forEach((btn) => {
  if (btn) btn.addEventListener("click", () => requestVoiceLanguageSwitch("it"));
});
[audioItDownloadBtnEl, settingsItDownloadBtnEl, hubItDownloadBtnEl].forEach((btn) => {
  if (btn) btn.addEventListener("click", triggerItalianModelDownload);
});
[audioItCancelBtnEl, settingsItCancelBtnEl, hubItCancelBtnEl].forEach((btn) => {
  if (btn) btn.addEventListener("click", cancelItalianModelDownload);
});
if (hubItDismissBtnEl) {
  hubItDismissBtnEl.addEventListener("click", () => {
    try {
      localStorage.setItem(IT_BANNER_DISMISSED_KEY, "1");
    } catch (_) {}
    renderLanguageAndItalianPackUi();
  });
}
if (langMismatchFixBtnEl) {
  langMismatchFixBtnEl.addEventListener("click", () => {
    const deckLang = getActiveDeckLanguage();
    if (!deckLang) return;
    if (deckLang === "it" && !italianModelState.installed) {
      triggerItalianModelDownload();
      return;
    }
    requestVoiceLanguageSwitch(deckLang, { skipConfirm: true });
  });
}
if (settingsItRemoveBtnEl) {
  settingsItRemoveBtnEl.addEventListener("click", () => {
    if (!window.confirm("Remove the Italian voice model (ggml-small-q5_1.bin, ~190 MB)?")) {
      return;
    }
    const host = getNativeDeckavoxHost();
    if (!host) return;
    if (activeEngineLanguage === "it" && isConnected) {
      pendingDeleteItalianAfterEnSwap = true;
      sendCommand({ type: "set_language", language: "en" });
    } else {
      try {
        host.postMessage({ action: "delete_italian_model" });
      } catch (_) {}
    }
  });
}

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
    activeEngineLanguage = payload.active_language === "it" ? "it" : "en";
    if (rehearsalCtrl) rehearsalCtrl.setLanguageLabel(activeEngineLanguage);
  }
  if (typeof payload.active_model === "string") {
    activeWhisperModelName = payload.active_model;
  }
  if (typeof payload.is_switching_model === "boolean") {
    isSwitchingModel = payload.is_switching_model;
  }
  if (typeof payload.language_error === "string") {
    lastLanguageError = payload.language_error;
  }
  if (
    typeof payload.italian_model_installed === "boolean" &&
    italianModelState.status !== "downloading" &&
    italianModelState.status !== "verifying"
  ) {
    italianModelState = {
      ...italianModelState,
      installed: payload.italian_model_installed,
      status: payload.italian_model_installed ? "ready" : "not_installed",
    };
  }
  if (pendingDeleteItalianAfterEnSwap && activeEngineLanguage === "en" && !isSwitchingModel) {
    pendingDeleteItalianAfterEnSwap = false;
    const host = getNativeDeckavoxHost();
    if (host) {
      try {
        host.postMessage({ action: "delete_italian_model" });
      } catch (_) {}
    }
  }
  if (settingsAsrEngineValEl && payload.asr_label) {
    const modelSuffix = activeWhisperModelName ? ` · ${activeWhisperModelName}` : "";
    settingsAsrEngineValEl.textContent =
      payload.asr_backend === "whisper"
        ? `Whisper.cpp · Metal GPU · ${activeEngineLanguage.toUpperCase()}${modelSuffix}`
        : payload.asr_backend === "apple"
          ? `Apple Neural Engine (${activeEngineLanguage.toUpperCase()})`
          : "Manual Mode (Voice Engine Offline)";
  }
  renderLanguageAndItalianPackUi();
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
// Voice Profile & Speaker Lock Controller (cross-deck pronunciations + voiceprint)
// ---------------------------------------------------------------------------
function renderVoiceProfile(payload) {
  if (!payload) return;
  const wasLoaded = latestVoiceProfile.loaded;
  latestVoiceProfile = { ...latestVoiceProfile, ...payload, loaded: true };
  if (!wasLoaded && !latestVoiceProfile.onboarding_completed && window.__cfMaybeStartFirstLaunchTour) {
    window.__cfMaybeStartFirstLaunchTour();
  }
  const hasVp = Boolean(latestVoiceProfile.has_voiceprint);
  const locked = Boolean(latestVoiceProfile.speaker_lock_enabled) && hasVp;
  const enrolling = Boolean(latestVoiceProfile.is_enrolling);
  const pct = Math.round(Math.max(0, Math.min(1, Number(latestVoiceProfile.enroll_progress) || 0)) * 100);

  if (speakerLockBtnEl) {
    speakerLockBtnEl.disabled = false;
    speakerLockBtnEl.classList.toggle("is-active", locked || enrolling);
  }
  if (speakerLockLabelEl) {
    speakerLockLabelEl.textContent = enrolling
      ? "Speak naturally (cancel)"
      : "Speaker Voice Lock";
  }
  if (speakerLockStateEl) {
    speakerLockStateEl.textContent = enrolling
      ? `${pct}%`
      : !hasVp
        ? "SETUP"
        : locked
          ? "ON"
          : "OFF";
  }
  if (settingsSpeakerLockBtnEl) {
    settingsSpeakerLockBtnEl.disabled = !hasVp;
    settingsSpeakerLockBtnEl.textContent = locked ? "ON" : "OFF";
    settingsSpeakerLockBtnEl.classList.toggle("is-primary", locked);
    settingsSpeakerLockBtnEl.classList.toggle("is-secondary", !locked);
  }
  if (settingsVoiceprintStatusEl) {
    if (enrolling) {
      settingsVoiceprintStatusEl.textContent = `Listening… speak naturally (${pct}%)`;
    } else if (hasVp) {
      const simTxt =
        typeof latestVoiceProfile.last_similarity === "number"
          ? ` · last sim ${latestVoiceProfile.last_similarity.toFixed(2)}`
          : "";
      settingsVoiceprintStatusEl.textContent = locked
        ? `Enrolled · Active${simTxt}`
        : "Enrolled · Off";
    } else {
      settingsVoiceprintStatusEl.textContent = "Not enrolled";
    }
  }
  if (settingsEnrollSpeakerBtnEl) {
    settingsEnrollSpeakerBtnEl.textContent = enrolling
      ? `Cancel Enrollment (${pct}%)`
      : hasVp
        ? "Re-Enroll Voice (8s)"
        : "Enroll My Voice (8s)";
  }
  if (settingsClearVoiceprintBtnEl) {
    settingsClearVoiceprintBtnEl.classList.toggle("is-hidden", !hasVp || enrolling);
  }
  if (settingsSpeakerThresholdEl && typeof latestVoiceProfile.speaker_threshold === "number") {
    const t = latestVoiceProfile.speaker_threshold;
    settingsSpeakerThresholdEl.value = t >= 0.82 ? "0.84" : t <= 0.75 ? "0.72" : "0.78";
  }
  if (settingsPronunciationsListEl) {
    settingsPronunciationsListEl.textContent = "";
    const list = Array.isArray(latestVoiceProfile.pronunciations)
      ? latestVoiceProfile.pronunciations
      : [];
    if (list.length === 0) {
      const hint = document.createElement("span");
      hint.className = "settings-hint";
      hint.textContent =
        "Calibrate any cue with C to remember your pronunciation across all decks.";
      settingsPronunciationsListEl.appendChild(hint);
    } else {
      list.forEach((item) => {
        const row = document.createElement("div");
        row.className = "pron-row";
        const txt = document.createElement("span");
        txt.className = "pron-text mono";
        txt.textContent = `"${item.canonical}" ← "${item.alias}"`;
        const del = document.createElement("button");
        del.type = "button";
        del.className = "pron-del-btn";
        del.textContent = "×";
        del.title = "Remove pronunciation";
        del.addEventListener("click", () => {
          sendCommand({
            type: "remove_pronunciation",
            canonical: item.canonical,
            alias: item.alias,
          });
        });
        row.appendChild(txt);
        row.appendChild(del);
        settingsPronunciationsListEl.appendChild(row);
      });
    }
  }
}

if (speakerLockBtnEl) {
  speakerLockBtnEl.addEventListener("click", () => {
    if (latestVoiceProfile.is_enrolling) {
      sendCommand({ type: "enroll_speaker_cancel" });
      return;
    }
    if (!latestVoiceProfile.has_voiceprint) {
      sendCommand({ type: "enroll_speaker_start" });
      return;
    }
    sendCommand({ type: "set_speaker_lock", enabled: !latestVoiceProfile.speaker_lock_enabled });
  });
}
if (settingsSpeakerLockBtnEl) {
  settingsSpeakerLockBtnEl.addEventListener("click", () => {
    if (!latestVoiceProfile.has_voiceprint) return;
    sendCommand({ type: "set_speaker_lock", enabled: !latestVoiceProfile.speaker_lock_enabled });
  });
}
if (settingsEnrollSpeakerBtnEl) {
  settingsEnrollSpeakerBtnEl.addEventListener("click", () => {
    if (latestVoiceProfile.is_enrolling) {
      sendCommand({ type: "enroll_speaker_cancel" });
    } else {
      sendCommand({ type: "enroll_speaker_start" });
    }
  });
}
if (settingsClearVoiceprintBtnEl) {
  settingsClearVoiceprintBtnEl.addEventListener("click", () => {
    sendCommand({ type: "clear_speaker_voiceprint" });
  });
}
if (settingsSpeakerThresholdEl) {
  settingsSpeakerThresholdEl.addEventListener("change", () => {
    const val = parseFloat(settingsSpeakerThresholdEl.value);
    if (Number.isFinite(val)) {
      sendCommand({ type: "set_speaker_threshold", threshold: val });
    }
  });
}
if (settingsClearPronsBtnEl) {
  settingsClearPronsBtnEl.addEventListener("click", () => {
    sendCommand({ type: "clear_pronunciations" });
  });
}

// ---------------------------------------------------------------------------
// 60-Second Guided Live Voice Check (delegated to DeckavoxRehearsal module)
// ---------------------------------------------------------------------------
const rehearsalCtrl = window.DeckavoxRehearsal
  ? window.DeckavoxRehearsal.create({
      getDeck: () => deck,
      getActiveSlide,
      getSlideTargetsFlat,
      getActiveLanguage: () => activeEngineLanguage,
      isConnected: () => isConnected,
      closePopovers: () => closeTopbarPopovers(),
      ensureUnfrozen: () => {
        if (isFrozen) toggleFreeze();
      },
    })
  : null;

function closeVoiceRehearsalModal() {
  if (rehearsalCtrl) rehearsalCtrl.close();
}

window.__cfOnRehearsalVu = (vuStr) => {
  if (rehearsalCtrl) rehearsalCtrl.onVu(vuStr);
};
window.__cfOnRehearsalTranscript = (msg) => {
  if (rehearsalCtrl) rehearsalCtrl.onTranscript(msg);
};
window.__cfOnRehearsalFocus = (msg) => {
  if (rehearsalCtrl) rehearsalCtrl.onFocus(msg);
};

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
      headers: { "X-Deckavox-Token": sessionTokenValue },
    })
      .then((r) => r.json())
      .then((d) => {
        if (d && d.ok) renderAudioDevicesList(d);
      })
      .catch(() => {});
    fetch("/api/voice-profile", {
      method: "POST",
      headers: { "X-Deckavox-Token": sessionTokenValue },
    })
      .then((r) => r.json())
      .then((vp) => {
        if (vp && vp.ok) renderVoiceProfile(vp);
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
      : "No Deckavox projects yet — click '+ Import PPTX / PDF' or drag a file here.";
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
    if (p.language) {
      const langBadge = document.createElement("span");
      const isItDeck = p.language === "it";
      langBadge.className = isItDeck ? "hub-badge-lang is-it" : "hub-badge-lang";
      langBadge.textContent = isItDeck ? "IT" : p.language === "mixed" ? "EN/IT" : "EN";
      thumb.appendChild(langBadge);
    }
    if (p.is_portable) {
      const badge = document.createElement("span");
      badge.className = "hub-badge-portable";
      badge.textContent = "PORTABLE .DVOX";
      thumb.appendChild(badge);
    }

    const openThis = async () => {
      setHubStatus(`Opening ${p.filename}…`);
      try {
        const resp = await fetch(`/api/projects/open?file=${encodeURIComponent(p.filename)}`, {
          method: "POST",
          headers: { "X-Deckavox-Token": sessionTokenValue },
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
      const base = p.filename.replace(/(\.dvox|\.deck\.json)$/i, "");
      const nextName = window.prompt("Rename project (.dvox):", base);
      if (!nextName || !nextName.trim()) return;
      const resp = await fetch(
        `/api/projects/rename?file=${encodeURIComponent(p.filename)}&to=${encodeURIComponent(nextName.trim())}`,
        { method: "POST", headers: { "X-Deckavox-Token": sessionTokenValue } }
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
        headers: { "X-Deckavox-Token": sessionTokenValue },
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
        headers: { "X-Deckavox-Token": sessionTokenValue },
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
  // Auto-save any pending edits to the active .dvox before returning to the Project Hub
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
      headers: { "X-Deckavox-Token": sessionTokenValue },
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
          headers: { "X-Deckavox-Token": sessionTokenValue },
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
  pendingManualSlideId = targetSlide.id;
  lastManualSlideAtMs = Date.now();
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
  closeTopbarPopovers();
  if (currentMode !== "edit" && document.activeElement && typeof document.activeElement.blur === "function") {
    document.activeElement.blur();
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
    if (studioEditor.isDirty() && typeof studioEditor.syncLiveDeck === "function") {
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
    if (studioEditor.isDirty() && typeof studioEditor.syncLiveDeck === "function") {
      studioEditor.syncLiveDeck(true);
    }
  }
  // Reset focus to clean un-spoiled overview when starting talk
  activeTargetId = null;
  activeConfidence = null;
  sendCommand({ type: "manual_reset" });

  const nativeHost =
    window.webkit && window.webkit.messageHandlers && window.webkit.messageHandlers.deckavoxHost;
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
    window.webkit && window.webkit.messageHandlers && window.webkit.messageHandlers.deckavoxHost;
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
  const isVisibleField =
    (tag === "INPUT" || tag === "TEXTAREA" || tag === "SELECT") &&
    ev.target.offsetParent !== null;
  if (isVisibleField) {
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
  if (ev.key === "ArrowRight" || ev.key === "ArrowDown" || ev.key === "PageDown") {
    ev.preventDefault();
    if (!ev.repeat) switchSlideByOffset(1);
    return;
  }
  if (ev.key === "ArrowLeft" || ev.key === "ArrowUp" || ev.key === "PageUp") {
    ev.preventDefault();
    if (!ev.repeat) switchSlideByOffset(-1);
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

if (window.DeckavoxStudioEditor) {
  studioEditor = window.DeckavoxStudioEditor.create({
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
    bumpAssetRev: bumpDeckAssetRev,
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
    onNotesUpdated: () => {
      updateFocusClasses();
    },
    isConnected: () => isConnected,
    getSessionToken: () => sessionTokenValue,
    closeProjectHub,
  });
}

// ---------------------------------------------------------------------------
// Interactive First-Launch Spotlight Tour (delegated to DeckavoxTour module)
// ---------------------------------------------------------------------------
const tourCtrl = window.DeckavoxTour
  ? window.DeckavoxTour.create({
      getMode: () => currentMode,
      isHubOpen: () => document.body.classList.contains("is-hub-open"),
      isPersistedCompleted: () =>
        !latestVoiceProfile.loaded || Boolean(latestVoiceProfile.onboarding_completed),
      onCompleted: () => {
        latestVoiceProfile.onboarding_completed = true;
        sendCommand({ type: "complete_onboarding" });
      },
      closePopovers: () => closeTopbarPopovers(),
      prepareStudioForTour: () => {
        if (document.body.classList.contains("is-hub-open")) {
          document.body.classList.remove("is-hub-open");
          if (projectHubEl) projectHubEl.classList.add("is-hidden");
        }
        if (currentMode !== "edit") {
          applyPresentingUiState(false, "edit");
        }
      },
    })
  : null;

window.__cfMaybeStartFirstLaunchTour = () => {
  if (tourCtrl) tourCtrl.maybeAutoStart();
};

const hubUpdateCardEl = document.getElementById("hub-update-card");
const hubUpdateDotEl = document.getElementById("hub-update-dot");
const hubUpdateTitleEl = document.getElementById("hub-update-title");
const hubUpdateSubEl = document.getElementById("hub-update-sub");
let hasAvailableAppUpdate = false;

function renderAppUpdateStatus(info) {
  if (!info || !hubUpdateTitleEl || !hubUpdateSubEl) return;
  const isAvail = info.status === "update_available" && Boolean(info.latest);
  hasAvailableAppUpdate = isAvail;
  const curRaw = String(info.current || "0.4.0");
  const curDisplay = curRaw.startsWith("v") ? curRaw : `v${curRaw}`;
  if (hubUpdateCardEl) {
    hubUpdateCardEl.classList.toggle("is-update-available", isAvail);
    hubUpdateCardEl.title = isAvail ? `Open GitHub Releases (${info.latest})` : "";
  }
  if (hubUpdateDotEl) {
    hubUpdateDotEl.classList.toggle("is-update-available", isAvail);
    hubUpdateDotEl.classList.toggle("is-up-to-date", !isAvail);
  }
  hubUpdateTitleEl.textContent = isAvail ? "Update available" : "Up to date";
  hubUpdateSubEl.textContent = isAvail ? `${info.latest} →` : curDisplay;
}

if (hubUpdateCardEl) {
  hubUpdateCardEl.addEventListener("click", () => {
    if (!hasAvailableAppUpdate) return;
    const nativeHost =
      window.webkit && window.webkit.messageHandlers && window.webkit.messageHandlers.deckavoxHost;
    if (nativeHost) {
      try {
        nativeHost.postMessage({ action: "open_update_url" });
      } catch (_) {}
    }
  });
}

rebuildSlideDom();
renderLanguageAndItalianPackUi();
initLiveBridge();

// Ask native macOS shell for current version / update status and Italian model pack status on boot
if (
  window.webkit &&
  window.webkit.messageHandlers &&
  window.webkit.messageHandlers.deckavoxHost
) {
  try {
    window.webkit.messageHandlers.deckavoxHost.postMessage({ action: "request_update_status" });
    window.webkit.messageHandlers.deckavoxHost.postMessage({
      action: "request_italian_model_status",
    });
  } catch (_) {}
}

// Expose clean native macOS menu bar hooks for Deckavox.app WKWebView bridge
window.DeckavoxAppBridge = {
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
  setUpdateStatus(info) {
    renderAppUpdateStatus(info);
  },
  setItalianModelStatus(info) {
    applyItalianModelStatusFromHost(info);
  },
};
