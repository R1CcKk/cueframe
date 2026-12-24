// Cueframe Interactive First-Launch Spotlight Tour (100% strict CSP via SVG mask + WAAPI).
(function (root) {
  const TOUR_STORAGE_KEY = "cf_onboarding_v1_done";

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
      body: "Every effect creates a cue here. Edit its spoken triggers in the inspector or press C (Calibrate) to teach Cueframe how you naturally pronounce technical terms across all decks.",
    },
    {
      selector: "#btn-audio-menu",
      title: "Microphone, Language & Speaker Lock",
      body: "Pick your input microphone, calibrate room noise, switch speech language (Auto / EN / IT), enable Speaker Lock to ignore audience voices, or toggle Auto-Slide Navigation.",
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

  function create(ctx) {
    const overlayEl = document.getElementById("tour-overlay");
    const svgEl = document.getElementById("tour-svg");
    const cutoutEl = document.getElementById("tour-cutout");
    const ringEl = document.getElementById("tour-ring");
    const cardEl = document.getElementById("tour-card");
    const stepBadgeEl = document.getElementById("tour-step-badge");
    const titleEl = document.getElementById("tour-title");
    const bodyEl = document.getElementById("tour-body");
    const dotsEl = document.getElementById("tour-dots");
    const skipBtnEl = document.getElementById("btn-tour-skip");
    const prevBtnEl = document.getElementById("btn-tour-prev");
    const nextBtnEl = document.getElementById("btn-tour-next");
    const menuTourBtnEl = document.getElementById("btn-menu-tour");
    const guideTourBtnEl = document.getElementById("btn-guide-tour");

    let active = false;
    let stepIdx = 0;

    function positionStep(animateCard) {
      if (!active || !overlayEl || !cardEl) return;
      const step = TOUR_STEPS[stepIdx];
      if (!step) return;

      const vw = window.innerWidth;
      const vh = window.innerHeight;
      if (svgEl) svgEl.setAttribute("viewBox", `0 0 ${vw} ${vh}`);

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

      [cutoutEl, ringEl].forEach((node) => {
        if (!node) return;
        node.setAttribute("x", rx.toFixed(1));
        node.setAttribute("y", ry.toFixed(1));
        node.setAttribute("width", Math.max(0, rw).toFixed(1));
        node.setAttribute("height", Math.max(0, rh).toFixed(1));
      });

      if (stepBadgeEl) stepBadgeEl.textContent = `STEP ${stepIdx + 1} OF ${TOUR_STEPS.length}`;
      if (titleEl) titleEl.textContent = step.title;
      if (bodyEl) bodyEl.textContent = step.body;
      if (prevBtnEl) prevBtnEl.disabled = stepIdx === 0;
      if (nextBtnEl) nextBtnEl.textContent = stepIdx === TOUR_STEPS.length - 1 ? "Finish" : "Next";
      if (dotsEl) {
        dotsEl.textContent = "";
        TOUR_STEPS.forEach((_, idx) => {
          const d = document.createElement("span");
          d.className = idx === stepIdx ? "tour-dot is-active" : "tour-dot";
          dotsEl.appendChild(d);
        });
      }

      const cardRect = cardEl.getBoundingClientRect();
      const cw = cardRect.width || 340;
      const ch = cardRect.height || 180;
      const gap = 14;
      let cx = rx;
      let cy = ry + rh + gap;

      if (cy + ch > vh - 16) {
        if (ry - gap - ch >= 16) {
          cy = ry - gap - ch;
        } else if (rx - gap - cw >= 16) {
          cx = rx - gap - cw;
          cy = Math.max(16, Math.min(vh - ch - 16, ry));
        } else {
          cx = Math.min(vw - cw - 16, rx + rw + gap);
          cy = Math.max(16, Math.min(vh - ch - 16, ry));
        }
      }
      cx = Math.max(16, Math.min(vw - cw - 16, cx));
      cy = Math.max(16, Math.min(vh - ch - 16, cy));

      if (typeof cardEl.animate === "function") {
        cardEl.animate([{ transform: `translate3d(${cx.toFixed(1)}px, ${cy.toFixed(1)}px, 0)` }], {
          duration: animateCard ? 220 : 0,
          easing: "cubic-bezier(0.16, 1, 0.3, 1)",
          fill: "forwards",
        });
      }
    }

    function finish() {
      active = false;
      if (overlayEl) overlayEl.classList.add("is-hidden");
      try {
        localStorage.setItem(TOUR_STORAGE_KEY, "1");
      } catch (_) {}
      if (ctx.onCompleted) {
        ctx.onCompleted();
      }
    }

    function start(force) {
      if (!overlayEl) return;
      if (!force) {
        if (ctx.getMode() !== "edit" || ctx.isHubOpen()) return;
        if (ctx.isPersistedCompleted && ctx.isPersistedCompleted()) return;
        try {
          if (localStorage.getItem(TOUR_STORAGE_KEY) === "1") return;
        } catch (_) {}
      } else {
        ctx.prepareStudioForTour();
      }
      ctx.closePopovers();
      active = true;
      stepIdx = 0;
      overlayEl.classList.remove("is-hidden");
      requestAnimationFrame(() => positionStep(false));
    }

    if (skipBtnEl) skipBtnEl.addEventListener("click", finish);
    if (prevBtnEl) {
      prevBtnEl.addEventListener("click", () => {
        if (stepIdx > 0) {
          stepIdx -= 1;
          positionStep(true);
        }
      });
    }
    if (nextBtnEl) {
      nextBtnEl.addEventListener("click", () => {
        if (stepIdx < TOUR_STEPS.length - 1) {
          stepIdx += 1;
          positionStep(true);
        } else {
          finish();
        }
      });
    }
    if (menuTourBtnEl) menuTourBtnEl.addEventListener("click", () => start(true));
    if (guideTourBtnEl) guideTourBtnEl.addEventListener("click", () => start(true));
    window.addEventListener("resize", () => {
      if (active) positionStep(false);
    });
    window.addEventListener(
      "keydown",
      (ev) => {
        if (!active) return;
        if (ev.key === "Escape") {
          ev.preventDefault();
          ev.stopImmediatePropagation();
          finish();
        } else if (ev.key === "ArrowRight" || ev.key === "Enter") {
          ev.preventDefault();
          ev.stopImmediatePropagation();
          if (stepIdx < TOUR_STEPS.length - 1) {
            stepIdx += 1;
            positionStep(true);
          } else {
            finish();
          }
        } else if (ev.key === "ArrowLeft") {
          ev.preventDefault();
          ev.stopImmediatePropagation();
          if (stepIdx > 0) {
            stepIdx -= 1;
            positionStep(true);
          }
        }
      },
      true
    );

    return {
      start,
      finish,
      maybeAutoStart() {
        setTimeout(() => start(false), 380);
      },
    };
  }

  const api = { TOUR_STEPS, create };
  if (typeof module !== "undefined" && module.exports) {
    module.exports = api;
  }
  if (root) {
    root.CueframeTour = api;
  }
})(typeof window !== "undefined" ? window : globalThis);
