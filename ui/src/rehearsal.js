// Deckavox 60-Second Guided Live Voice Check Controller (step-by-step read-aloud soundcheck).
// Dual-mode: attaches to window.DeckavoxRehearsal in browser and exports pure helpers for Node tests.
(function (root) {
  function formatReadAloudPrompt(label, triggers, activeLanguage) {
    const mainTrig =
      Array.isArray(triggers) && triggers.length > 0 && triggers[0].trim()
        ? triggers[0].trim()
        : String(label || "this section").trim();
    const normLang = String(activeLanguage || "auto").toLowerCase();
    if (normLang.startsWith("it")) {
      return `"Qui vediamo ${mainTrig}"`;
    }
    return `"Let's look at ${mainTrig}"`;
  }

  function buildRehearsalItemsForSlide(slide, slideIdx, flatTargets, activeLanguage) {
    const items = [];
    if (!slide) return items;
    (flatTargets || []).forEach(({ target }) => {
      const trigs = Array.isArray(target.triggers) ? target.triggers : [];
      items.push({
        slideId: slide.id,
        slideIdx,
        targetId: target.id,
        label: target.label || target.id,
        triggers: trigs,
        promptPhrase: formatReadAloudPrompt(target.label || target.id, trigs, activeLanguage),
        status: "missed",
        note: "Waiting to be spoken",
        bestConf: 0,
        isMicProbe: false,
      });
    });
    if (items.length === 0) {
      const isIt = String(activeLanguage || "auto").toLowerCase().startsWith("it");
      items.push({
        slideId: slide.id,
        slideIdx,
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

  function evaluateTranscriptOnItems(items, currentIdx, msg) {
    let advanced = false;
    let changed = false;
    const probe = items.find((x) => x.isMicProbe);
    if (probe && msg.text && msg.text.trim().split(/\s+/).length >= 3 && probe.status !== "matched") {
      probe.status = "matched";
      probe.bestConf = 1.0;
      probe.note = `Heard cleanly: "${msg.text.trim().slice(0, 44)}"`;
      return { changed: true, advanced: true };
    }
    if (msg.target_id) {
      const idx = items.findIndex((x) => x.targetId === msg.target_id);
      if (idx >= 0) {
        const item = items[idx];
        const conf = typeof msg.confidence === "number" ? msg.confidence : 0;
        const margin = typeof msg.margin === "number" ? msg.margin : 1.0;
        item.bestConf = Math.max(item.bestConf, conf);
        if (margin < 0.08 && item.status !== "matched") {
          item.status = "ambiguous";
          item.note = `Low separation margin (${margin.toFixed(2)}) — overlaps another cue`;
          changed = true;
        } else if (conf >= 0.55 && margin >= 0.08) {
          const wasMatched = item.status === "matched";
          item.status = "matched";
          item.note = `Matched via "${(msg.text || "").slice(0, 36)}"`;
          changed = true;
          if (!wasMatched && idx === currentIdx) {
            advanced = true;
          }
        } else if (conf >= 0.35 && item.status === "missed") {
          item.status = "ambiguous";
          item.note = `Weak match (${Math.round(conf * 100)}%) — refine or calibrate trigger`;
          changed = true;
        }
      }
    }
    return { changed, advanced };
  }

  function create(ctx) {
    const modalEl = document.getElementById("rehearsal-modal");
    const timerEl = document.getElementById("rehearsal-timer");
    const promptCardEl = document.getElementById("rehearsal-prompt-card");
    const stepLabelEl = document.getElementById("rehearsal-step-label");
    const promptPhraseEl = document.getElementById("rehearsal-prompt-phrase");
    const promptHintEl = document.getElementById("rehearsal-prompt-hint");
    const skipBtnEl = document.getElementById("btn-rehearsal-skip");
    const micLabelEl = document.getElementById("rehearsal-mic-label");
    const langLabelEl = document.getElementById("rehearsal-lang-label");
    const transcriptEl = document.getElementById("rehearsal-transcript");
    const statsEl = document.getElementById("rehearsal-stats");
    const listEl = document.getElementById("rehearsal-list");
    const closeBtnEl = document.getElementById("btn-rehearsal-close");
    const toggleBtnEl = document.getElementById("btn-rehearsal-toggle");
    const audioTriggerEl = document.getElementById("btn-voice-rehearsal");
    const preflightTriggerEl = document.getElementById("btn-preflight-rehearsal");

    let active = false;
    let secondsLeft = 60;
    let intervalId = null;
    let items = [];
    let currentIdx = 0;

    function stop() {
      active = false;
      if (intervalId !== null) {
        clearInterval(intervalId);
        intervalId = null;
      }
      render();
    }

    function advanceCursor() {
      if (items.length === 0) return;
      for (let offset = 1; offset <= items.length; offset += 1) {
        const idx = (currentIdx + offset) % items.length;
        if (items[idx].status !== "matched") {
          currentIdx = idx;
          return;
        }
      }
      if (active) {
        stop();
        if (transcriptEl) {
          transcriptEl.textContent = "All cues verified cleanly — you are ready to present!";
        }
      }
    }

    function render() {
      if (!modalEl) return;
      if (timerEl) {
        const m = Math.floor(secondsLeft / 60);
        const s = secondsLeft % 60;
        timerEl.textContent = `${String(m).padStart(2, "0")}:${String(s).padStart(2, "0")}`;
        timerEl.classList.toggle("is-running", active);
      }
      if (toggleBtnEl) {
        toggleBtnEl.textContent = active
          ? "Stop Check"
          : secondsLeft < 60
            ? "Restart 60s Check"
            : "Start 60s Check";
      }
      if (langLabelEl) {
        langLabelEl.textContent = `LANG: ${String(ctx.getActiveLanguage() || "en").toUpperCase()}`;
      }
      const matched = items.filter((x) => x.status === "matched").length;
      const ambiguous = items.filter((x) => x.status === "ambiguous").length;
      const missed = items.filter((x) => x.status === "missed").length;
      const allDone = items.length > 0 && matched === items.length;

      if (promptCardEl && stepLabelEl && promptPhraseEl) {
        promptCardEl.classList.toggle("is-complete", allDone);
        if (allDone) {
          stepLabelEl.textContent = `COMPLETE · ${matched}/${items.length} VERIFIED`;
          promptPhraseEl.textContent = "All cues recognized cleanly — ready for live stage!";
          if (promptHintEl) {
            promptHintEl.textContent = "Your microphone, room noise gate, and triggers are working.";
          }
          if (skipBtnEl) skipBtnEl.classList.add("is-hidden");
        } else if (items.length > 0) {
          const cur = items[Math.min(currentIdx, items.length - 1)];
          stepLabelEl.textContent = active
            ? `STEP ${currentIdx + 1} OF ${items.length} · READ ALOUD NOW`
            : `STEP ${currentIdx + 1} OF ${items.length} · PHRASE TO READ`;
          promptPhraseEl.textContent = cur.promptPhrase;
          if (promptHintEl) {
            const altTrigs =
              cur.triggers.length > 1 ? ` · Alternatives: ${cur.triggers.slice(1).join(", ")}` : "";
            promptHintEl.textContent = `Target: ${cur.label}${altTrigs}`;
          }
          if (skipBtnEl) {
            skipBtnEl.classList.toggle("is-hidden", !active || items.length <= 1);
          }
        }
      }

      if (statsEl) {
        statsEl.textContent = "";
        [
          { text: `${matched} matched`, cls: "is-ok" },
          { text: `${ambiguous} ambiguous`, cls: ambiguous > 0 ? "is-review" : "" },
          { text: `${missed} missed`, cls: missed > 0 ? "is-missed" : "" },
        ].forEach((st) => {
          const pill = document.createElement("span");
          pill.className = `cf-stat-pill mono${st.cls ? ` ${st.cls}` : ""}`;
          pill.textContent = st.text;
          statsEl.appendChild(pill);
        });
      }

      if (listEl) {
        listEl.textContent = "";
        items.forEach((it, idx) => {
          const isCur = idx === currentIdx && !allDone;
          const row = document.createElement("div");
          row.className = `cf-modal-row is-clickable${isCur ? " is-current" : ""}`;
          row.addEventListener("click", () => {
            currentIdx = idx;
            render();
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
                : isCur && active
                  ? "LISTENING…"
                  : "MISSED";
          row.appendChild(main);
          row.appendChild(badge);
          listEl.appendChild(row);
        });
      }
    }

    function rebuildItems() {
      const slide = ctx.getActiveSlide();
      const deck = ctx.getDeck();
      const sIdx = slide && deck ? deck.slides.findIndex((s) => s.id === slide.id) : 0;
      return buildRehearsalItemsForSlide(
        slide,
        sIdx,
        slide ? ctx.getSlideTargetsFlat(slide) : [],
        ctx.getActiveLanguage()
      );
    }

    function start() {
      if (!ctx.isConnected()) {
        if (transcriptEl) {
          transcriptEl.textContent = "Engine offline — connect live microphone to run check.";
        }
        return;
      }
      items = rebuildItems();
      currentIdx = 0;
      secondsLeft = 60;
      active = true;
      ctx.ensureUnfrozen();
      if (transcriptEl) {
        transcriptEl.textContent = "Listening — read the highlighted phrase above aloud…";
      }
      if (intervalId !== null) clearInterval(intervalId);
      intervalId = setInterval(() => {
        secondsLeft -= 1;
        if (secondsLeft <= 0) {
          secondsLeft = 0;
          stop();
          if (transcriptEl) {
            transcriptEl.textContent =
              "60s Voice Check complete — review missed or ambiguous cues below.";
          }
          return;
        }
        render();
      }, 1000);
      render();
    }

    function open() {
      ctx.closePopovers();
      items = rebuildItems();
      currentIdx = 0;
      secondsLeft = 60;
      active = false;
      if (modalEl) modalEl.classList.remove("is-hidden");
      render();
    }

    function close() {
      stop();
      if (modalEl) modalEl.classList.add("is-hidden");
    }

    if (audioTriggerEl) audioTriggerEl.addEventListener("click", open);
    if (preflightTriggerEl) preflightTriggerEl.addEventListener("click", open);
    if (closeBtnEl) closeBtnEl.addEventListener("click", close);
    if (skipBtnEl) {
      skipBtnEl.addEventListener("click", () => {
        const cur = items[currentIdx];
        if (cur && cur.status !== "matched") {
          cur.note = "Skipped — try simplifying or calibrating its trigger";
        }
        advanceCursor();
        render();
      });
    }
    if (toggleBtnEl) {
      toggleBtnEl.addEventListener("click", () => {
        if (active) stop();
        else start();
      });
    }

    return {
      open,
      close,
      setLanguageLabel(lang) {
        if (langLabelEl) {
          langLabelEl.textContent = `LANG: ${String(lang || "en").toUpperCase()}`;
        }
        if (modalEl && !modalEl.classList.contains("is-hidden") && !active) {
          items = rebuildItems();
          currentIdx = 0;
          render();
        }
      },
      onVu(vuStr) {
        if (micLabelEl && modalEl && !modalEl.classList.contains("is-hidden")) {
          micLabelEl.textContent = vuStr;
        }
      },
      onTranscript(msg) {
        if (!active) return;
        if (transcriptEl && msg.text) transcriptEl.textContent = `"${msg.text}"`;
        const res = evaluateTranscriptOnItems(items, currentIdx, msg);
        if (res.advanced) advanceCursor();
        if (res.changed) render();
      },
      onFocus(msg) {
        if (!active || !msg.target_id) return;
        const idx = items.findIndex((x) => x.targetId === msg.target_id);
        if (idx >= 0) {
          const item = items[idx];
          const conf = typeof msg.confidence === "number" ? msg.confidence : 0.85;
          item.bestConf = Math.max(item.bestConf, conf);
          const wasMatched = item.status === "matched";
          if (item.status !== "ambiguous") {
            item.status = "matched";
            item.note = "Triggered live on Stage";
            if (!wasMatched && idx === currentIdx) advanceCursor();
          }
          render();
        }
      },
    };
  }

  const api = {
    formatReadAloudPrompt,
    buildRehearsalItemsForSlide,
    evaluateTranscriptOnItems,
    create,
  };

  if (typeof module !== "undefined" && module.exports) {
    module.exports = api;
  }
  if (root) {
    root.DeckavoxRehearsal = api;
  }
})(typeof window !== "undefined" ? window : globalThis);
