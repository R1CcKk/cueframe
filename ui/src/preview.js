const TARGETS = {
  "code-shmem-load": {
    id: "code-shmem-load",
    key: "1",
    label: "Shared Load",
    range: "Lines 02 – 04",
    triggers: "shared load, sdata, coalesced read",
    transition: "Spotlight + Zoom 1.10x",
    transcript: "...each thread performs a coalesced read into sdata...",
    confidence: "0.94",
  },
  "code-sync-barrier": {
    id: "code-sync-barrier",
    key: "2",
    label: "Thread Barrier",
    range: "Line 06",
    triggers: "syncthreads, barrier, wait",
    transition: "Spotlight + Zoom 1.16x",
    transcript: "...every thread pauses and waits until block finishes...",
    confidence: "0.97",
  },
  "code-tree-loop": {
    id: "code-tree-loop",
    key: "3",
    label: "Tree Reduction",
    range: "Lines 08 – 12",
    triggers: "tree reduction, stride loop",
    transition: "Spotlight + Zoom 1.12x",
    transcript: "...iteratively halving stride in shared memory...",
    confidence: "0.91",
  },
  "chart-a100-spike": {
    id: "chart-a100-spike",
    key: "4",
    label: "A100 P99 Spike",
    range: "Series A100 (Block 1024)",
    triggers: "A100, latency spike, tail latency",
    transition: "Isolate Series + Callout",
    transcript: "...sharp tail latency spike under barrier contention...",
    confidence: "0.95",
  },
};

let activeTargetId = null;
let isFrozen = false;
let currentMode = "edit";
let stageTheme = "studio-dark";

const workspaceEl = document.getElementById("workspace");
const slideFrameEl = document.getElementById("slide-frame");
const statusDotEl = document.getElementById("status-dot");
const statusTextEl = document.getElementById("status-text");
const inspIdEl = document.getElementById("insp-id");
const inspRangeEl = document.getElementById("insp-range");
const inspTriggersEl = document.getElementById("insp-triggers");
const inspTransitionEl = document.getElementById("insp-transition");
const inspTranscriptEl = document.getElementById("insp-transcript");
const activeFooterEl = document.getElementById("active-footer");

function render() {
  workspaceEl.setAttribute("data-mode", currentMode);
  slideFrameEl.setAttribute("data-stage-theme", stageTheme);

  document.querySelectorAll("[data-mode-btn]").forEach((btn) => {
    btn.classList.toggle("is-active", btn.getAttribute("data-mode-btn") === currentMode);
  });

  const themeBtn = document.getElementById("theme-toggle");
  themeBtn.textContent = stageTheme === "studio-dark" ? "STAGE: DARK" : "STAGE: PAPER";

  statusDotEl.classList.toggle("is-frozen", isFrozen);
  statusTextEl.textContent = isFrozen ? "FROZEN" : "LIVE";

  slideFrameEl.classList.toggle("has-focus", activeTargetId !== null);

  document.querySelectorAll("[data-target-el]").forEach((el) => {
    el.classList.toggle("is-focused", el.getAttribute("data-target-el") === activeTargetId);
  });

  document.querySelectorAll("[data-pill]").forEach((pill) => {
    pill.classList.toggle("is-active", pill.getAttribute("data-pill") === activeTargetId);
  });

  const spec = activeTargetId ? TARGETS[activeTargetId] : null;
  if (spec) {
    inspIdEl.textContent = spec.id;
    inspRangeEl.textContent = spec.range;
    inspTriggersEl.textContent = spec.triggers;
    inspTransitionEl.textContent = spec.transition;
    inspTranscriptEl.textContent = spec.transcript;
    activeFooterEl.textContent = `FOCUS: ${spec.id} (${spec.confidence})`;
  } else {
    inspIdEl.textContent = "overview (none)";
    inspRangeEl.textContent = "Full Slide";
    inspTriggersEl.textContent = "—";
    inspTransitionEl.textContent = "Overview 1.00x";
    inspTranscriptEl.textContent = "Waiting for voice cue...";
    activeFooterEl.textContent = "FOCUS: OVERVIEW";
  }
}

function setFocus(targetId) {
  activeTargetId = activeTargetId === targetId ? null : targetId;
  render();
}

document.querySelectorAll("[data-mode-btn]").forEach((btn) => {
  btn.addEventListener("click", () => {
    currentMode = btn.getAttribute("data-mode-btn");
    render();
  });
});

document.getElementById("freeze-toggle").addEventListener("click", () => {
  isFrozen = !isFrozen;
  render();
});

document.getElementById("theme-toggle").addEventListener("click", () => {
  stageTheme = stageTheme === "studio-dark" ? "paper-crisp" : "studio-dark";
  render();
});

document.querySelectorAll("[data-target-el]").forEach((el) => {
  el.addEventListener("click", () => setFocus(el.getAttribute("data-target-el")));
});

document.querySelectorAll("[data-pill]").forEach((pill) => {
  pill.addEventListener("click", () => setFocus(pill.getAttribute("data-pill")));
});

window.addEventListener("keydown", (ev) => {
  if (ev.code === "Space") {
    ev.preventDefault();
    isFrozen = !isFrozen;
    render();
    return;
  }
  if (ev.key === "Escape" || ev.key === "0") {
    activeTargetId = null;
    render();
    return;
  }
  const byKey = Object.values(TARGETS).find((t) => t.key === ev.key);
  if (byKey) {
    activeTargetId = byKey.id;
    render();
  }
});

render();
