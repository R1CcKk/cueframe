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
      const importBtnEl = document.getElementById("btn-import-file");
      const importInputEl = document.getElementById("import-file-input");
      const addSlideBtnEl = document.getElementById("btn-add-slide");
      const toolSelectBtnEl = document.getElementById("btn-tool-select");
      const toolBoxBtnEl = document.getElementById("btn-tool-box");
      const toolFlowBtnEl = document.getElementById("btn-tool-flow");
      const detectPdfBtnEl = document.getElementById("btn-detect-pdf");
      const addTargetBtnEl = document.getElementById("btn-add-target");
      const layoutToggleBtnEl = document.getElementById("btn-layout-toggle");
      const saveDeckBtnEl = document.getElementById("btn-save-deck");
      const edLinkedGroupEl = document.getElementById("ed-linked-group");

      const edSlideTitleEl = document.getElementById("ed-slide-title");
      const edTargetFieldsEl = document.getElementById("ed-target-fields");
      const edLabelEl = document.getElementById("ed-label");
      const edActionEl = document.getElementById("ed-action");
      const edZoomEl = document.getElementById("ed-zoom");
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
      const detectReviewListEl = document.getElementById("detect-review-list");
      const detectApplyBtnEl = document.getElementById("btn-detect-apply");
      const detectCancelBtnEl = document.getElementById("btn-detect-cancel");

      let pendingDetections = null; // { slideId, elId, regions: [], checked: boolean[] }

      function setStatus(msg) {
        if (studioStatusEl) {
          studioStatusEl.textContent = msg;
        }
      }

      function markDirty(flag) {
        isDirty = flag;
        if (saveDeckBtnEl) {
          saveDeckBtnEl.classList.toggle("is-dirty", isDirty);
          saveDeckBtnEl.textContent = isDirty ? "Save Deck *" : "Save Deck";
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
      }

      function setTool(tool) {
        currentTool = tool;
        document.querySelectorAll("[data-tool]").forEach((btn) => {
          btn.classList.toggle("is-active", btn.getAttribute("data-tool") === currentTool);
        });
        document.getElementById("slide-frame").setAttribute("data-edit-tool", currentTool);
        if (tool === "draw-box") {
          setStatus("Drag over any part of the slide to create a Zoom & Spotlight box");
        } else if (tool === "flow-path") {
          setStatus("Click 2–4 points on the slide (double-click to finish)");
        } else {
          setStatus("Click any cue or drop a .pptx / .pdf file");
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
        detectReviewTitleEl.textContent = `M2 found ${pendingDetections.regions.length} region(s) — confirm to add`;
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
        if (edSlideTitleEl) {
          edSlideTitleEl.value = slide.title || "";
        }
        const hasPdf = (slide.elements || []).some(
          (e) => e.type === "pdf_hotspot" || e.type === "diagram_hotspot"
        );
        // Context-aware toolbar: only show tools relevant to this slide type!
        if (toolSelectBtnEl) toolSelectBtnEl.classList.toggle("is-hidden", !hasPdf);
        if (toolBoxBtnEl) toolBoxBtnEl.classList.toggle("is-hidden", !hasPdf);
        if (toolFlowBtnEl) toolFlowBtnEl.classList.toggle("is-hidden", !hasPdf);
        if (detectPdfBtnEl) detectPdfBtnEl.classList.toggle("is-hidden", !hasPdf);
        if (addTargetBtnEl) addTargetBtnEl.classList.toggle("is-hidden", hasPdf);
        if (layoutToggleBtnEl) {
          layoutToggleBtnEl.classList.toggle("is-hidden", hasPdf);
          layoutToggleBtnEl.textContent =
            slide.layout === "split-2" ? "Split View" : "Full View";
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
              : [
                  { v: "zoom", l: "Zoom & Spotlight" },
                  { v: "flow_path", l: "Flow Line" },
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
        edTriggersEl.value = (t.triggers || []).join(", ");

        const isCode = el.type === "code";
        const isChart = el.type === "chart";
        edLinesGroupEl.classList.toggle("is-hidden", !isCode);
        edChartGroupEl.classList.toggle("is-hidden", !isChart);

        if (isCode) {
          edLineStartEl.value = String(tr.lines ? tr.lines[0] : 1);
          edLineEndEl.value = String(tr.lines ? tr.lines[1] : 3);
        }
        if (isChart) {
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

      function applyInspectorEdits() {
        const slide = ctx.getActiveSlide();
        const activeId = ctx.getActiveTargetId();
        const entry = ctx.getSlideTargetsFlat(slide).find((e) => e.target.id === activeId);
        if (!entry) {
          return;
        }
        const t = entry.target;
        const el = entry.element;
        t.label = edLabelEl.value.trim() || t.label;
        t.transition.action = edActionEl.value;
        const z = parseFloat(edZoomEl.value);
        if (Number.isFinite(z) && z >= 1.0 && z <= 3.0) {
          t.transition.zoom = Number(z.toFixed(2));
        }

        const trigs = edTriggersEl.value
          .split(",")
          .map((s) => s.trim())
          .filter((s) => s.length > 0);
        if (trigs.length > 0) {
          t.triggers = trigs;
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
        ctx.rebuildAndKeepFocus();
      }

      async function uploadFile(file) {
        if (!ctx.isConnected()) {
          setStatus("Connect to CLI (--live or --interactive) to import files");
          return;
        }
        setStatus(`Importing ${file.name}...`);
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
            const firstNew = data.slides[0];
            markDirty(true);
            if (firstNew) {
              ctx.selectSlide(firstNew.id);
            }
            const via = data.renderer ? ` via ${data.renderer}` : "";
            setStatus(
              `Opened ${file.name} (${data.slides.length} original slides${via}) — click Save Deck`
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
        }
      }

      async function detectRegionsOnActivePdf() {
        if (!ctx.isConnected()) {
          setStatus("Connect to CLI (--live) to run Apple M2 Vision Auto-Detect");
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
        setStatus("Running Apple M2 Neural Engine Vision Auto-Detect...");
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
            `M2 found ${regions.length} region(s) — review on slide and click Apply Selected`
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
        markDirty(true);
        ctx.setActiveTarget(firstNewId);
        ctx.rebuildAndKeepFocus();
        setStatus(`Added ${chosen.length} confirmed region(s) — click Save Deck`);
      }

      async function saveDeckToDisk() {
        if (!ctx.isConnected()) {
          setStatus("Offline standalone mode — launch CLI to save to disk");
          return;
        }
        setStatus("Validating & saving .deck.json...");
        try {
          const payload = JSON.stringify(ctx.getDeck(), null, 2);
          const resp = await fetch("/api/save-deck", {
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
          setStatus(`SAVED ✓ · Readiness ${data.readiness_score}% (${data.diagnostics_count} warn)`);
        } catch (err) {
          setStatus(`Save failed: ${String(err)}`);
        }
      }

      // Bind toolbar & sidebar events
      document.querySelectorAll("[data-tool]").forEach((btn) => {
        btn.addEventListener("click", () => setTool(btn.getAttribute("data-tool")));
      });

      importBtnEl.addEventListener("click", () => importInputEl.click());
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

      addSlideBtnEl.addEventListener("click", () => {
        const deck = ctx.getDeck();
        const existingIds = new Set(deck.slides.map((s) => s.id));
        const sid = makeUniqueId("slide-custom", existingIds);
        deck.slides.push({
          id: sid,
          title: `New Engineering Slide ${deck.slides.length + 1}`,
          layout: "single",
          hotwords: [],
          elements: [
            {
              id: `code-${deck.slides.length + 1}`,
              type: "code",
              lang: "cpp",
              source:
                "// Drop a .pdf, .pptx, .csv or .cpp file onto this stage\n" +
                "void kernel_stage() {\n  // Ready for voice-directed highlights\n}",
              targets: [
                {
                  id: `t-init-${deck.slides.length + 1}`,
                  label: "Kernel Entry",
                  triggers: ["kernel stage", "entry point"],
                  transition: { action: "spotlight", lines: [2, 3], zoom: 1.12 },
                },
              ],
            },
          ],
        });
        markDirty(true);
        ctx.selectSlide(sid);
        setStatus("Created new slide — drop a PDF, PPTX, CSV or code file here");
      });

      detectPdfBtnEl.addEventListener("click", detectRegionsOnActivePdf);
      if (detectApplyBtnEl) {
        detectApplyBtnEl.addEventListener("click", applyPendingDetections);
      }
      if (detectCancelBtnEl) {
        detectCancelBtnEl.addEventListener("click", () => {
          clearPendingDetections();
          setStatus("Auto-Detect cancelled — slide unchanged");
        });
      }
      saveDeckBtnEl.addEventListener("click", saveDeckToDisk);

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
        edLineStartEl,
        edLineEndEl,
        edSeriesEl,
        edX0El,
        edX1El,
        edCalloutXEl,
        edLinkedEl,
        edTriggersEl,
      ].forEach((inp) => {
        inp.addEventListener("change", applyInspectorEdits);
      });

      previewEffectBtnEl.addEventListener("click", () => {
        applyInspectorEdits();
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
        setStatus(`Deleted target '${tid}'`);
      });

      return {
        getEditTool: () => currentTool,
        isDirty: () => isDirty,
        syncInspector,
        markDirty,
        onCreateBoxRegion(elId, region) {
          const slide = ctx.getActiveSlide();
          const el = (slide.elements || []).find((e) => e.id === elId);
          if (!el) {
            return;
          }
          const existing = collectSlideTargetIds(slide);
          const tid = makeUniqueId("box", existing);
          el.targets.push({
            id: tid,
            label: `Box ${el.targets.length + 1}`,
            triggers: [`box ${el.targets.length + 1}`, "zoom region"],
            transition: { action: "zoom", region, zoom: 1.65, duration_ms: 360 },
          });
          markDirty(true);
          setTool("select");
          ctx.setActiveTarget(tid);
          ctx.rebuildAndKeepFocus();
          setStatus(`Created Zoom Box '${tid}' — set label & triggers on the right`);
        },
        onCreateFlowPath(elId, waypoints) {
          const slide = ctx.getActiveSlide();
          const el = (slide.elements || []).find((e) => e.id === elId);
          if (!el) {
            return;
          }
          const existing = collectSlideTargetIds(slide);
          const tid = makeUniqueId("flow", existing);
          el.targets.push({
            id: tid,
            label: `Dataflow ${el.targets.length + 1}`,
            triggers: ["dataflow", "signal path"],
            transition: { action: "flow_path", waypoints, duration_ms: 540 },
          });
          markDirty(true);
          setTool("select");
          ctx.setActiveTarget(tid);
          ctx.rebuildAndKeepFocus();
          setStatus(`Created Flow Path '${tid}' (${waypoints.length} waypoints)`);
        },
        onFlowPathProgress(count) {
          setStatus(`Flow Path: ${count} point(s) placed — double-click to finish (auto at 4 pts)`);
        },
      };
    },
  };
})();
