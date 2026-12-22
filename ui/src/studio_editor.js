// Cueframe Visual Studio Editor (`EDIT` surface):
// Handles multi-format file import (.pdf, .pptx, .csv, code), Apple M2 PDF Vision auto-detect,
// visual box & flow_path creation, live target/effect editing, and authenticated deck saving.
// 100% strict CSP compliant (zero inline styles, zero innerHTML).

(function () {
  window.CueframeStudioEditor = {
    create(ctx) {
      let currentTool = "select"; // "select" | "draw-box" | "flow-path"
      let isDirty = false;

      const stageViewportEl = document.getElementById("stage-viewport");
      const studioStatusEl = document.getElementById("studio-status");
      const importProvenanceBadgeEl = document.getElementById("import-provenance-badge");
      const importInputEl = document.getElementById("import-file-input");
      const updateDeckInputEl = document.getElementById("update-deck-input");
      const menuUpdateDeckBtnEl = document.getElementById("btn-menu-update-deck");
      const updateModalEl = document.getElementById("update-deck-modal");
      const updateModalSubEl = document.getElementById("update-modal-sub");
      const updateModalRendererEl = document.getElementById("update-modal-renderer");
      const updateModalWarnEl = document.getElementById("update-modal-warn");
      const updateModalStatsEl = document.getElementById("update-modal-stats");
      const updateModalListEl = document.getElementById("update-modal-list");
      const updateCancelBtnEl = document.getElementById("btn-update-cancel");
      const updateConfirmBtnEl = document.getElementById("btn-update-confirm");
      let pendingUpdatePlan = null;
      const toolSelectBtnEl = document.getElementById("btn-tool-select");
      const ribbonTrayEl = document.getElementById("ribbon-tray");
      const chartAnimateRibbonBtnEl = document.getElementById("btn-chart-animate-ribbon");
      const chartAnimateRibbonTitleEl = document.getElementById("rb-chart-animate-title");
      const chartAnimateRibbonSubEl = document.getElementById("rb-chart-animate-sub");
      const chartBaseRibbonBtnEl = document.getElementById("btn-chart-base-ribbon");
      const chartBaseRibbonTitleEl = document.getElementById("rb-chart-base-title");
      const toolGuideBarEl = document.getElementById("tool-guide-bar");
      const toolGuideTextEl = document.getElementById("tool-guide-text");
      const finishFlowBtnEl = document.getElementById("btn-finish-flow");
      const cancelToolBtnEl = document.getElementById("btn-cancel-tool");
      const detectPdfBtnEl = document.getElementById("btn-detect-pdf");
      const addTargetBtnEl = document.getElementById("btn-add-target");
      const layoutToggleBtnEl = document.getElementById("btn-layout-toggle");
      const saveDeckBtnEl = document.getElementById("btn-save-deck");
      const saveAsBtnEl = document.getElementById("btn-save-as");
      const undoBtnEl = document.getElementById("btn-undo");
      const redoBtnEl = document.getElementById("btn-redo");
      const edLinkedGroupEl = document.getElementById("ed-linked-group");
      let liveSyncTimer = null;
      let autoSaveTimer = null;
      let isSavingToDisk = false;
      let activeRibbonTab = "focus";
      const undoStack = [];
      const redoStack = [];
      const MAX_UNDO = 40;

      const edSlideTitleEl = document.getElementById("ed-slide-title");
      const edTargetFieldsEl = document.getElementById("ed-target-fields");
      const edLabelEl = document.getElementById("ed-label");
      const edActionEl = document.getElementById("ed-action");
      const edZoomEl = document.getElementById("ed-zoom");
      const edDurationEl = document.getElementById("ed-duration");
      const edDimEl = document.getElementById("ed-dim");
      const edFeatherEl = document.getElementById("ed-feather");
      const edDimFieldEl = document.getElementById("ed-dim-field");
      const edFeatherFieldEl = document.getElementById("ed-feather-field");
      const edAccentGroupEl = document.getElementById("ed-accent-group");
      const edMaskGroupEl = document.getElementById("ed-mask-group");
      const edThresholdGroupEl = document.getElementById("ed-threshold-group");
      const edThresholdYEl = document.getElementById("ed-threshold-y");
      const edCaptionInlineEl = document.getElementById("ed-caption-inline");
      const edCaptionGroupEl = document.getElementById("ed-caption-group");
      const edCaptionEl = document.getElementById("ed-caption");
      const edLinesGroupEl = document.getElementById("ed-lines-group");
      const edLineStartEl = document.getElementById("ed-line-start");
      const edLineEndEl = document.getElementById("ed-line-end");
      const edChartGroupEl = document.getElementById("ed-chart-group");
      const edSeriesEl = document.getElementById("ed-series");
      const edX0El = document.getElementById("ed-x0");
      const edX1El = document.getElementById("ed-x1");
      const edCalloutXEl = document.getElementById("ed-callout-x");
      const edLinkedEl = document.getElementById("ed-linked");
      const edTriggersEl = document.getElementById("ed-triggers");
      const previewEffectBtnEl = document.getElementById("btn-preview-effect");
      const deleteTargetBtnEl = document.getElementById("btn-delete-target");
      const detectReviewBoxEl = document.getElementById("detect-review-box");
      const detectReviewTitleEl = document.getElementById("detect-review-title");
      const importOverlayEl = document.getElementById("import-overlay");
      const importOverlayTitleEl = document.getElementById("import-overlay-title");
      const importOverlaySubEl = document.getElementById("import-overlay-sub");

      function setImportOverlay(visible, title, sub) {
        if (!importOverlayEl) return;
        if (title && importOverlayTitleEl) importOverlayTitleEl.textContent = title;
        if (sub && importOverlaySubEl) importOverlaySubEl.textContent = sub;
        importOverlayEl.classList.toggle("is-hidden", !visible);
      }
      const detectReviewListEl = document.getElementById("detect-review-list");
      const detectApplyBtnEl = document.getElementById("btn-detect-apply");
      const detectCancelBtnEl = document.getElementById("btn-detect-cancel");
      const chartOfferBoxEl = document.getElementById("chart-offer-box");
      const chartOfferTitleEl = document.getElementById("chart-offer-title");
      const chartOfferDescEl = document.getElementById("chart-offer-desc");
      const chartActivateBtnEl = document.getElementById("btn-chart-activate");
      const chartDismissBtnEl = document.getElementById("btn-chart-dismiss");
      const chartPickerRowEl = document.getElementById("ed-chart-picker-row");
      const chartPickerLabelEl = document.getElementById("ed-chart-picker-label");
      const chartPickerEl = document.getElementById("ed-chart-picker");
      const chartReopenBarEl = document.getElementById("ed-chart-reopen-bar");
      const chartReopenBtnEl = document.getElementById("btn-chart-reopen");
      const chartDisableBtnEl = document.getElementById("btn-chart-disable");
      const inlineChartBarEl = document.getElementById("ed-inline-chart-bar");
      const chartBaseToggleBtnEl = document.getElementById("btn-chart-base-toggle");
      const addChartCueBtnEl = document.getElementById("btn-add-chart-cue");
      const edBarChipsGroupEl = document.getElementById("ed-bar-chips-group");
      const edBarChipsEl = document.getElementById("ed-bar-chips");

      let pendingDetections = null; // { slideId, elId, regions: [], checked: boolean[] }
      const selectedChartIdxBySlide = new Map();

      function updateImportProvenanceBadge() {
        if (!importProvenanceBadgeEl) return;
        const deck = ctx.getDeck();
        const renderer = deck && typeof deck.import_renderer === "string" ? deck.import_renderer : "";
        if (!renderer) {
          importProvenanceBadgeEl.classList.add("is-hidden");
          importProvenanceBadgeEl.textContent = "";
          importProvenanceBadgeEl.classList.remove("is-fallback");
          return;
        }
        const isFallback =
          Boolean(deck && deck.import_is_fallback) || /native-cpp/i.test(renderer);
        importProvenanceBadgeEl.textContent = isFallback
          ? `Structured Fallback · ${renderer}`
          : `Imported via ${renderer}`;
        importProvenanceBadgeEl.title = isFallback
          ? "PPTX was imported via native structured reconstruction (layout may differ from PowerPoint; install Keynote/LibreOffice or export PDF for pixel-exact slides)"
          : `Original slide layout rendered via ${renderer}`;
        importProvenanceBadgeEl.classList.toggle("is-fallback", isFallback);
        importProvenanceBadgeEl.classList.remove("is-hidden");
      }

      function getSlidePdfElement(slide) {
        if (!slide || !Array.isArray(slide.elements)) return null;
        return slide.elements.find((e) => e.type === "pdf_hotspot") || null;
      }

      function ensureSlideChartArrays(pdfEl) {
        if (!pdfEl) return { offers: [], active: [] };
        if (!Array.isArray(pdfEl.detected_charts)) {
          pdfEl.detected_charts = [];
          if (pdfEl.detected_chart && pdfEl.detected_chart.inline_chart) {
            const legacy = JSON.parse(JSON.stringify(pdfEl.detected_chart));
            if (!legacy.chart_id) legacy.chart_id = "chart-1";
            if (!legacy.inline_chart.chart_id) legacy.inline_chart.chart_id = legacy.chart_id;
            legacy.dismissed = Boolean(pdfEl.chart_offer_dismissed);
            pdfEl.detected_charts.push(legacy);
          }
        }
        if (!Array.isArray(pdfEl.inline_charts)) {
          pdfEl.inline_charts = [];
          if (pdfEl.inline_chart) {
            const ic = pdfEl.inline_chart;
            if (!ic.chart_id) ic.chart_id = "chart-1";
            pdfEl.inline_charts.push(ic);
          }
        }
        return { offers: pdfEl.detected_charts, active: pdfEl.inline_charts };
      }

      function getSelectedChartIndex(slide) {
        if (!slide) return 0;
        const pdfEl = getSlidePdfElement(slide);
        const { offers, active } = ensureSlideChartArrays(pdfEl);
        const total = Math.max(offers.length, active.length);
        if (total <= 1) return 0;
        const cur = selectedChartIdxBySlide.get(slide.id) || 0;
        return Math.max(0, Math.min(total - 1, cur));
      }

      function getSlideChartOffer(slide, chartIdx = null) {
        const pdfEl = getSlidePdfElement(slide);
        if (!pdfEl) return null;
        const { offers } = ensureSlideChartArrays(pdfEl);
        if (offers.length === 0) return null;
        const idx = chartIdx === null ? getSelectedChartIndex(slide) : chartIdx;
        return offers[Math.max(0, Math.min(offers.length - 1, idx))] || null;
      }

      function getActiveInlineChartForSlide(slide, chartIdx = null) {
        const pdfEl = getSlidePdfElement(slide);
        if (!pdfEl) return null;
        const { offers, active } = ensureSlideChartArrays(pdfEl);
        if (active.length === 0) return null;
        const offer = getSlideChartOffer(slide, chartIdx);
        if (offer && offer.chart_id) {
          const byId = active.find((c) => c && c.chart_id === offer.chart_id);
          if (byId) return byId;
          return null;
        }
        const idx = chartIdx === null ? getSelectedChartIndex(slide) : chartIdx;
        return active[Math.max(0, Math.min(active.length - 1, idx))] || null;
      }

      function syncLegacySingleChartFields(pdfEl) {
        if (!pdfEl) return;
        const { offers, active } = ensureSlideChartArrays(pdfEl);
        if (offers.length > 0) {
          pdfEl.detected_chart = offers[0];
        }
        if (active.length > 0) {
          pdfEl.inline_chart = active[0];
        } else {
          delete pdfEl.inline_chart;
        }
      }

      function isChartAction(action) {
        return (
          action === "trace_segment" ||
          action === "callout_delta" ||
          action === "isolate_series" ||
          action === "threshold_line" ||
          action === "delta_bracket"
        );
      }

      function activateDetectedChartOnSlide(slide, options = {}) {
        const pdfEl = getSlidePdfElement(slide);
        const chartIdx =
          typeof options.chartIndex === "number" ? options.chartIndex : getSelectedChartIndex(slide);
        const offer = getSlideChartOffer(slide, chartIdx);
        if (!slide || !pdfEl || !offer || !offer.inline_chart) {
          return false;
        }
        pushUndoSnapshot();
        const { active } = ensureSlideChartArrays(pdfEl);
        const cid = offer.chart_id || `chart-${chartIdx + 1}`;
        offer.chart_id = cid;
        offer.dismissed = false;
        pdfEl.chart_offer_dismissed = false;

        const icCopy = JSON.parse(JSON.stringify(offer.inline_chart));
        icCopy.chart_id = cid;
        const existingPos = active.findIndex((c) => c && c.chart_id === cid);
        if (existingPos >= 0) {
          active[existingPos] = icCopy;
        } else {
          active.push(icCopy);
        }
        syncLegacySingleChartFields(pdfEl);

        if (!Array.isArray(pdfEl.targets)) {
          pdfEl.targets = [];
        }
        const alreadyHasChartCues = pdfEl.targets.some(
          (t) =>
            t &&
            t.transition &&
            isChartAction(t.transition.action) &&
            ((t.transition.chart_id || "chart-1") === cid)
        );
        let addedCount = 0;
        let firstTid = null;
        if (!options.skipDefaultCues && !alreadyHasChartCues) {
          const newTargets = JSON.parse(JSON.stringify(offer.inline_targets || []));
          const existingTids = collectSlideTargetIds(slide);
          newTargets.forEach((t) => {
            if (existingTids.has(t.id)) {
              t.id = makeUniqueId(t.id.slice(0, 32), existingTids);
            }
            existingTids.add(t.id);
            if (!t.transition) t.transition = {};
            t.transition.chart_id = cid;
            pdfEl.targets.push(t);
            addedCount += 1;
            if (!firstTid) firstTid = t.id;
          });
        } else if (alreadyHasChartCues) {
          const firstChartCue = pdfEl.targets.find(
            (t) =>
              t &&
              t.transition &&
              isChartAction(t.transition.action) &&
              ((t.transition.chart_id || "chart-1") === cid)
          );
          if (firstChartCue) firstTid = firstChartCue.id;
        }
        markDirty(true);
        if (!options.keepFocus && firstTid) {
          ctx.setActiveTarget(firstTid);
        }
        if (!options.deferRebuild) {
          ctx.rebuildAndKeepFocus();
          syncLiveDeck(true);
          setStatus(
            addedCount > 0
              ? `Chart "${offer.title || cid}" animated in-place (${addedCount} voice cues ready)`
              : `Chart "${offer.title || cid}" animation re-enabled`
          );
        }
        return true;
      }

      function disableInlineChartOnSlide(slide) {
        const pdfEl = getSlidePdfElement(slide);
        const activeIc = getActiveInlineChartForSlide(slide);
        if (!slide || !pdfEl || !activeIc) {
          return false;
        }
        pushUndoSnapshot();
        const { offers, active } = ensureSlideChartArrays(pdfEl);
        const cid = activeIc.chart_id || "chart-1";
        const offer = offers.find((o) => o && o.chart_id === cid);
        const existingChartTargets = (pdfEl.targets || []).filter(
          (t) =>
            t &&
            t.transition &&
            isChartAction(t.transition.action) &&
            ((t.transition.chart_id || "chart-1") === cid)
        );
        if (offer) {
          offer.inline_chart = JSON.parse(JSON.stringify(activeIc));
          offer.dismissed = true;
        } else {
          offers.push({
            chart_id: cid,
            title: activeIc.title || "Embedded Chart",
            chart_kind: activeIc.chart_kind || "bar_col",
            series_count: 1,
            points_count: Array.isArray(activeIc.values) ? activeIc.values.length : 0,
            regimes_count: Math.max(1, existingChartTargets.length),
            inline_chart: JSON.parse(JSON.stringify(activeIc)),
            inline_targets: JSON.parse(JSON.stringify(existingChartTargets)),
            dismissed: true,
          });
        }
        pdfEl.inline_charts = active.filter((c) => c && c.chart_id !== cid);
        syncLegacySingleChartFields(pdfEl);
        if (pdfEl.inline_charts.length === 0) {
          pdfEl.chart_offer_dismissed = true;
        }
        markDirty(true);
        ctx.setActiveTarget(null);
        ctx.rebuildAndKeepFocus();
        syncLiveDeck(true);
        setStatus("Chart set back to static — click 'Animate Slide Chart' anytime to re-enable");
        return true;
      }

      function updateUndoButtons() {
        if (undoBtnEl) undoBtnEl.disabled = undoStack.length === 0;
        if (redoBtnEl) redoBtnEl.disabled = redoStack.length === 0;
      }

      function captureSnapshot() {
        const s = ctx.getActiveSlide();
        return {
          deckJson: JSON.stringify(ctx.getDeck()),
          activeSlideId: s ? s.id : "",
          activeTargetId: ctx.getActiveTargetId(),
        };
      }

      function pushUndoSnapshot() {
        undoStack.push(captureSnapshot());
        if (undoStack.length > MAX_UNDO) {
          undoStack.shift();
        }
        redoStack.length = 0;
        updateUndoButtons();
      }

      function restoreSnapshot(snap) {
        if (!snap || !snap.deckJson) return;
        const parsed = JSON.parse(snap.deckJson);
        const deck = ctx.getDeck();
        deck.id = parsed.id;
        deck.title = parsed.title;
        deck.theme = parsed.theme;
        deck.language = parsed.language;
        deck.slides = parsed.slides;
        markDirty(true);
        if (snap.activeSlideId && deck.slides.some((s) => s.id === snap.activeSlideId)) {
          ctx.selectSlide(snap.activeSlideId);
        }
        ctx.setActiveTarget(snap.activeTargetId || null);
        ctx.rebuildAndKeepFocus();
        syncLiveDeck(true);
        updateUndoButtons();
      }

      function performUndo() {
        if (undoStack.length === 0) return;
        redoStack.push(captureSnapshot());
        restoreSnapshot(undoStack.pop());
        setStatus("Undo applied");
      }

      function performRedo() {
        if (redoStack.length === 0) return;
        undoStack.push(captureSnapshot());
        restoreSnapshot(redoStack.pop());
        setStatus("Redo applied");
      }

      function setStatus(msg) {
        if (studioStatusEl) {
          studioStatusEl.textContent = msg;
        }
      }

      function scheduleAutoSave(delayMs = 1600) {
        if (autoSaveTimer !== null) {
          clearTimeout(autoSaveTimer);
        }
        autoSaveTimer = setTimeout(() => {
          autoSaveTimer = null;
          if (isDirty && ctx.isConnected() && !isSavingToDisk) {
            saveDeckToDisk("", { silent: true });
          }
        }, delayMs);
      }

      function markDirty(flag) {
        isDirty = flag;
        if (!isDirty && autoSaveTimer !== null) {
          clearTimeout(autoSaveTimer);
          autoSaveTimer = null;
        }
        if (saveDeckBtnEl) {
          saveDeckBtnEl.classList.toggle("is-dirty", isDirty);
          const lbl = document.getElementById("save-deck-label");
          if (lbl) {
            lbl.textContent = isDirty ? "Save Deck •" : "Save Deck";
          } else {
            saveDeckBtnEl.textContent = isDirty ? "Save Deck *" : "Save Deck";
          }
        }
        try {
          const tok = ctx.getSessionToken ? ctx.getSessionToken() : "";
          if (tok) {
            const key = `cf_draft_${tok}`;
            if (isDirty) {
              const s = ctx.getActiveSlide();
              sessionStorage.setItem(
                key,
                JSON.stringify({ deck: ctx.getDeck(), activeSlideId: s ? s.id : "" })
              );
            } else {
              sessionStorage.removeItem(key);
            }
          }
        } catch (_) {}
        if (isDirty && ctx.isConnected()) {
          scheduleAutoSave(1600);
        }
      }

      function setRibbonTab(tabName) {
        if (activeRibbonTab === tabName && ribbonTrayEl && !ribbonTrayEl.classList.contains("is-hidden")) {
          // Clicking active tab collapses tray cleanly for max stage space
          ribbonTrayEl.classList.add("is-hidden");
          document.querySelectorAll("[data-ribbon-tab]").forEach((b) => b.classList.remove("is-active"));
          return;
        }
        activeRibbonTab = tabName;
        if (ribbonTrayEl) {
          ribbonTrayEl.classList.remove("is-hidden");
        }
        document.querySelectorAll("[data-ribbon-tab]").forEach((b) => {
          b.classList.toggle("is-active", b.getAttribute("data-ribbon-tab") === tabName);
        });
        document.querySelectorAll("[data-ribbon-panel]").forEach((p) => {
          p.classList.toggle("is-hidden", p.getAttribute("data-ribbon-panel") !== tabName);
        });
      }

      async function syncLiveDeck(silent = true) {
        if (!ctx.isConnected()) {
          return false;
        }
        const slide = ctx.getActiveSlide();
        const slideParam = slide ? `?slide=${encodeURIComponent(slide.id)}` : "";
        try {
          const resp = await fetch(`/api/sync-deck${slideParam}`, {
            method: "POST",
            headers: { "X-Cueframe-Token": ctx.getSessionToken() },
            body: JSON.stringify(ctx.getDeck()),
          });
          const data = await resp.json();
          if (resp.ok && data.ok) {
            if (ctx.onReadinessUpdated) {
              ctx.onReadinessUpdated(data.readiness_score, data.diagnostics_count, data.diagnostics);
            }
            if (!silent) {
              setStatus(
                `Voice engine synced (${data.targets_count || 0} cues active on this slide)`
              );
            }
            return true;
          }
          if (data && data.error) {
            setStatus(`Sync warning: ${data.error}`);
          }
        } catch (_) {}
        return false;
      }

      function scheduleLiveSync(delayMs = 180) {
        if (liveSyncTimer !== null) {
          clearTimeout(liveSyncTimer);
        }
        liveSyncTimer = setTimeout(() => {
          liveSyncTimer = null;
          syncLiveDeck(true);
        }, delayMs);
      }

      function setTool(tool) {
        currentTool = tool;
        if (tool === "select" && ctx.clearDrafts) {
          ctx.clearDrafts();
        }
        document.querySelectorAll("[data-tool]").forEach((btn) => {
          btn.classList.toggle("is-active", btn.getAttribute("data-tool") === currentTool);
        });
        document.getElementById("slide-frame").setAttribute("data-edit-tool", currentTool);

        const guideCopy = {
          "draw-box": "Spotlight Zoom: drag a rectangle on the slide",
          "multi-focus": "Multi-Focus: drag 2–3 boxes on the slide (0/3)",
          "reveal-curtain": "Reveal Curtain: drag over the area to hide until spoken",
          "term-highlight": "Equation Term: drag over the term to isolate & annotate",
          "table-highlight": "Table Row/Col: drag over the row, column, or winning cell",
          "node-pulse": "Node Pulse: drag around the architecture block to illuminate",
          "flow-path": "Flow Connector: click 2–4 points on the slide (0/4)",
          "pick-accent": "Eyedropper: click anywhere on the slide to sample Accent Color",
          "pick-mask": "Eyedropper: click the slide background to match Curtain Color",
        };

        const pickAccBtn = document.getElementById("btn-pick-accent");
        const pickMaskBtn = document.getElementById("btn-pick-mask");
        if (pickAccBtn) pickAccBtn.classList.toggle("is-active", tool === "pick-accent");
        if (pickMaskBtn) pickMaskBtn.classList.toggle("is-active", tool === "pick-mask");

        if (tool !== "select" && guideCopy[tool]) {
          if (toolGuideBarEl && toolGuideTextEl) {
            toolGuideTextEl.textContent = guideCopy[tool];
            const needsFinish = tool === "flow-path" || tool === "multi-focus";
            if (finishFlowBtnEl) {
              finishFlowBtnEl.classList.toggle("is-hidden", !needsFinish);
              finishFlowBtnEl.disabled = true;
              finishFlowBtnEl.textContent =
                tool === "multi-focus" ? "Finish Multi-Focus" : "Finish Line";
            }
            toolGuideBarEl.classList.remove("is-hidden");
          }
          setStatus(guideCopy[tool]);
        } else {
          if (toolGuideBarEl) {
            toolGuideBarEl.classList.add("is-hidden");
          }
          setStatus("Voice triggers stay synced live · click Save Deck to persist");
        }
      }

      function makeUniqueId(prefix, existingSet) {
        let n = 1;
        while (existingSet.has(`${prefix}-${n}`)) {
          n += 1;
        }
        return `${prefix}-${n}`;
      }

      function collectSlideTargetIds(slide) {
        const s = new Set();
        (slide.elements || []).forEach((el) => {
          (el.targets || []).forEach((t) => s.add(t.id));
        });
        return s;
      }

      function clearPendingDetections() {
        pendingDetections = null;
        if (detectReviewBoxEl) {
          detectReviewBoxEl.classList.add("is-hidden");
        }
        if (detectReviewListEl) {
          detectReviewListEl.textContent = "";
        }
        if (ctx.setProposedRegions) {
          ctx.setProposedRegions([]);
        }
      }

      function renderPendingDetections() {
        if (!pendingDetections || !detectReviewBoxEl || !detectReviewListEl) {
          return;
        }
        const selectedRegions = pendingDetections.regions.filter(
          (_, idx) => pendingDetections.checked[idx]
        );
        detectReviewTitleEl.textContent = `Found ${pendingDetections.regions.length} region(s) — confirm to add`;
        detectReviewListEl.textContent = "";
        pendingDetections.regions.forEach((r, idx) => {
          const row = document.createElement("label");
          row.className = "detect-review-item";
          const cb = document.createElement("input");
          cb.type = "checkbox";
          cb.checked = pendingDetections.checked[idx];
          cb.addEventListener("change", () => {
            pendingDetections.checked[idx] = cb.checked;
            renderPendingDetections();
          });
          const text = document.createElement("span");
          text.className = "detect-review-name";
          text.textContent = r.label || `Region ${idx + 1}`;
          const kind = document.createElement("span");
          kind.className = "pill-badge mono";
          kind.textContent = r.kind || "box";
          row.appendChild(cb);
          row.appendChild(text);
          row.appendChild(kind);
          detectReviewListEl.appendChild(row);
        });
        detectApplyBtnEl.textContent = `Apply Selected (${selectedRegions.length})`;
        detectApplyBtnEl.disabled = selectedRegions.length === 0;
        detectReviewBoxEl.classList.remove("is-hidden");
        if (ctx.setProposedRegions) {
          ctx.setProposedRegions(selectedRegions);
        }
      }

      function syncInspector() {
        const slide = ctx.getActiveSlide();
        if (!slide) {
          return;
        }
        if (pendingDetections && pendingDetections.slideId !== slide.id) {
          clearPendingDetections();
        }
        updateImportProvenanceBadge();
        // Show non-destructive multi-chart activation controls (persisted in .cfm, never overwritten!)
        const pdfElForChart = getSlidePdfElement(slide);
        const { offers: slideChartOffers, active: slideActiveCharts } =
          ensureSlideChartArrays(pdfElForChart);
        const selChartIdx = getSelectedChartIndex(slide);
        const chartOffer = getSlideChartOffer(slide, selChartIdx);
        const activeInlineChart = getActiveInlineChartForSlide(slide, selChartIdx);
        const hasInlineChart = Boolean(activeInlineChart);
        const offerDismissed = Boolean(
          chartOffer ? chartOffer.dismissed : pdfElForChart && pdfElForChart.chart_offer_dismissed
        );

        if (chartPickerRowEl && chartPickerEl) {
          if (slideChartOffers.length > 1) {
            chartPickerRowEl.classList.remove("is-hidden");
            if (chartPickerLabelEl) {
              chartPickerLabelEl.textContent = `SLIDE CHARTS (${slideChartOffers.length})`;
            }
            chartPickerEl.textContent = "";
            slideChartOffers.forEach((off, idx) => {
              const cid = off.chart_id || `chart-${idx + 1}`;
              const isAct = slideActiveCharts.some((c) => c && c.chart_id === cid);
              const kindLbl =
                off.inline_chart && off.inline_chart.chart_kind === "line" ? "Line" : "Bar";
              const opt = document.createElement("option");
              opt.value = String(idx);
              opt.textContent = `${idx + 1}. ${off.title || `Chart ${idx + 1}`} (${kindLbl}) · ${
                isAct ? "Animated" : "Static"
              }`;
              chartPickerEl.appendChild(opt);
            });
            chartPickerEl.value = String(selChartIdx);
          } else {
            chartPickerRowEl.classList.add("is-hidden");
          }
        }

        if (chartOfferBoxEl) {
          if (chartOffer && !hasInlineChart && !offerDismissed) {
            const kindLbl =
              chartOffer.inline_chart && chartOffer.inline_chart.chart_kind === "line"
                ? "Line"
                : "Bar";
            const idxPrefix =
              slideChartOffers.length > 1 ? ` (${selChartIdx + 1}/${slideChartOffers.length})` : "";
            chartOfferTitleEl.textContent = `Chart Detected${idxPrefix}: ${
              chartOffer.title || "Embedded Chart"
            }`;
            chartOfferDescEl.textContent =
              `${kindLbl} chart · ${chartOffer.points_count || 0} points extracted with PowerPoint colors & layout · ${
                chartOffer.regimes_count || 2
              } voice cues ready. (Supported: Bar & Line; other types stay static.)`;
            chartOfferBoxEl.classList.remove("is-hidden");
          } else {
            chartOfferBoxEl.classList.add("is-hidden");
          }
        }
        if (chartReopenBarEl) {
          chartReopenBarEl.classList.toggle(
            "is-hidden",
            !(chartOffer && !hasInlineChart && offerDismissed)
          );
        }
        if (inlineChartBarEl) {
          inlineChartBarEl.classList.toggle("is-hidden", !hasInlineChart);
          const baseText =
            hasInlineChart && activeInlineChart.start_empty === false
              ? "Base: Full Chart"
              : "Base: Empty Axes";
          if (chartBaseToggleBtnEl) chartBaseToggleBtnEl.textContent = baseText;
          if (chartBaseRibbonTitleEl) chartBaseRibbonTitleEl.textContent = baseText;
        }
        if (chartAnimateRibbonBtnEl) {
          const canAnimate = Boolean(hasInlineChart || chartOffer);
          chartAnimateRibbonBtnEl.disabled = !canAnimate;
          chartAnimateRibbonBtnEl.classList.toggle("is-active", hasInlineChart);
          if (chartAnimateRibbonTitleEl) {
            chartAnimateRibbonTitleEl.textContent = hasInlineChart
              ? "Chart Animated"
              : canAnimate
                ? "Animate Chart"
                : "No Chart on Slide";
          }
          if (chartAnimateRibbonSubEl) {
            chartAnimateRibbonSubEl.textContent = hasInlineChart
              ? "Click to make static"
              : canAnimate
                ? "Enable in-place bars"
                : "Supported: Bar & Line";
          }
        }
        if (edSlideTitleEl) {
          edSlideTitleEl.value = slide.title || "";
        }
        const hasPdf = (slide.elements || []).some(
          (e) => e.type === "pdf_hotspot" || e.type === "diagram_hotspot"
        );
        if (!hasPdf && toolGuideBarEl) toolGuideBarEl.classList.add("is-hidden");
        if (detectPdfBtnEl) detectPdfBtnEl.classList.toggle("is-hidden", !hasPdf);
        if (addTargetBtnEl) addTargetBtnEl.classList.toggle("is-hidden", hasPdf);
        if (layoutToggleBtnEl) {
          layoutToggleBtnEl.classList.toggle("is-hidden", hasPdf);
          const lbl = layoutToggleBtnEl.querySelector(".rb-title");
          if (lbl) lbl.textContent = slide.layout === "split-2" ? "Split View" : "Full View";
        }
        if (edLinkedGroupEl) {
          edLinkedGroupEl.classList.toggle("is-hidden", (slide.elements || []).length < 2);
        }

        const activeId = ctx.getActiveTargetId();
        const flat = ctx.getSlideTargetsFlat(slide);
        const entry = flat.find((e) => e.target.id === activeId);

        if (!entry) {
          edTargetFieldsEl.classList.add("is-hidden");
          return;
        }
        edTargetFieldsEl.classList.remove("is-hidden");

        const t = entry.target;
        const el = entry.element;
        const tr = t.transition || { action: "spotlight" };

        // Populate EFFECT dropdown strictly with clear human-readable labels for this element
        const allowedEffects =
          el.type === "code"
            ? [
                { v: "spotlight", l: "Highlight & Zoom Code" },
                { v: "next_slide", l: "Next Slide" },
              ]
            : el.type === "chart"
              ? [
                  { v: "trace_segment", l: "Draw Curve Flow" },
                  { v: "callout_delta", l: "Bottleneck & Loss Gap" },
                  { v: "isolate_series", l: "Compare & Show Gain" },
                  { v: "next_slide", l: "Next Slide" },
                ]
              : el.inline_chart
                ? [
                    { v: "callout_delta", l: "Highlight on Full Chart (keep all bars)" },
                    { v: "trace_segment", l: "Progressive Build (hide later bars)" },
                    { v: "threshold_line", l: "Threshold / Reference Line" },
                    { v: "delta_bracket", l: "Speedup / Delta Bracket (× / %)" },
                    { v: "isolate_series", l: "Rise All Bars (full wave)" },
                    { v: "zoom", l: "Spotlight Zoom" },
                    { v: "multi_focus", l: "Multi-Focus Compare" },
                    { v: "reveal_curtain", l: "Reveal Curtain (Zero Spoiler)" },
                    { v: "term_highlight", l: "Equation / Table Highlight" },
                    { v: "node_pulse", l: "Node Perimeter Pulse" },
                    { v: "flow_path", l: "Flow Connector" },
                    { v: "next_slide", l: "Next Slide" },
                  ]
                : [
                    { v: "zoom", l: "Spotlight Zoom" },
                    { v: "multi_focus", l: "Multi-Focus Compare" },
                    { v: "reveal_curtain", l: "Reveal Curtain (Zero Spoiler)" },
                    { v: "term_highlight", l: "Equation / Table Highlight" },
                    { v: "node_pulse", l: "Node Perimeter Pulse" },
                    { v: "flow_path", l: "Flow Connector" },
                    { v: "next_slide", l: "Next Slide" },
                  ];
        edActionEl.textContent = "";
        allowedEffects.forEach((optSpec) => {
          const opt = document.createElement("option");
          opt.value = optSpec.v;
          opt.textContent = optSpec.l;
          edActionEl.appendChild(opt);
        });

        edLabelEl.value = t.label || "";
        edActionEl.value = allowedEffects.some((o) => o.v === tr.action)
          ? tr.action
          : allowedEffects[0].v;
        edZoomEl.value = String(tr.zoom || (el.type === "pdf_hotspot" ? 1.65 : 1.15));
        if (edDurationEl) edDurationEl.value = String(tr.duration_ms || 760);
        if (edDimEl) edDimEl.value = String(tr.dim_opacity !== undefined ? tr.dim_opacity : 0.36);
        if (edFeatherEl) edFeatherEl.value = String(tr.feather !== undefined ? tr.feather : 22);
        edTriggersEl.value = (t.triggers || []).join(", ");

        const isCode = el.type === "code";
        const isNativeChart = el.type === "chart";
        const isInlineChartCue =
          Boolean(el.inline_chart) &&
          (tr.action === "trace_segment" ||
            tr.action === "callout_delta" ||
            tr.action === "isolate_series" ||
            tr.action === "threshold_line" ||
            tr.action === "delta_bracket");
        const usesSpotlight =
          tr.action === "zoom" || tr.action === "multi_focus" || tr.action === "term_highlight";
        const usesAccent =
          tr.action === "term_highlight" ||
          tr.action === "node_pulse" ||
          tr.action === "flow_path" ||
          tr.action === "threshold_line" ||
          tr.action === "delta_bracket";
        const usesMask = tr.action === "reveal_curtain";
        const isThreshold = tr.action === "threshold_line";
        const usesCaption =
          tr.action === "term_highlight" ||
          tr.action === "flow_path" ||
          tr.action === "delta_bracket";

        if (edDimFieldEl) edDimFieldEl.classList.toggle("is-hidden", !usesSpotlight);
        if (edFeatherFieldEl) edFeatherFieldEl.classList.toggle("is-hidden", !usesSpotlight);
        if (edAccentGroupEl) {
          edAccentGroupEl.classList.toggle("is-hidden", !usesAccent);
          const curAcc = (tr.accent_color || "#EAB308").toUpperCase();
          document.querySelectorAll("[data-accent]").forEach((s) => {
            s.classList.toggle("is-selected", s.getAttribute("data-accent").toUpperCase() === curAcc);
          });
          const accRect = document.getElementById("ed-accent-preview-rect");
          const accHex = document.getElementById("ed-accent-hex");
          if (accRect) accRect.setAttribute("fill", curAcc);
          if (accHex) accHex.textContent = curAcc;
        }
        if (edMaskGroupEl) {
          edMaskGroupEl.classList.toggle("is-hidden", !usesMask);
          const curM = (tr.mask_color || "#FFFDF8").toUpperCase();
          document.querySelectorAll("[data-mask]").forEach((s) => {
            s.classList.toggle("is-selected", s.getAttribute("data-mask").toUpperCase() === curM);
          });
          const maskRect = document.getElementById("ed-mask-preview-rect");
          const maskHex = document.getElementById("ed-mask-hex");
          if (maskRect) maskRect.setAttribute("fill", curM);
          if (maskHex) maskHex.textContent = curM;
        }
        if (edThresholdGroupEl) {
          edThresholdGroupEl.classList.toggle("is-hidden", !isThreshold);
          if (edThresholdYEl) {
            edThresholdYEl.value =
              tr.threshold_y !== undefined
                ? String(tr.threshold_y)
                : el.inline_chart
                  ? String(Math.round((Number(el.inline_chart.y_max) || 100) * 0.5))
                  : "50";
          }
          if (edCaptionInlineEl) edCaptionInlineEl.value = tr.caption || "";
        }
        if (edCaptionGroupEl) {
          edCaptionGroupEl.classList.toggle("is-hidden", !usesCaption);
          if (edCaptionEl) edCaptionEl.value = tr.caption || "";
        }

        edLinesGroupEl.classList.toggle("is-hidden", !isCode);
        edChartGroupEl.classList.toggle("is-hidden", !isNativeChart);
        if (edBarChipsGroupEl && edBarChipsEl) {
          edBarChipsGroupEl.classList.toggle(
            "is-hidden",
            !isInlineChartCue || tr.action === "isolate_series" || tr.action === "threshold_line"
          );
          if (
            isInlineChartCue &&
            tr.action !== "isolate_series" &&
            tr.action !== "threshold_line"
          ) {
            const cats = (el.inline_chart.categories || []).map(String);
            const selected = new Set();
            if (Array.isArray(tr.selected_bars) && tr.selected_bars.length > 0) {
              tr.selected_bars.forEach((c) => selected.add(String(c)));
            } else if (Array.isArray(tr.x_range) && tr.x_range.length === 2) {
              let i0 = cats.indexOf(String(tr.x_range[0]));
              let i1 = cats.indexOf(String(tr.x_range[1]));
              if (i0 < 0) i0 = 0;
              if (i1 < 0) i1 = cats.length - 1;
              if (i1 < i0) {
                const tmp = i0;
                i0 = i1;
                i1 = tmp;
              }
              for (let k = i0; k <= i1; k += 1) selected.add(cats[k]);
            }
            edBarChipsEl.textContent = "";
            cats.forEach((cat) => {
              const chip = document.createElement("button");
              chip.type = "button";
              const isOn = selected.has(cat);
              chip.className = isOn ? "bar-chip is-selected" : "bar-chip";
              chip.textContent = cat;
              chip.addEventListener("click", () => {
                if (selected.has(cat)) {
                  if (selected.size > 1) selected.delete(cat);
                } else {
                  selected.add(cat);
                }
                const ordered = cats.filter((c) => selected.has(c));
                t.transition.selected_bars = ordered;
                if (ordered.length > 0) {
                  t.transition.x_range = [ordered[0], ordered[ordered.length - 1]];
                  t.transition.callout_x = ordered[ordered.length - 1];
                }
                markDirty(true);
                scheduleLiveSync(160);
                syncInspector();
                ctx.replayTargetAnimation(t.id);
              });
              edBarChipsEl.appendChild(chip);
            });
          }
        }

        if (isCode) {
          edLineStartEl.value = String(tr.lines ? tr.lines[0] : 1);
          edLineEndEl.value = String(tr.lines ? tr.lines[1] : 3);
        }
        if (isNativeChart) {
          edSeriesEl.value = tr.series || "";
          edX0El.value = tr.x_range ? tr.x_range[0] : "";
          edX1El.value = tr.x_range ? tr.x_range[1] : "";
          edCalloutXEl.value = tr.callout_x || "";
        }

        // Populate Linked Cross-Highlight dropdown with targets from OTHER elements on this slide
        edLinkedEl.textContent = "";
        const noneOpt = document.createElement("option");
        noneOpt.value = "";
        noneOpt.textContent = "None";
        edLinkedEl.appendChild(noneOpt);

        flat.forEach((other) => {
          if (other.target.id !== t.id) {
            const opt = document.createElement("option");
            opt.value = other.target.id;
            opt.textContent = `${other.target.label} (${other.element.type})`;
            edLinkedEl.appendChild(opt);
          }
        });
        const curLink =
          Array.isArray(tr.linked_targets) && tr.linked_targets.length > 0
            ? tr.linked_targets[0]
            : "";
        edLinkedEl.value = curLink;
      }

      function applyInspectorEdits(rebuildDom = true) {
        const slide = ctx.getActiveSlide();
        const activeId = ctx.getActiveTargetId();
        const entry = ctx.getSlideTargetsFlat(slide).find((e) => e.target.id === activeId);
        if (!entry) {
          return;
        }
        if (rebuildDom) {
          pushUndoSnapshot();
        }
        const t = entry.target;
        const el = entry.element;
        const prevLabel = t.label;
        t.label = edLabelEl.value.trim() || t.label;
        t.transition.action = edActionEl.value;
        const z = parseFloat(edZoomEl.value);
        if (Number.isFinite(z) && z >= 1.0 && z <= 3.0) {
          t.transition.zoom = Number(z.toFixed(2));
        }
        if (edDurationEl) {
          const d = parseInt(edDurationEl.value, 10);
          if (Number.isFinite(d) && d >= 180 && d <= 2500) {
            t.transition.duration_ms = d;
          }
        }
        if (edDimEl && !edDimFieldEl.classList.contains("is-hidden")) {
          const dm = parseFloat(edDimEl.value);
          if (Number.isFinite(dm) && dm >= 0 && dm <= 0.8) {
            t.transition.dim_opacity = Number(dm.toFixed(2));
          }
        }
        if (edFeatherEl && !edFeatherFieldEl.classList.contains("is-hidden")) {
          const ft = parseInt(edFeatherEl.value, 10);
          if (Number.isFinite(ft) && ft >= 0 && ft <= 40) {
            t.transition.feather = ft;
          }
        }
        if (t.transition.action === "threshold_line") {
          if (edThresholdYEl) {
            const tv = parseFloat(edThresholdYEl.value);
            if (Number.isFinite(tv)) t.transition.threshold_y = tv;
          }
          if (edCaptionInlineEl) {
            const c = edCaptionInlineEl.value.trim();
            if (c) t.transition.caption = c;
            else delete t.transition.caption;
          }
        } else if (edCaptionEl && !edCaptionGroupEl.classList.contains("is-hidden")) {
          const c = edCaptionEl.value.trim();
          if (c) t.transition.caption = c;
          else delete t.transition.caption;
        }

        const trigs = edTriggersEl.value
          .split(",")
          .map((s) => s.trim())
          .filter((s) => s.length > 0);
        if (trigs.length > 0) {
          t.triggers = trigs;
        }

        // Convenience: if user renamed a freshly drawn "Box N" and hasn't edited triggers yet,
        // keep triggers synced to the new meaningful name automatically.
        if (
          t.label !== prevLabel &&
          t.triggers.length === 1 &&
          /^box\s+\d+$/i.test(t.triggers[0])
        ) {
          t.triggers = [t.label];
          edTriggersEl.value = t.label;
        }

        if (el.type === "code") {
          const l0 = Math.max(1, parseInt(edLineStartEl.value, 10) || 1);
          const l1 = Math.max(l0, parseInt(edLineEndEl.value, 10) || l0);
          t.transition.lines = [l0, l1];
        }
        if (el.type === "chart") {
          if (edSeriesEl.value.trim()) {
            t.transition.series = edSeriesEl.value.trim();
          } else {
            delete t.transition.series;
          }
          if (edX0El.value.trim() && edX1El.value.trim()) {
            t.transition.x_range = [edX0El.value.trim(), edX1El.value.trim()];
          } else {
            delete t.transition.x_range;
          }
          if (edCalloutXEl.value.trim()) {
            t.transition.callout_x = edCalloutXEl.value.trim();
          } else {
            delete t.transition.callout_x;
          }
        }

        if (edLinkedEl.value) {
          t.transition.linked_targets = [edLinkedEl.value];
        } else {
          delete t.transition.linked_targets;
        }

        markDirty(true);
        scheduleLiveSync(160);
        if (rebuildDom) {
          ctx.rebuildAndKeepFocus();
        }
      }

      async function uploadFile(file) {
        if (!ctx.isConnected()) {
          setStatus("Connect to CLI (--live or --interactive) to import files");
          return;
        }
        setStatus(`Importing ${file.name}...`);
        const isPptx = /\.pptx$/i.test(file.name);
        setImportOverlay(
          true,
          `Importing ${file.name}`,
          isPptx
            ? "Rendering native slides & analyzing embedded charts locally…"
            : "Preparing slides & saving portable .cfm project…"
        );
        try {
          const buf = await file.arrayBuffer();
          const resp = await fetch(`/api/import?filename=${encodeURIComponent(file.name)}`, {
            method: "POST",
            headers: {
              "X-Cueframe-Token": ctx.getSessionToken(),
              "X-Cueframe-Filename": file.name,
            },
            body: buf,
          });
          const data = await resp.json();
          if (!resp.ok || !data.ok) {
            setStatus(`Import error: ${data.error || resp.status}`);
            return;
          }

          const deck = ctx.getDeck();
          if ((data.kind === "pdf" || data.kind === "pptx") && Array.isArray(data.slides)) {
            // Opening a full PowerPoint or PDF presentation loads your original slides directly
            // from Slide 1..N (non-destructive adaptation) rather than burying them behind demo slides.
            if (data.replace_deck) {
              deck.slides = data.slides;
              if (data.deck_title) {
                deck.title = data.deck_title.replace(/_/g, " ");
                deck.id = data.deck_title
                  .toLowerCase()
                  .replace(/[^a-z0-9_-]+/g, "-")
                  .slice(0, 40) || "presentation";
              }
            } else {
              const existingSlideIds = new Set(deck.slides.map((s) => s.id));
              data.slides.forEach((s) => {
                if (existingSlideIds.has(s.id)) {
                  s.id = makeUniqueId(s.id.slice(0, 32), existingSlideIds);
                }
                existingSlideIds.add(s.id);
                deck.slides.push(s);
              });
            }
            // Persist ALL embedded OOXML charts (including multiple charts on the same slide!)
            // directly onto each slide's pdf_hotspot element so none overwrite each other.
            if (data.renderer) {
              deck.import_renderer = data.renderer;
              deck.import_is_fallback = Boolean(data.is_fallback) || /native-cpp/i.test(data.renderer);
            } else if (data.kind === "pdf") {
              deck.import_renderer = "PDF (Direct)";
              deck.import_is_fallback = false;
            }
            const chartSlideNums = [];
            const perSlideChartCounter = new Map();
            if (Array.isArray(data.detected_charts)) {
              data.detected_charts.forEach((ch) => {
                const idx = Math.max(0, (Number(ch.slide_number) || 1) - 1);
                if (idx < deck.slides.length && ch.inline_chart) {
                  const targetSlide = deck.slides[idx];
                  const pdfEl = getSlidePdfElement(targetSlide);
                  if (pdfEl) {
                    const countOnSlide = (perSlideChartCounter.get(idx) || 0) + 1;
                    perSlideChartCounter.set(idx, countOnSlide);
                    const cid = `chart-${countOnSlide}`;
                    const { offers } = ensureSlideChartArrays(pdfEl);
                    const icObj = JSON.parse(JSON.stringify(ch.inline_chart));
                    icObj.chart_id = cid;
                    const targetsArr = (ch.inline_targets || []).map((t) => {
                      const copy = JSON.parse(JSON.stringify(t));
                      if (!copy.transition) copy.transition = {};
                      copy.transition.chart_id = cid;
                      return copy;
                    });
                    offers.push({
                      chart_id: cid,
                      title: ch.title || `Embedded Chart ${countOnSlide}`,
                      chart_kind: icObj.chart_kind || "bar_col",
                      series_count: ch.series_count || 1,
                      points_count: ch.points_count || 0,
                      regimes_count: ch.regimes_count || 2,
                      inline_chart: icObj,
                      inline_targets: targetsArr,
                      dismissed: false,
                    });
                    syncLegacySingleChartFields(pdfEl);
                    pdfEl.chart_offer_dismissed = false;
                  }
                  if (!chartSlideNums.includes(idx + 1)) {
                    chartSlideNums.push(idx + 1);
                  }
                }
              });
            }
            const firstNew = data.slides[0];
            markDirty(true);
            if (firstNew) {
              ctx.selectSlide(firstNew.id);
            }
            if (ctx.closeProjectHub) {
              ctx.closeProjectHub();
            }
            updateImportProvenanceBadge();
            // Always create a DISTINCT portable .cfm project on import so an existing project
            // with the same filename is NEVER overwritten silently!
            const rawBase = (data.deck_title || file.name.replace(/\.[^.]+$/, "") || "presentation")
              .replace(/[^a-zA-Z0-9_-]+/g, "_")
              .replace(/^_+|_+$/g, "")
              .slice(0, 64);
            const autoCfmName = rawBase || "presentation";
            const savedResult = await saveDeckToDisk(autoCfmName, { unique: true });
            const savedFilename =
              (savedResult && savedResult.saved_file) || `${autoCfmName}.cfm`;
            const via = data.renderer ? ` via ${data.renderer}` : "";
            const fallbackWarn = deck.import_is_fallback
              ? " [Structured fallback — export PDF for exact layout]"
              : "";
            const totalCharts = Array.isArray(data.detected_charts)
              ? data.detected_charts.length
              : 0;
            const chartNote =
              totalCharts > 0
                ? ` · ${totalCharts} dynamic chart(s) on slide ${chartSlideNums.join(", ")}`
                : "";
            setStatus(
              `Saved ${savedFilename} (${data.slides.length} slides${via}${chartNote})${fallbackWarn}`
            );
            return;
          }

          if ((data.kind === "csv" || data.kind === "code") && data.element) {
            const slide = ctx.getActiveSlide();
            const existingTids = collectSlideTargetIds(slide);
            (data.element.targets || []).forEach((t) => {
              if (existingTids.has(t.id)) {
                t.id = makeUniqueId(t.id.slice(0, 32), existingTids);
              }
              existingTids.add(t.id);
            });
            // Replace same-type element or pair side-by-side in split-2
            if (slide.elements.length < 2) {
              slide.elements.push(data.element);
              if (slide.elements.length === 2) {
                slide.layout = "split-2";
              }
            } else {
              const replaceIdx = slide.elements.findIndex((e) => e.type === data.element.type);
              if (replaceIdx >= 0) {
                slide.elements[replaceIdx] = data.element;
              } else {
                slide.elements[1] = data.element;
              }
            }
            markDirty(true);
            ctx.rebuildAndKeepFocus();
            setStatus(`Added ${data.kind.toUpperCase()} element from ${file.name} — click SAVE DECK`);
          }
        } catch (err) {
          setStatus(`Import failed: ${String(err)}`);
        } finally {
          setImportOverlay(false);
        }
      }

      async function detectRegionsOnActivePdf() {
        if (!ctx.isConnected()) {
          setStatus("Launch Cueframe to run Vision Auto-Detect");
          return;
        }
        const slide = ctx.getActiveSlide();
        const pdfEl = (slide.elements || []).find(
          (e) => (e.type === "pdf_hotspot" || e.type === "diagram_hotspot") && e.asset_path
        );
        if (!pdfEl) {
          setStatus("No PDF element on this slide");
          return;
        }
        setStatus("Analyzing slide regions with Apple Vision…");
        try {
          const page = Math.max(1, Number(pdfEl.page) || 1);
          const resp = await fetch(
            `/api/detect-pdf?asset=${encodeURIComponent(pdfEl.asset_path)}&page=${page}`,
            {
              method: "POST",
              headers: { "X-Cueframe-Token": ctx.getSessionToken() },
              body: "",
            }
          );
          const data = await resp.json();
          if (!resp.ok || !data.ok) {
            setStatus(`Vision error: ${data.error || resp.status}`);
            return;
          }
          const regions = data.regions || [];
          if (regions.length === 0) {
            clearPendingDetections();
            setStatus("No distinct boxes found — use '+ Zoom Box' to draw regions manually");
            return;
          }
          // Preview detected boxes on stage and wait for explicit user confirmation!
          pendingDetections = {
            slideId: slide.id,
            elId: pdfEl.id,
            regions,
            checked: regions.map(() => true),
          };
          renderPendingDetections();
          setStatus(
            `Found ${regions.length} region(s) — review on slide and click Apply Selected`
          );
        } catch (err) {
          setStatus(`Auto-Detect failed: ${String(err)}`);
        }
      }

      function applyPendingDetections() {
        if (!pendingDetections) {
          return;
        }
        const slide = ctx.getActiveSlide();
        if (!slide || slide.id !== pendingDetections.slideId) {
          clearPendingDetections();
          return;
        }
        const pdfEl = (slide.elements || []).find((e) => e.id === pendingDetections.elId);
        if (!pdfEl) {
          clearPendingDetections();
          return;
        }
        const chosen = pendingDetections.regions.filter(
          (_, idx) => pendingDetections.checked[idx]
        );
        if (chosen.length === 0) {
          clearPendingDetections();
          return;
        }
        if (!Array.isArray(pdfEl.targets)) {
          pdfEl.targets = [];
        }
        const existing = collectSlideTargetIds(slide);
        let firstNewId = null;
        chosen.forEach((r, idx) => {
          const tid = makeUniqueId(`vision-${r.kind || "box"}`, existing);
          existing.add(tid);
          if (!firstNewId) {
            firstNewId = tid;
          }
          pdfEl.targets.push({
            id: tid,
            label: r.label || `Region ${idx + 1}`,
            triggers: r.triggers && r.triggers.length > 0 ? r.triggers : [`region ${idx + 1}`],
            transition: {
              action: "zoom",
              region: { x: r.x, y: r.y, w: r.w, h: r.h },
              zoom: 1.6,
              duration_ms: 360,
            },
          });
        });
        clearPendingDetections();
        pushUndoSnapshot();
        markDirty(true);
        ctx.setActiveTarget(firstNewId);
        ctx.rebuildAndKeepFocus();
        syncLiveDeck(true);
        setStatus(`Added ${chosen.length} confirmed region(s) — voice cues active now`);
      }

      async function saveDeckToDisk(saveAsName = "", options = {}) {
        const silent = Boolean(options && options.silent);
        const unique = Boolean(options && options.unique);
        const checkOverwrite = Boolean(options && options.checkOverwrite);
        if (!ctx.isConnected()) {
          if (!silent) {
            setStatus("Offline standalone mode — launch Cueframe app/CLI to save to disk");
          }
          return null;
        }
        if (autoSaveTimer !== null) {
          clearTimeout(autoSaveTimer);
          autoSaveTimer = null;
        }
        if (isSavingToDisk && silent) {
          return null;
        }
        isSavingToDisk = true;
        if (!silent) {
          setStatus("Validating & saving deck...");
        }
        try {
          const slide = ctx.getActiveSlide();
          const qs = [];
          if (slide) qs.push(`slide=${encodeURIComponent(slide.id)}`);
          if (saveAsName) qs.push(`save_as=${encodeURIComponent(saveAsName)}`);
          if (unique) qs.push("unique=1");
          if (checkOverwrite) qs.push("overwrite=0");
          if (silent) qs.push("quiet=1");
          const query = qs.length > 0 ? `?${qs.join("&")}` : "";
          const payload = JSON.stringify(ctx.getDeck(), null, 2);
          const resp = await fetch(`/api/save-deck${query}`, {
            method: "POST",
            headers: { "X-Cueframe-Token": ctx.getSessionToken() },
            body: payload,
          });
          const data = await resp.json();
          if (resp.status === 409 && data && data.code === "exists") {
            isSavingToDisk = false;
            const existing = data.existing_file || `${saveAsName}.cfm`;
            const confirmed = window.confirm(
              `A Cueframe archive named "${existing}" already exists.\nReplace the existing file?`
            );
            if (!confirmed) {
              setStatus(`Save cancelled — "${existing}" was kept intact`);
              return null;
            }
            return await saveDeckToDisk(saveAsName, { silent, unique: false, checkOverwrite: false });
          }
          if (!resp.ok || !data.ok) {
            setStatus(`Validation error: ${data.error || resp.status}`);
            return null;
          }
          markDirty(false);
          if (ctx.onReadinessUpdated) {
            ctx.onReadinessUpdated(data.readiness_score, data.diagnostics_count, data.diagnostics);
          }
          const savedLabel = data.saved_file ? ` (${data.saved_file})` : "";
          setStatus(
            silent
              ? `Auto-saved${savedLabel}`
              : `Saved ✓${savedLabel} · Readiness ${data.readiness_score}% (${data.diagnostics_count} warn)`
          );
          return data;
        } catch (err) {
          if (!silent) {
            setStatus(`Save failed: ${String(err)}`);
          }
          return null;
        } finally {
          isSavingToDisk = false;
        }
      }

      // ---------------------------------------------------------------------------
      // Update Deck (Keep Cues): slide revision matcher & pre-confirm review modal
      // ---------------------------------------------------------------------------
      function normalizeSlideText(str) {
        return String(str || "")
          .toLowerCase()
          .replace(/[^a-z0-9àèéìòùç]+/gi, " ")
          .trim();
      }

      function slideTokenSet(str) {
        const toks = normalizeSlideText(str).split(/\s+/).filter((t) => t.length >= 2);
        return new Set(toks);
      }

      function computeSlideMatchScore(oldSlide, oldIdx, newSlide, newIdx, maxLen) {
        const oldTitle = normalizeSlideText(oldSlide.title);
        const newTitle = normalizeSlideText(newSlide.title);
        const isGeneric = (t) => !t || /^slide\s+\d+$/.test(t) || /^page\s+\d+$/.test(t);
        const oldGeneric = isGeneric(oldTitle);
        const newGeneric = isGeneric(newTitle);

        let titleScore = 0;
        if (!oldGeneric && !newGeneric) {
          if (oldTitle === newTitle) {
            titleScore = 1.0;
          } else {
            const a = slideTokenSet(oldTitle);
            const b = slideTokenSet(newTitle);
            let inter = 0;
            a.forEach((tok) => {
              if (b.has(tok)) inter += 1;
            });
            const union = a.size + b.size - inter;
            titleScore = union > 0 ? inter / union : 0;
          }
        }
        const posDist = Math.abs(oldIdx - newIdx) / Math.max(1, maxLen);
        const posScore = Math.max(0, 1 - posDist);
        if (!oldGeneric && !newGeneric) {
          return titleScore * 0.85 + posScore * 0.15;
        }
        // Generic / untitled slides match only by exact same index
        return oldIdx === newIdx ? 0.55 : 0;
      }

      function countSlideCues(slide) {
        if (!slide || !Array.isArray(slide.elements)) return 0;
        return slide.elements.reduce((acc, el) => acc + ((el.targets || []).length), 0);
      }

      function computeDeckUpdatePlan(oldDeck, importedData) {
        const oldSlides = Array.isArray(oldDeck.slides) ? oldDeck.slides : [];
        const newSlides = Array.isArray(importedData.slides) ? importedData.slides : [];
        const maxLen = Math.max(oldSlides.length, newSlides.length, 1);

        // Attach freshly detected charts to the imported slides first
        const perSlideCounter = new Map();
        if (Array.isArray(importedData.detected_charts)) {
          importedData.detected_charts.forEach((ch) => {
            const idx = Math.max(0, (Number(ch.slide_number) || 1) - 1);
            if (idx < newSlides.length && ch.inline_chart) {
              const pdfEl = getSlidePdfElement(newSlides[idx]);
              if (pdfEl) {
                const countOnSlide = (perSlideCounter.get(idx) || 0) + 1;
                perSlideCounter.set(idx, countOnSlide);
                const cid = `chart-${countOnSlide}`;
                const { offers } = ensureSlideChartArrays(pdfEl);
                const icObj = JSON.parse(JSON.stringify(ch.inline_chart));
                icObj.chart_id = cid;
                const targetsArr = (ch.inline_targets || []).map((t) => {
                  const copy = JSON.parse(JSON.stringify(t));
                  if (!copy.transition) copy.transition = {};
                  copy.transition.chart_id = cid;
                  return copy;
                });
                offers.push({
                  chart_id: cid,
                  title: ch.title || `Embedded Chart ${countOnSlide}`,
                  chart_kind: icObj.chart_kind || "bar_col",
                  series_count: ch.series_count || 1,
                  points_count: ch.points_count || 0,
                  regimes_count: ch.regimes_count || 2,
                  inline_chart: icObj,
                  inline_targets: targetsArr,
                  dismissed: false,
                });
                syncLegacySingleChartFields(pdfEl);
              }
            }
          });
        }

        // Greedy 1-to-1 best matching between oldSlides and newSlides
        const pairs = [];
        for (let ni = 0; ni < newSlides.length; ni += 1) {
          for (let oi = 0; oi < oldSlides.length; oi += 1) {
            const score = computeSlideMatchScore(oldSlides[oi], oi, newSlides[ni], ni, maxLen);
            if (score >= 0.45) {
              pairs.push({ oi, ni, score });
            }
          }
        }
        pairs.sort((a, b) => b.score - a.score);

        const matchedOld = new Set();
        const matchedNew = new Map();
        pairs.forEach((p) => {
          if (!matchedOld.has(p.oi) && !matchedNew.has(p.ni)) {
            matchedOld.add(p.oi);
            matchedNew.set(p.ni, p);
          }
        });

        const rows = [];
        let matchedCount = 0;
        let newCount = 0;
        let preservedCues = 0;
        let reviewCues = 0;

        for (let ni = 0; ni < newSlides.length; ni += 1) {
          const ns = newSlides[ni];
          const match = matchedNew.get(ni);
          if (match) {
            const os = oldSlides[match.oi];
            const cueCount = countSlideCues(os);
            const exactTitle = normalizeSlideText(os.title) === normalizeSlideText(ns.title);
            const samePos = match.oi === ni;
            const needsReview = cueCount > 0 && (!exactTitle || !samePos || match.score < 0.9);
            matchedCount += 1;
            preservedCues += cueCount;
            if (needsReview) reviewCues += cueCount;
            rows.push({
              kind: "matched",
              newIdx: ni,
              oldIdx: match.oi,
              newSlide: ns,
              oldSlide: os,
              cueCount,
              needsReview,
              reason: !samePos
                ? `Moved from slide ${match.oi + 1} -> ${ni + 1}`
                : !exactTitle
                  ? "Title changed — verify box coordinates"
                  : "Exact match",
            });
          } else {
            newCount += 1;
            rows.push({
              kind: "new",
              newIdx: ni,
              oldIdx: -1,
              newSlide: ns,
              oldSlide: null,
              cueCount: 0,
              needsReview: false,
              reason: "New slide in revision",
            });
          }
        }

        const removedSlides = [];
        let orphanedCues = 0;
        for (let oi = 0; oi < oldSlides.length; oi += 1) {
          if (!matchedOld.has(oi)) {
            const os = oldSlides[oi];
            const cueCount = countSlideCues(os);
            orphanedCues += cueCount;
            reviewCues += cueCount;
            removedSlides.push({ oldIdx: oi, oldSlide: os, cueCount });
          }
        }

        return {
          renderer: importedData.renderer || (importedData.kind === "pdf" ? "PDF (Direct)" : ""),
          isFallback:
            Boolean(importedData.is_fallback) || /native-cpp/i.test(importedData.renderer || ""),
          newSlides,
          rows,
          removedSlides,
          matchedCount,
          newCount,
          removedCount: removedSlides.length,
          preservedCues,
          orphanedCues,
          reviewCues,
        };
      }

      function closeUpdateDeckModal() {
        pendingUpdatePlan = null;
        if (updateModalEl) updateModalEl.classList.add("is-hidden");
      }

      function openUpdateDeckModal(plan, filename) {
        pendingUpdatePlan = plan;
        if (!updateModalEl) return;
        if (updateModalSubEl) {
          updateModalSubEl.textContent = `Revision "${filename}" — confirm before applying to keep your existing cues safe.`;
        }
        if (updateModalRendererEl) {
          updateModalRendererEl.textContent = plan.renderer
            ? `Converter: ${plan.renderer}`
            : "Revision";
          updateModalRendererEl.classList.toggle("is-fallback", Boolean(plan.isFallback));
        }
        if (updateModalWarnEl) {
          if (plan.isFallback) {
            updateModalWarnEl.textContent =
              "Warning: PPTX was imported via native structured reconstruction (Keynote/PowerPoint/LibreOffice unavailable). Visual layout may differ; review box cue positions or export PDF from PowerPoint.";
            updateModalWarnEl.classList.remove("is-hidden");
          } else if (plan.orphanedCues > 0) {
            updateModalWarnEl.textContent =
              `${plan.orphanedCues} cue(s) belonged to removed slide(s) and cannot be auto-transferred. Review the highlighted items below before applying.`;
            updateModalWarnEl.classList.remove("is-hidden");
          } else {
            updateModalWarnEl.classList.add("is-hidden");
          }
        }
        if (updateModalStatsEl) {
          updateModalStatsEl.textContent = "";
          const pills = [
            { text: `${plan.matchedCount} matched slides`, cls: "is-ok" },
            { text: `${plan.preservedCues} cues kept`, cls: "is-ok" },
            {
              text: `${plan.reviewCues} cues to review`,
              cls: plan.reviewCues > 0 ? "is-review" : "",
            },
            { text: `${plan.newCount} new · ${plan.removedCount} removed`, cls: "" },
          ];
          pills.forEach((p) => {
            const span = document.createElement("span");
            span.className = `cf-stat-pill mono${p.cls ? ` ${p.cls}` : ""}`;
            span.textContent = p.text;
            updateModalStatsEl.appendChild(span);
          });
        }
        if (updateModalListEl) {
          updateModalListEl.textContent = "";
          plan.rows.forEach((r) => {
            const row = document.createElement("div");
            row.className = "cf-modal-row";
            const main = document.createElement("div");
            main.className = "cf-modal-row-main";
            const title = document.createElement("div");
            title.className = "cf-modal-row-title";
            title.textContent = `Slide ${r.newIdx + 1}: ${r.newSlide.title || "Untitled"}`;
            const sub = document.createElement("div");
            sub.className = "cf-modal-row-sub";
            sub.textContent =
              r.kind === "matched"
                ? `Matched with old Slide ${r.oldIdx + 1} (${r.cueCount} cue${
                    r.cueCount === 1 ? "" : "s"
                  }) · ${r.reason}`
                : r.reason;
            main.appendChild(title);
            main.appendChild(sub);

            const badge = document.createElement("span");
            badge.className =
              r.kind === "new"
                ? "cf-row-badge is-new"
                : r.needsReview
                  ? "cf-row-badge is-review"
                  : "cf-row-badge is-ok";
            badge.textContent =
              r.kind === "new"
                ? "NEW"
                : r.needsReview
                  ? `REVIEW (${r.cueCount})`
                  : r.cueCount > 0
                    ? `KEPT (${r.cueCount})`
                    : "MATCHED";
            row.appendChild(main);
            row.appendChild(badge);
            updateModalListEl.appendChild(row);
          });

          plan.removedSlides.forEach((rem) => {
            const row = document.createElement("div");
            row.className = "cf-modal-row";
            const main = document.createElement("div");
            main.className = "cf-modal-row-main";
            const title = document.createElement("div");
            title.className = "cf-modal-row-title";
            title.textContent = `Removed old Slide ${rem.oldIdx + 1}: ${
              rem.oldSlide.title || "Untitled"
            }`;
            const sub = document.createElement("div");
            sub.className = "cf-modal-row-sub";
            sub.textContent =
              rem.cueCount > 0
                ? `${rem.cueCount} cue(s) on this slide will not be carried over`
                : "No cues lost";
            main.appendChild(title);
            main.appendChild(sub);

            const badge = document.createElement("span");
            badge.className =
              rem.cueCount > 0 ? "cf-row-badge is-missed" : "cf-row-badge";
            badge.textContent = rem.cueCount > 0 ? `LOST ${rem.cueCount} CUES` : "REMOVED";
            row.appendChild(main);
            row.appendChild(badge);
            updateModalListEl.appendChild(row);
          });
        }
        updateModalEl.classList.remove("is-hidden");
      }

      function applyPendingUpdatePlan() {
        const plan = pendingUpdatePlan;
        if (!plan) return;
        const deck = ctx.getDeck();
        pushUndoSnapshot();

        const updatedSlides = plan.rows.map((r) => {
          const ns = JSON.parse(JSON.stringify(r.newSlide));
          if (r.kind === "matched" && r.oldSlide) {
            const oldPdf = getSlidePdfElement(r.oldSlide);
            const newPdf = getSlidePdfElement(ns);
            if (oldPdf && newPdf) {
              newPdf.targets = JSON.parse(JSON.stringify(oldPdf.targets || []));
              // Re-enable inline charts that were already animated on the old slide when present
              const oldActiveCharts = Array.isArray(oldPdf.inline_charts)
                ? oldPdf.inline_charts
                : oldPdf.inline_chart
                  ? [oldPdf.inline_chart]
                  : [];
              if (oldActiveCharts.length > 0 && Array.isArray(newPdf.detected_charts)) {
                const { offers, active } = ensureSlideChartArrays(newPdf);
                oldActiveCharts.forEach((oldIc, idx) => {
                  const matchOffer = offers[idx];
                  if (matchOffer && matchOffer.inline_chart) {
                    const icCopy = JSON.parse(JSON.stringify(matchOffer.inline_chart));
                    icCopy.start_empty = oldIc.start_empty !== false;
                    active.push(icCopy);
                  }
                });
                syncLegacySingleChartFields(newPdf);
              }
            } else if (!newPdf && Array.isArray(r.oldSlide.elements)) {
              // Preserve cues on non-PDF elements if matching by index
              ns.elements.forEach((el, ei) => {
                if (r.oldSlide.elements[ei] && Array.isArray(r.oldSlide.elements[ei].targets)) {
                  el.targets = JSON.parse(JSON.stringify(r.oldSlide.elements[ei].targets));
                }
              });
            }
          }
          return ns;
        });

        deck.slides = updatedSlides;
        if (plan.renderer) {
          deck.import_renderer = plan.renderer;
          deck.import_is_fallback = Boolean(plan.isFallback);
        }
        closeUpdateDeckModal();
        markDirty(true);
        if (deck.slides[0]) {
          ctx.selectSlide(deck.slides[0].id);
        }
        ctx.rebuildAndKeepFocus();
        updateImportProvenanceBadge();
        syncLiveDeck(true);
        setStatus(
          `Deck updated: ${plan.matchedCount} slides matched · ${plan.preservedCues} cues kept (${plan.reviewCues} to review)`
        );
      }

      async function uploadRevisionForUpdate(file) {
        if (!ctx.isConnected()) {
          setStatus("Connect to Cueframe engine to update deck");
          return;
        }
        setImportOverlay(
          true,
          `Analyzing revision: ${file.name}`,
          "Matching slides against your existing cues…"
        );
        try {
          const buf = await file.arrayBuffer();
          const resp = await fetch(`/api/import?filename=${encodeURIComponent(file.name)}`, {
            method: "POST",
            headers: {
              "X-Cueframe-Token": ctx.getSessionToken(),
              "X-Cueframe-Filename": file.name,
            },
            body: buf,
          });
          const data = await resp.json();
          if (!resp.ok || !data.ok || !Array.isArray(data.slides)) {
            setStatus(`Update Deck error: ${data.error || resp.status}`);
            return;
          }
          const plan = computeDeckUpdatePlan(ctx.getDeck(), data);
          openUpdateDeckModal(plan, file.name);
        } catch (err) {
          setStatus(`Update Deck failed: ${String(err)}`);
        } finally {
          setImportOverlay(false);
        }
      }

      window.addEventListener("pagehide", () => {
        if (!isDirty || !ctx.isConnected()) return;
        try {
          const slide = ctx.getActiveSlide();
          const query = slide ? `?slide=${encodeURIComponent(slide.id)}` : "";
          fetch(`/api/save-deck${query}`, {
            method: "POST",
            headers: { "X-Cueframe-Token": ctx.getSessionToken() },
            body: JSON.stringify(ctx.getDeck()),
            keepalive: true,
          });
        } catch (_) {}
      });

      // Bind Desktop Ribbon tabs, tool buttons & sidebar events
      document.querySelectorAll("[data-ribbon-tab]").forEach((btn) => {
        btn.addEventListener("click", () => setRibbonTab(btn.getAttribute("data-ribbon-tab")));
      });
      document.querySelectorAll("[data-tool]").forEach((btn) => {
        btn.addEventListener("click", () => setTool(btn.getAttribute("data-tool")));
      });
      if (finishFlowBtnEl) {
        finishFlowBtnEl.addEventListener("click", () => {
          if (ctx.finishDraftFlowPath) {
            ctx.finishDraftFlowPath();
          }
        });
      }
      if (cancelToolBtnEl) {
        cancelToolBtnEl.addEventListener("click", () => setTool("select"));
      }

      function addInlineChartCueOfKind(actionKind) {
        const slide = ctx.getActiveSlide();
        const pdfEl = getSlidePdfElement(slide);
        let ic = getActiveInlineChartForSlide(slide);
        if (!ic && slide && getSlideChartOffer(slide)) {
          activateDetectedChartOnSlide(slide, {
            skipDefaultCues: true,
            keepFocus: true,
            deferRebuild: true,
          });
          ic = getActiveInlineChartForSlide(slide);
        }
        if (!pdfEl || !ic) {
          setStatus("No supported PowerPoint chart (Bar / Line) detected on this slide");
          return;
        }
        const cid = ic.chart_id || "chart-1";
        const cats = (ic.categories || []).map(String);
        const existing = collectSlideTargetIds(slide);
        const tid = makeUniqueId(`chart-${actionKind}`, existing);
        const seq = existing.size + 1;
        let cue;
        if (actionKind === "threshold_line") {
          const midY = Math.round(((Number(ic.y_min) || 0) + (Number(ic.y_max) || 100)) * 0.5);
          cue = {
            id: tid,
            label: `Threshold (${midY})`,
            triggers: [`threshold ${seq}`, "target threshold", "reference line"],
            transition: {
              action: "threshold_line",
              chart_id: cid,
              threshold_y: midY,
              accent_color: "#EF4444",
              caption: `Target = ${midY}`,
              zoom: 1.0,
              duration_ms: 680,
            },
          };
        } else if (actionKind === "delta_bracket") {
          const a = cats[0] || "1";
          const b = cats[cats.length - 1] || a;
          cue = {
            id: tid,
            label: `Speedup (${a} -> ${b})`,
            triggers: [`speedup ${seq}`, "total gain", "compare ends"],
            transition: {
              action: "delta_bracket",
              chart_id: cid,
              x_range: [a, b],
              selected_bars: [a, b],
              accent_color: "#EAB308",
              zoom: 1.0,
              duration_ms: 700,
            },
          };
        } else if (actionKind === "isolate_series") {
          cue = {
            id: tid,
            label: `Rise All Bars`,
            triggers: [`all bars ${seq}`, "show full chart"],
            transition: {
              action: "isolate_series",
              chart_id: cid,
              x_range: cats.length >= 2 ? [cats[0], cats[cats.length - 1]] : undefined,
              zoom: 1.0,
              duration_ms: 720,
            },
          };
        } else {
          const pick =
            actionKind === "trace_segment" && cats.length >= 2
              ? cats.slice(0, Math.max(1, Math.ceil(cats.length / 2)))
              : cats.length > 0
                ? [cats[cats.length - 1]]
                : [];
          cue = {
            id: tid,
            label: actionKind === "trace_segment" ? `Build Step ${seq}` : `Highlight Step ${seq}`,
            triggers: [`chart step ${seq}`],
            transition: {
              action: actionKind,
              chart_id: cid,
              x_range: pick.length > 0 ? [pick[0], pick[pick.length - 1]] : undefined,
              selected_bars: pick,
              callout_x: pick.length > 0 ? pick[pick.length - 1] : "",
              zoom: 1.0,
              duration_ms: 660,
            },
          };
        }
        pdfEl.targets.push(cue);
        markDirty(true);
        ctx.setActiveTarget(tid);
        ctx.rebuildAndKeepFocus();
        syncLiveDeck(true);
        setStatus(`Added '${cue.label}' — customize bars, color & triggers on the right`);
      }

      document.querySelectorAll("[data-add-chart-action]").forEach((btn) => {
        btn.addEventListener("click", () => {
          addInlineChartCueOfKind(btn.getAttribute("data-add-chart-action"));
        });
      });

      function toggleInlineChartBase() {
        const slide = ctx.getActiveSlide();
        let ic = getActiveInlineChartForSlide(slide);
        if (!ic && slide && getSlideChartOffer(slide)) {
          activateDetectedChartOnSlide(slide, { keepFocus: true, deferRebuild: true });
          ic = getActiveInlineChartForSlide(slide);
        }
        if (!ic) {
          setStatus("No supported PowerPoint chart detected on this slide");
          return;
        }
        const nextEmpty = ic.start_empty === false;
        ic.start_empty = nextEmpty;
        markDirty(true);
        ctx.setActiveTarget(null);
        ctx.rebuildAndKeepFocus();
        syncLiveDeck(true);
        setStatus(
          nextEmpty
            ? "Chart now starts empty (progressive reveal, zero spoiler)"
            : "Chart now starts full (highlights emphasize specific bars)"
        );
      }

      if (chartBaseRibbonBtnEl) {
        chartBaseRibbonBtnEl.addEventListener("click", toggleInlineChartBase);
      }
      if (chartAnimateRibbonBtnEl) {
        chartAnimateRibbonBtnEl.addEventListener("click", () => {
          const slide = ctx.getActiveSlide();
          if (!slide) return;
          if (getActiveInlineChartForSlide(slide)) {
            disableInlineChartOnSlide(slide);
          } else if (getSlideChartOffer(slide)) {
            activateDetectedChartOnSlide(slide);
          }
        });
      }
      if (chartPickerEl) {
        chartPickerEl.addEventListener("change", () => {
          const slide = ctx.getActiveSlide();
          if (!slide) return;
          selectedChartIdxBySlide.set(slide.id, parseInt(chartPickerEl.value, 10) || 0);
          syncInspector();
        });
      }
      if (menuUpdateDeckBtnEl && updateDeckInputEl) {
        menuUpdateDeckBtnEl.addEventListener("click", () => updateDeckInputEl.click());
        updateDeckInputEl.addEventListener("change", () => {
          if (updateDeckInputEl.files && updateDeckInputEl.files[0]) {
            uploadRevisionForUpdate(updateDeckInputEl.files[0]);
            updateDeckInputEl.value = "";
          }
        });
      }
      if (updateCancelBtnEl) {
        updateCancelBtnEl.addEventListener("click", closeUpdateDeckModal);
      }
      if (updateConfirmBtnEl) {
        updateConfirmBtnEl.addEventListener("click", applyPendingUpdatePlan);
      }

      const pickAccentBtnEl = document.getElementById("btn-pick-accent");
      const pickMaskBtnEl = document.getElementById("btn-pick-mask");
      if (pickAccentBtnEl) {
        pickAccentBtnEl.addEventListener("click", () => {
          setTool(currentTool === "pick-accent" ? "select" : "pick-accent");
        });
      }
      if (pickMaskBtnEl) {
        pickMaskBtnEl.addEventListener("click", () => {
          setTool(currentTool === "pick-mask" ? "select" : "pick-mask");
        });
      }

      // Color swatch bindings (Accent color & Reveal Curtain background match)
      document.querySelectorAll("[data-accent]").forEach((sw) => {
        sw.addEventListener("click", () => {
          const slide = ctx.getActiveSlide();
          const entry = ctx
            .getSlideTargetsFlat(slide)
            .find((e) => e.target.id === ctx.getActiveTargetId());
          if (!entry) return;
          entry.target.transition.accent_color = sw.getAttribute("data-accent");
          markDirty(true);
          scheduleLiveSync(160);
          syncInspector();
          ctx.replayTargetAnimation(entry.target.id);
        });
      });
      document.querySelectorAll("[data-mask]").forEach((sw) => {
        sw.addEventListener("click", () => {
          const slide = ctx.getActiveSlide();
          const entry = ctx
            .getSlideTargetsFlat(slide)
            .find((e) => e.target.id === ctx.getActiveTargetId());
          if (!entry) return;
          entry.target.transition.mask_color = sw.getAttribute("data-mask");
          markDirty(true);
          ctx.rebuildAndKeepFocus();
          scheduleLiveSync(160);
        });
      });

      importInputEl.addEventListener("change", () => {
        if (importInputEl.files && importInputEl.files[0]) {
          uploadFile(importInputEl.files[0]);
          importInputEl.value = "";
        }
      });

      // Drag & Drop any PDF / PPTX / CSV / Code file straight onto the stage!
      stageViewportEl.addEventListener("dragover", (ev) => {
        ev.preventDefault();
        stageViewportEl.classList.add("is-drag-over");
      });
      stageViewportEl.addEventListener("dragleave", () => {
        stageViewportEl.classList.remove("is-drag-over");
      });
      stageViewportEl.addEventListener("drop", (ev) => {
        ev.preventDefault();
        stageViewportEl.classList.remove("is-drag-over");
        if (ev.dataTransfer && ev.dataTransfer.files && ev.dataTransfer.files[0]) {
          uploadFile(ev.dataTransfer.files[0]);
        }
      });

      detectPdfBtnEl.addEventListener("click", () => {
        detectRegionsOnActivePdf();
      });
      if (detectApplyBtnEl) {
        detectApplyBtnEl.addEventListener("click", applyPendingDetections);
      }
      if (detectCancelBtnEl) {
        detectCancelBtnEl.addEventListener("click", () => {
          clearPendingDetections();
          setStatus("Auto-Detect cancelled — slide unchanged");
        });
      }
      if (chartActivateBtnEl) {
        chartActivateBtnEl.addEventListener("click", () => {
          activateDetectedChartOnSlide(ctx.getActiveSlide());
        });
      }
      if (chartReopenBtnEl) {
        chartReopenBtnEl.addEventListener("click", () => {
          activateDetectedChartOnSlide(ctx.getActiveSlide());
        });
      }
      if (chartDisableBtnEl) {
        chartDisableBtnEl.addEventListener("click", () => {
          disableInlineChartOnSlide(ctx.getActiveSlide());
        });
      }
      if (chartDismissBtnEl) {
        chartDismissBtnEl.addEventListener("click", () => {
          const slide = ctx.getActiveSlide();
          const pdfEl = getSlidePdfElement(slide);
          const offer = getSlideChartOffer(slide);
          if (offer) {
            offer.dismissed = true;
          }
          if (pdfEl) {
            pdfEl.chart_offer_dismissed = true;
            markDirty(true);
          }
          syncInspector();
          setStatus("Kept static for now — click 'Animate Slide Chart' anytime to enable");
        });
      }
      if (chartBaseToggleBtnEl) {
        chartBaseToggleBtnEl.addEventListener("click", toggleInlineChartBase);
      }
      if (addChartCueBtnEl) {
        addChartCueBtnEl.addEventListener("click", () => addInlineChartCueOfKind("callout_delta"));
      }
      if (undoBtnEl) undoBtnEl.addEventListener("click", performUndo);
      if (redoBtnEl) redoBtnEl.addEventListener("click", performRedo);
      if (saveAsBtnEl) {
        saveAsBtnEl.addEventListener("click", () => {
          const deck = ctx.getDeck();
          const suggested = (deck.id || "my_talk").replace(/[^a-zA-Z0-9_-]+/g, "_");
          const chosen = window.prompt(
            "Save Cueframe project as (.cfm in ~/Documents/Cueframe):",
            suggested
          );
          if (chosen && chosen.trim()) {
            saveDeckToDisk(chosen.trim(), { checkOverwrite: true });
          }
        });
      }
      saveDeckBtnEl.addEventListener("click", () => saveDeckToDisk(""));

      layoutToggleBtnEl.addEventListener("click", () => {
        const slide = ctx.getActiveSlide();
        slide.layout = slide.layout === "split-2" ? "single" : "split-2";
        markDirty(true);
        ctx.rebuildAndKeepFocus();
      });

      addTargetBtnEl.addEventListener("click", () => {
        const slide = ctx.getActiveSlide();
        const el = slide.elements[slide.elements.length - 1];
        if (!el) {
          return;
        }
        const existing = collectSlideTargetIds(slide);
        const tid = makeUniqueId(`target-${el.type}`, existing);
        const seqNum = existing.size + 1;
        let newTarget;
        if (el.type === "chart") {
          newTarget = {
            id: tid,
            label: `Curve Segment ${seqNum}`,
            triggers: [`segment ${seqNum}`, `metric step ${seqNum}`],
            transition: {
              action: "trace_segment",
              series: el.series_columns && el.series_columns[0] ? el.series_columns[0].id : "",
              zoom: 1.65,
              duration_ms: 520,
            },
          };
        } else if (el.type === "pdf_hotspot" || el.type === "diagram_hotspot") {
          newTarget = {
            id: tid,
            label: `Hotspot ${seqNum}`,
            triggers: [`hotspot ${seqNum}`, `diagram area ${seqNum}`],
            transition: {
              action: "zoom",
              region: { x: 0.35, y: 0.35, w: 0.3, h: 0.25 },
              zoom: 1.65,
              duration_ms: 360,
            },
          };
        } else {
          newTarget = {
            id: tid,
            label: `Code Block ${seqNum}`,
            triggers: [`code section ${seqNum}`],
            transition: { action: "spotlight", lines: [1, 3], zoom: 1.15 },
          };
        }
        el.targets.push(newTarget);
        markDirty(true);
        ctx.setActiveTarget(tid);
        ctx.rebuildAndKeepFocus();
        setStatus(`Added target '${tid}' — edit effect & triggers on the right`);
      });

      edSlideTitleEl.addEventListener("change", () => {
        const slide = ctx.getActiveSlide();
        slide.title = edSlideTitleEl.value.trim() || slide.title;
        markDirty(true);
        ctx.rebuildAndKeepFocus();
      });

      [
        edLabelEl,
        edActionEl,
        edZoomEl,
        edDurationEl,
        edDimEl,
        edFeatherEl,
        edThresholdYEl,
        edCaptionInlineEl,
        edCaptionEl,
        edLineStartEl,
        edLineEndEl,
        edSeriesEl,
        edX0El,
        edX1El,
        edCalloutXEl,
        edLinkedEl,
        edTriggersEl,
      ].forEach((inp) => {
        if (inp) inp.addEventListener("change", () => applyInspectorEdits(true));
      });
      // Live-sync triggers, label & caption while typing (without stealing focus)
      [edLabelEl, edTriggersEl, edCaptionEl, edCaptionInlineEl].forEach((inp) => {
        if (inp) inp.addEventListener("input", () => applyInspectorEdits(false));
      });

      previewEffectBtnEl.addEventListener("click", () => {
        applyInspectorEdits(true);
        const tid = ctx.getActiveTargetId();
        if (tid) {
          ctx.replayTargetAnimation(tid);
        }
      });

      deleteTargetBtnEl.addEventListener("click", () => {
        const slide = ctx.getActiveSlide();
        const tid = ctx.getActiveTargetId();
        if (!tid) {
          return;
        }
        pushUndoSnapshot();
        slide.elements.forEach((el) => {
          el.targets = (el.targets || []).filter((t) => t.id !== tid);
          el.targets.forEach((t) => {
            if (Array.isArray(t.transition.linked_targets)) {
              t.transition.linked_targets = t.transition.linked_targets.filter((x) => x !== tid);
            }
          });
        });
        markDirty(true);
        ctx.setActiveTarget(null);
        ctx.rebuildAndKeepFocus();
        syncLiveDeck(true);
        setStatus(`Deleted cue '${tid}'`);
      });

      return {
        getEditTool: () => currentTool,
        isDirty: () => isDirty,
        syncInspector,
        markDirty,
        syncLiveDeck,
        undo: performUndo,
        redo: performRedo,
        saveDeck: () => saveDeckToDisk(""),
        triggerImportDialog: () => importInputEl && importInputEl.click(),
        importFile: (f) => uploadFile(f),
        exitEditTools() {
          clearPendingDetections();
          setTool("select");
        },
        onPickSlideColor(hex, toolName) {
          const slide = ctx.getActiveSlide();
          const entry = ctx
            .getSlideTargetsFlat(slide)
            .find((e) => e.target.id === ctx.getActiveTargetId());
          setTool("select");
          if (!entry || !hex) {
            return;
          }
          pushUndoSnapshot();
          if (toolName === "pick-mask") {
            entry.target.transition.mask_color = hex;
          } else {
            entry.target.transition.accent_color = hex;
          }
          markDirty(true);
          scheduleLiveSync(160);
          syncInspector();
          ctx.replayTargetAnimation(entry.target.id);
          setStatus(`Sampled slide color ${hex}`);
        },
        onCreateBoxRegion(elId, region, toolName) {
          const slide = ctx.getActiveSlide();
          const el = (slide.elements || []).find((e) => e.id === elId);
          if (!el) {
            return;
          }
          const existing = collectSlideTargetIds(slide);
          pushUndoSnapshot();
          const idxNum = el.targets.length + 1;
          let cue;
          if (toolName === "reveal-curtain") {
            const tid = makeUniqueId("reveal", existing);
            cue = {
              id: tid,
              label: `Reveal ${idxNum}`,
              triggers: [`reveal ${idxNum}`],
              transition: {
                action: "reveal_curtain",
                region,
                mask_color: "#FFFDF8",
                zoom: 1.0,
                duration_ms: 560,
              },
            };
          } else if (toolName === "term-highlight" || toolName === "table-highlight") {
            const isTable = toolName === "table-highlight";
            const tid = makeUniqueId(isTable ? "table" : "term", existing);
            cue = {
              id: tid,
              label: isTable ? `Table Row ${idxNum}` : `Term ${idxNum}`,
              triggers: [isTable ? `row ${idxNum}` : `term ${idxNum}`],
              transition: {
                action: "term_highlight",
                region,
                accent_color: "#EAB308",
                dim_opacity: 0.28,
                feather: 12,
                zoom: 1.0,
                duration_ms: 560,
              },
            };
          } else if (toolName === "node-pulse") {
            const tid = makeUniqueId("node", existing);
            cue = {
              id: tid,
              label: `Block ${idxNum}`,
              triggers: [`block ${idxNum}`],
              transition: {
                action: "node_pulse",
                region,
                accent_color: "#38BDF8",
                zoom: 1.0,
                duration_ms: 720,
              },
            };
          } else {
            const tid = makeUniqueId("box", existing);
            cue = {
              id: tid,
              label: `Box ${idxNum}`,
              triggers: [`box ${idxNum}`],
              transition: {
                action: "zoom",
                region,
                zoom: 1.65,
                dim_opacity: 0.36,
                feather: 22,
                duration_ms: 760,
              },
            };
          }
          el.targets.push(cue);
          markDirty(true);
          setTool("select");
          ctx.setActiveTarget(cue.id);
          ctx.rebuildAndKeepFocus();
          syncLiveDeck(true);
          if (edLabelEl) {
            edLabelEl.focus();
            edLabelEl.select();
          }
          setStatus(`Created '${cue.label}' — customize triggers & style on the right`);
        },
        onCreateMultiFocus(elId, regions) {
          const slide = ctx.getActiveSlide();
          const el = (slide.elements || []).find((e) => e.id === elId);
          if (!el) return;
          const existing = collectSlideTargetIds(slide);
          pushUndoSnapshot();
          const tid = makeUniqueId("compare", existing);
          const idxNum = el.targets.length + 1;
          el.targets.push({
            id: tid,
            label: `Compare ${idxNum}`,
            triggers: [`compare ${idxNum}`],
            transition: {
              action: "multi_focus",
              region: regions[0],
              regions,
              dim_opacity: 0.42,
              feather: 18,
              zoom: 1.0,
              duration_ms: 720,
            },
          });
          markDirty(true);
          setTool("select");
          ctx.setActiveTarget(tid);
          ctx.rebuildAndKeepFocus();
          syncLiveDeck(true);
          setStatus(`Created Multi-Focus (${regions.length} areas) — set trigger on right`);
        },
        onMultiFocusProgress(count) {
          if (toolGuideTextEl) {
            toolGuideTextEl.textContent = `Multi-Focus: ${count}/3 areas drawn${
              count >= 2 ? " — click Finish Multi-Focus or add 3rd" : " — drag 2nd area"
            }`;
          }
          if (finishFlowBtnEl) {
            finishFlowBtnEl.disabled = count < 2;
          }
          setStatus(`Multi-Focus: ${count}/3 areas placed`);
        },
        onCreateFlowPath(elId, waypoints) {
          const slide = ctx.getActiveSlide();
          const el = (slide.elements || []).find((e) => e.id === elId);
          if (!el) {
            return;
          }
          const existing = collectSlideTargetIds(slide);
          pushUndoSnapshot();
          const tid = makeUniqueId("flow", existing);
          const idxNum = el.targets.length + 1;
          el.targets.push({
            id: tid,
            label: `Flow ${idxNum}`,
            triggers: [`flow ${idxNum}`],
            transition: { action: "flow_path", waypoints, duration_ms: 540 },
          });
          markDirty(true);
          setTool("select");
          ctx.setActiveTarget(tid);
          ctx.rebuildAndKeepFocus();
          syncLiveDeck(true);
          setStatus(`Created Flow Connector (${waypoints.length} points) — set trigger on right`);
        },
        onFlowPathProgress(count) {
          if (toolGuideTextEl) {
            toolGuideTextEl.textContent = `Flow Connector: ${count}/4 points placed${
              count >= 2 ? " — click Finish Line or keep adding" : " — click next point"
            }`;
          }
          if (finishFlowBtnEl) {
            finishFlowBtnEl.disabled = count < 2;
          }
          setStatus(`Flow Connector: ${count}/4 points placed`);
        },
      };
    },
  };
})();
