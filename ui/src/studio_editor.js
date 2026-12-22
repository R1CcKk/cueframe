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
      const importInputEl = document.getElementById("import-file-input");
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
      const chartReopenBarEl = document.getElementById("ed-chart-reopen-bar");
      const chartReopenBtnEl = document.getElementById("btn-chart-reopen");
      const chartDisableBtnEl = document.getElementById("btn-chart-disable");
      const inlineChartBarEl = document.getElementById("ed-inline-chart-bar");
      const chartBaseToggleBtnEl = document.getElementById("btn-chart-base-toggle");
      const addChartCueBtnEl = document.getElementById("btn-add-chart-cue");
      const edBarChipsGroupEl = document.getElementById("ed-bar-chips-group");
      const edBarChipsEl = document.getElementById("ed-bar-chips");

      let pendingDetections = null; // { slideId, elId, regions: [], checked: boolean[] }

      function getSlidePdfElement(slide) {
        if (!slide || !Array.isArray(slide.elements)) return null;
        return slide.elements.find((e) => e.type === "pdf_hotspot") || null;
      }

      function getSlideChartOffer(slide) {
        const pdfEl = getSlidePdfElement(slide);
        if (pdfEl && pdfEl.detected_chart && pdfEl.detected_chart.inline_chart) {
          return pdfEl.detected_chart;
        }
        return null;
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
        const offer = getSlideChartOffer(slide);
        if (!slide || !pdfEl || !offer || !offer.inline_chart) {
          return false;
        }
        pushUndoSnapshot();
        // Keep detected_chart permanently on the element so the user can always toggle static/animated
        pdfEl.detected_chart = JSON.parse(JSON.stringify(offer));
        pdfEl.chart_offer_dismissed = false;
        pdfEl.inline_chart = JSON.parse(JSON.stringify(offer.inline_chart));
        if (!Array.isArray(pdfEl.targets)) {
          pdfEl.targets = [];
        }
        const alreadyHasChartCues = pdfEl.targets.some(
          (t) => t && t.transition && isChartAction(t.transition.action)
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
            pdfEl.targets.push(t);
            addedCount += 1;
            if (!firstTid) firstTid = t.id;
          });
        } else if (alreadyHasChartCues) {
          const firstChartCue = pdfEl.targets.find(
            (t) => t && t.transition && isChartAction(t.transition.action)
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
              ? `Chart animated in-place on original slide (${addedCount} voice cues ready)`
              : "Chart animation re-enabled on this slide"
          );
        }
        return true;
      }

      function disableInlineChartOnSlide(slide) {
        const pdfEl = getSlidePdfElement(slide);
        if (!slide || !pdfEl || !pdfEl.inline_chart) {
          return false;
        }
        pushUndoSnapshot();
        // Preserve latest chart geometry & user preferences so re-enabling restores everything
        const ic = pdfEl.inline_chart;
        const existingChartTargets = (pdfEl.targets || []).filter(
          (t) => t && t.transition && isChartAction(t.transition.action)
        );
        if (!pdfEl.detected_chart || !pdfEl.detected_chart.inline_chart) {
          pdfEl.detected_chart = {
            title: ic.title || "Embedded Chart",
            series_count: 1,
            points_count: Array.isArray(ic.values) ? ic.values.length : 0,
            regimes_count: Math.max(1, existingChartTargets.length),
            inline_chart: JSON.parse(JSON.stringify(ic)),
            inline_targets: JSON.parse(JSON.stringify(existingChartTargets)),
          };
        } else {
          pdfEl.detected_chart.inline_chart = JSON.parse(JSON.stringify(ic));
        }
        delete pdfEl.inline_chart;
        pdfEl.chart_offer_dismissed = true;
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
        // Show non-destructive chart activation controls (persisted in .cfm, never permanently lost!)
        const pdfElForChart = getSlidePdfElement(slide);
        const chartOffer = getSlideChartOffer(slide);
        const hasInlineChart = Boolean(pdfElForChart && pdfElForChart.inline_chart);
        const offerDismissed = Boolean(pdfElForChart && pdfElForChart.chart_offer_dismissed);

        if (chartOfferBoxEl) {
          if (chartOffer && !hasInlineChart && !offerDismissed) {
            chartOfferTitleEl.textContent = `Chart Detected: ${chartOffer.title || "Embedded Chart"}`;
            chartOfferDescEl.textContent =
              `${chartOffer.points_count || 0} bars extracted with exact PowerPoint colors & layout · ${
                chartOffer.regimes_count || 2
              } voice-driven rise animations ready directly on this slide.`;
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
            hasInlineChart && pdfElForChart.inline_chart.start_empty === false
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
                : "Import PPTX chart slide";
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
            // Persist any embedded OOXML charts directly onto each slide's pdf_hotspot element
            // so the option to animate/disable them survives .cfm save, close, and reopen forever!
            const chartSlideNums = [];
            if (Array.isArray(data.detected_charts)) {
              data.detected_charts.forEach((ch) => {
                const idx = Math.max(0, (Number(ch.slide_number) || 1) - 1);
                if (idx < deck.slides.length && ch.inline_chart) {
                  const targetSlide = deck.slides[idx];
                  const pdfEl = getSlidePdfElement(targetSlide);
                  if (pdfEl) {
                    pdfEl.detected_chart = {
                      title: ch.title || "Embedded Chart",
                      series_count: ch.series_count || 1,
                      points_count: ch.points_count || 0,
                      regimes_count: ch.regimes_count || 2,
                      inline_chart: ch.inline_chart,
                      inline_targets: ch.inline_targets || [],
                    };
                    pdfEl.chart_offer_dismissed = false;
                  }
                  chartSlideNums.push(idx + 1);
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
            // Automatically persist every imported PPTX/PDF as its own portable .cfm project
            // in ~/Documents/Cueframe/ so it immediately stays in the Project Hub with its cover!
            const rawBase = (data.deck_title || file.name.replace(/\.[^.]+$/, "") || "presentation")
              .replace(/[^a-zA-Z0-9_-]+/g, "_")
              .replace(/^_+|_+$/g, "")
              .slice(0, 64);
            const autoCfmName = rawBase || "presentation";
            await saveDeckToDisk(autoCfmName);
            const via = data.renderer ? ` via ${data.renderer}` : "";
            const chartNote =
              chartSlideNums.length > 0
                ? ` · ${chartSlideNums.length} dynamic chart(s) ready on slide ${chartSlideNums.join(", ")}`
                : "";
            setStatus(
              `Saved ${autoCfmName}.cfm (${data.slides.length} slides${via}${chartNote})`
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
        if (!ctx.isConnected()) {
          if (!silent) {
            setStatus("Offline standalone mode — launch Cueframe app/CLI to save to disk");
          }
          return;
        }
        if (autoSaveTimer !== null) {
          clearTimeout(autoSaveTimer);
          autoSaveTimer = null;
        }
        if (isSavingToDisk && silent) {
          return;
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
          if (silent) qs.push("quiet=1");
          const query = qs.length > 0 ? `?${qs.join("&")}` : "";
          const payload = JSON.stringify(ctx.getDeck(), null, 2);
          const resp = await fetch(`/api/save-deck${query}`, {
            method: "POST",
            headers: { "X-Cueframe-Token": ctx.getSessionToken() },
            body: payload,
          });
          const data = await resp.json();
          if (!resp.ok || !data.ok) {
            setStatus(`Validation error: ${data.error || resp.status}`);
            return;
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
        } catch (err) {
          if (!silent) {
            setStatus(`Save failed: ${String(err)}`);
          }
        } finally {
          isSavingToDisk = false;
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
        let pdfEl = slide
          ? (slide.elements || []).find((e) => e.type === "pdf_hotspot" && e.inline_chart)
          : null;
        if (!pdfEl && slide && getSlideChartOffer(slide)) {
          // Auto-activate the slide's embedded chart so ribbon chart tools always work in 1 click
          activateDetectedChartOnSlide(slide, {
            skipDefaultCues: true,
            keepFocus: true,
            deferRebuild: true,
          });
          pdfEl = (slide.elements || []).find((e) => e.type === "pdf_hotspot" && e.inline_chart);
        }
        if (!pdfEl) {
          setStatus("No embedded PowerPoint chart detected on this slide");
          return;
        }
        const ic = pdfEl.inline_chart;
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
        let pdfEl = slide
          ? (slide.elements || []).find((e) => e.type === "pdf_hotspot" && e.inline_chart)
          : null;
        if (!pdfEl && slide && getSlideChartOffer(slide)) {
          activateDetectedChartOnSlide(slide, { keepFocus: true, deferRebuild: true });
          pdfEl = (slide.elements || []).find((e) => e.type === "pdf_hotspot" && e.inline_chart);
        }
        if (!pdfEl) {
          setStatus("No embedded PowerPoint chart detected on this slide");
          return;
        }
        const nextEmpty = pdfEl.inline_chart.start_empty === false;
        pdfEl.inline_chart.start_empty = nextEmpty;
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
          const pdfEl = getSlidePdfElement(slide);
          if (!slide || !pdfEl) return;
          if (pdfEl.inline_chart) {
            disableInlineChartOnSlide(slide);
          } else if (getSlideChartOffer(slide)) {
            activateDetectedChartOnSlide(slide);
          }
        });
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
            saveDeckToDisk(chosen.trim());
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
