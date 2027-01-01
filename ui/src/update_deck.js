// Deckavox Update Deck (Keep Cues) pure slide-matching planner & multi-chart preservation.
// Dual-mode: attaches to window.DeckavoxUpdateDeck in browser and exports for Node unit tests.
(function (root) {
  function normalizeSlideText(str) {
    return String(str || "")
      .toLowerCase()
      .replace(/[^a-z0-9àèéìòùç]+/gi, " ")
      .trim();
  }

  function slideTokenSet(str) {
    const toks = normalizeSlideText(str)
      .split(/\s+/)
      .filter((t) => t.length >= 2);
    return new Set(toks);
  }

  function computeSlideMatchScore(oldSlide, oldIdx, newSlide, newIdx, maxLen) {
    const oldTitle = normalizeSlideText(oldSlide && oldSlide.title);
    const newTitle = normalizeSlideText(newSlide && newSlide.title);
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
    return oldIdx === newIdx ? 0.55 : 0;
  }

  function countSlideCues(slide) {
    if (!slide || !Array.isArray(slide.elements)) return 0;
    return slide.elements.reduce((acc, el) => acc + ((el.targets || []).length), 0);
  }

  function getPdfElement(slide) {
    if (!slide || !Array.isArray(slide.elements)) return null;
    return slide.elements.find((e) => e.type === "pdf_hotspot") || null;
  }

  function ensureChartArrays(pdfEl) {
    if (!pdfEl) return { offers: [], active: [] };
    if (!Array.isArray(pdfEl.detected_charts)) {
      pdfEl.detected_charts = [];
      if (pdfEl.detected_chart && pdfEl.detected_chart.inline_chart) {
        const legacy = JSON.parse(JSON.stringify(pdfEl.detected_chart));
        if (!legacy.chart_id) legacy.chart_id = "chart-1";
        if (!legacy.inline_chart.chart_id) legacy.inline_chart.chart_id = legacy.chart_id;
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

  function syncLegacyChartFields(pdfEl) {
    if (!pdfEl) return;
    const { offers, active } = ensureChartArrays(pdfEl);
    if (offers.length > 0) pdfEl.detected_chart = offers[0];
    if (active.length > 0) pdfEl.inline_chart = active[0];
    else delete pdfEl.inline_chart;
  }

  function computeDeckUpdatePlan(oldDeck, importedData) {
    const oldSlides = Array.isArray(oldDeck && oldDeck.slides) ? oldDeck.slides : [];
    const newSlides = JSON.parse(
      JSON.stringify(Array.isArray(importedData && importedData.slides) ? importedData.slides : [])
    );
    const maxLen = Math.max(oldSlides.length, newSlides.length, 1);

    const perSlideCounter = new Map();
    if (importedData && Array.isArray(importedData.detected_charts)) {
      importedData.detected_charts.forEach((ch) => {
        const idx = Math.max(0, (Number(ch.slide_number) || 1) - 1);
        if (idx < newSlides.length && ch.inline_chart) {
          const pdfEl = getPdfElement(newSlides[idx]);
          if (pdfEl) {
            const countOnSlide = (perSlideCounter.get(idx) || 0) + 1;
            perSlideCounter.set(idx, countOnSlide);
            const cid = `chart-${countOnSlide}`;
            const { offers } = ensureChartArrays(pdfEl);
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
            syncLegacyChartFields(pdfEl);
          }
        }
      });
    }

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
      renderer:
        (importedData && importedData.renderer) ||
        (importedData && importedData.kind === "pdf" ? "PDF (Direct)" : ""),
      isFallback:
        Boolean(importedData && importedData.is_fallback) ||
        /native-cpp/i.test((importedData && importedData.renderer) || ""),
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

  function buildUpdatedSlidesFromPlan(plan) {
    return plan.rows.map((r) => {
      const ns = JSON.parse(JSON.stringify(r.newSlide));
      if (r.kind === "matched" && r.oldSlide) {
        if (typeof r.oldSlide.notes === "string" && r.oldSlide.notes.trim().length > 0) {
          ns.notes = r.oldSlide.notes;
        }
        const oldPdf = getPdfElement(r.oldSlide);
        const newPdf = getPdfElement(ns);
        if (oldPdf && newPdf) {
          newPdf.targets = JSON.parse(JSON.stringify(oldPdf.targets || []));
          const oldActiveCharts = Array.isArray(oldPdf.inline_charts)
            ? oldPdf.inline_charts
            : oldPdf.inline_chart
              ? [oldPdf.inline_chart]
              : [];
          if (oldActiveCharts.length > 0 && Array.isArray(newPdf.detected_charts)) {
            const { offers, active } = ensureChartArrays(newPdf);
            oldActiveCharts.forEach((oldIc, idx) => {
              const matchOffer = offers[idx];
              if (matchOffer && matchOffer.inline_chart) {
                const icCopy = JSON.parse(JSON.stringify(matchOffer.inline_chart));
                icCopy.start_empty = oldIc.start_empty !== false;
                active.push(icCopy);
              }
            });
            syncLegacyChartFields(newPdf);
          }
        } else if (!newPdf && Array.isArray(r.oldSlide.elements)) {
          ns.elements.forEach((el, ei) => {
            if (r.oldSlide.elements[ei] && Array.isArray(r.oldSlide.elements[ei].targets)) {
              el.targets = JSON.parse(JSON.stringify(r.oldSlide.elements[ei].targets));
            }
          });
        }
      }
      return ns;
    });
  }

  const api = {
    normalizeSlideText,
    computeSlideMatchScore,
    countSlideCues,
    computeDeckUpdatePlan,
    buildUpdatedSlidesFromPlan,
  };

  if (typeof module !== "undefined" && module.exports) {
    module.exports = api;
  }
  if (root) {
    root.DeckavoxUpdateDeck = api;
  }
})(typeof window !== "undefined" ? window : globalThis);
