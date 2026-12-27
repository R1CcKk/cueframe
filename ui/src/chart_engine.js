// Deckavox Dynamic Engineering SVG Chart Engine (Zero external dependencies, 100% strict CSP).
// Features:
//  - Continuous 60/120fps SVG `viewBox` Camera Pan & Zoom directly onto the active curve regime
//  - True live progressive curve redrawing (wavefront growth + sequential node ignition)
//  - Real-time swept area gradient & Ideal-vs-Measured efficiency loss gap polygon shading
//  - Uncluttered HUD telemetry header (zero overlapping boxes inside the plot)

(function () {
  const SVG_NS = "http://www.w3.org/2000/svg";

  const DEFAULT_BAR_ROWS = [
    { label: "Block 128", value: 14.2, unit: "us", isSpike: false },
    { label: "Block 256", value: 21.8, unit: "us", isSpike: false },
    { label: "A100 Block 1024", value: 41.6, unit: "us", isSpike: true },
  ];

  const DEFAULT_SCALING_DATASET = {
    headers: ["gpus", "ideal_tflops", "blocking_allreduce", "overlap_pipelined"],
    rows: [
      { gpus: "1", ideal_tflops: 1.4, blocking_allreduce: 1.4, overlap_pipelined: 1.4 },
      { gpus: "2", ideal_tflops: 2.8, blocking_allreduce: 2.74, overlap_pipelined: 2.77 },
      { gpus: "4", ideal_tflops: 5.6, blocking_allreduce: 5.42, overlap_pipelined: 5.51 },
      { gpus: "8", ideal_tflops: 11.2, blocking_allreduce: 10.65, overlap_pipelined: 10.95 },
      { gpus: "16", ideal_tflops: 22.4, blocking_allreduce: 20.8, overlap_pipelined: 21.7 },
      { gpus: "32", ideal_tflops: 44.8, blocking_allreduce: 31.2, overlap_pipelined: 41.6 },
      { gpus: "64", ideal_tflops: 89.6, blocking_allreduce: 46.8, overlap_pipelined: 80.4 },
      { gpus: "128", ideal_tflops: 179.2, blocking_allreduce: 58.5, overlap_pipelined: 152.8 },
    ],
  };

  function svgEl(tag, attrs) {
    const node = document.createElementNS(SVG_NS, tag);
    if (attrs) {
      Object.keys(attrs).forEach((k) => {
        node.setAttribute(k, String(attrs[k]));
      });
    }
    return node;
  }

  function easeOutQuint(t) {
    return 1 - Math.pow(1 - t, 5);
  }

  function easeInOutCubic(t) {
    return t < 0.5 ? 4 * t * t * t : 1 - Math.pow(-2 * t + 2, 3) / 2;
  }

  function lerp(a, b, t) {
    return a + (b - a) * t;
  }

  function parseCsvTable(csvText) {
    const lines = csvText
      .trim()
      .split(/\r?\n/)
      .map((l) => l.trim())
      .filter((l) => l.length > 0 && !l.startsWith("#"));
    if (lines.length < 2) {
      return null;
    }
    const headers = lines[0].split(",").map((h) => h.trim());
    const rows = [];
    for (let i = 1; i < lines.length; i += 1) {
      const cols = lines[i].split(",").map((c) => c.trim());
      if (cols.length < headers.length) {
        continue;
      }
      const row = {};
      headers.forEach((h, idx) => {
        const raw = cols[idx];
        const num = Number(raw);
        row[h] = idx === 0 ? raw : Number.isFinite(num) ? num : raw;
      });
      rows.push(row);
    }
    return rows.length > 0 ? { headers, rows } : null;
  }

  function parseLegacyBarRows(table) {
    if (!table || table.rows.length === 0) {
      return DEFAULT_BAR_ROWS;
    }
    const h = table.headers;
    const out = [];
    table.rows.forEach((r, idx) => {
      if (h.length >= 4 && typeof r[h[3]] === "number") {
        out.push({
          label: `${r[h[1]]} Block ${r[h[0]]}`,
          value: r[h[3]],
          unit: "us",
          isSpike: idx === table.rows.length - 1,
        });
      } else if (h.length >= 2 && typeof r[h[1]] === "number") {
        out.push({
          label: String(r[h[0]]),
          value: r[h[1]],
          unit: "",
          isSpike: idx === table.rows.length - 1,
        });
      }
    });
    return out.length > 0 ? out : DEFAULT_BAR_ROWS;
  }

  function buildPathD(pts) {
    if (pts.length === 0) {
      return "";
    }
    return pts
      .map((p, i) => `${i === 0 ? "M" : "L"}${p.px.toFixed(2)} ${p.py.toFixed(2)}`)
      .join(" ");
  }

  // Returns cumulative normalized arc-length fractions [0..1] for each vertex in pts,
  // plus a partial sub-polyline sliced cleanly at exact progress in [0..1].
  function computePolylineMetrics(pts) {
    if (pts.length <= 1) {
      return { fractions: [0], totalLen: 0 };
    }
    const cum = [0];
    let total = 0;
    for (let i = 1; i < pts.length; i += 1) {
      total += Math.hypot(pts[i].px - pts[i - 1].px, pts[i].py - pts[i - 1].py);
      cum.push(total);
    }
    const fractions = cum.map((d) => (total > 1e-4 ? d / total : 1));
    return { fractions, totalLen: total };
  }

  function slicePolylineAtProgress(pts, progress) {
    if (pts.length === 0) {
      return { partial: [], tip: { px: 0, py: 0 } };
    }
    if (pts.length === 1 || progress <= 0) {
      return { partial: [pts[0]], tip: pts[0] };
    }
    if (progress >= 1) {
      return { partial: pts.slice(), tip: pts[pts.length - 1] };
    }

    let total = 0;
    const lens = [];
    for (let i = 1; i < pts.length; i += 1) {
      const len = Math.hypot(pts[i].px - pts[i - 1].px, pts[i].py - pts[i - 1].py);
      lens.push(len);
      total += len;
    }
    if (total <= 1e-4) {
      return { partial: pts.slice(), tip: pts[pts.length - 1] };
    }

    const targetDist = progress * total;
    const partial = [pts[0]];
    let acc = 0;
    for (let i = 0; i < lens.length; i += 1) {
      if (acc + lens[i] >= targetDist) {
        const localT = lens[i] > 0 ? (targetDist - acc) / lens[i] : 0;
        const tip = {
          px: lerp(pts[i].px, pts[i + 1].px, localT),
          py: lerp(pts[i].py, pts[i + 1].py, localT),
          idx: pts[i].idx + localT,
        };
        partial.push(tip);
        return { partial, tip };
      }
      acc += lens[i];
      partial.push(pts[i + 1]);
    }
    return { partial, tip: pts[pts.length - 1] };
  }

  // Animated Bar Chart Controller (smooth bar growth + card elevation)
  function createBarChartController(card, el, onTargetClick, fetchCsv) {
    const barsWrap = document.createElement("div");
    barsWrap.className = "chart-bars";
    card.appendChild(barsWrap);

    const primaryTarget = (el.targets || [])[0] || null;
    let barRects = [];
    let currentRows = DEFAULT_BAR_ROWS;
    let currentTargetId = "__init__";
    let barRaf = null;

    function renderBars(rows) {
      currentRows = rows;
      barsWrap.textContent = "";
      barRects = [];
      const maxVal = Math.max(...rows.map((r) => r.value), 1);

      rows.forEach((r, idx) => {
        const rowEl = document.createElement("div");
        rowEl.className = "bar-row";
        if (primaryTarget && (r.isSpike || idx === rows.length - 1)) {
          rowEl.setAttribute("data-target-el", primaryTarget.id);
          rowEl.addEventListener("click", () => onTargetClick(primaryTarget.id));
        }

        const meta = document.createElement("div");
        meta.className = "bar-meta";
        const left = document.createElement("span");
        left.textContent = r.label;
        const right = document.createElement("span");
        right.textContent = r.unit ? `${r.value} ${r.unit}` : String(r.value);
        meta.appendChild(left);
        meta.appendChild(right);

        const svg = svgEl("svg", {
          viewBox: "0 0 1000 12",
          preserveAspectRatio: "none",
          class: "bar-svg",
        });
        svg.appendChild(
          svgEl("rect", { x: 0, y: 0, width: 1000, height: 12, rx: 3, class: "bar-bg-rect" })
        );
        const targetW = Math.max(24, Math.round((r.value / maxVal) * 1000));
        const fg = svgEl("rect", {
          x: 0,
          y: 0,
          width: targetW,
          height: 12,
          rx: 3,
          class: r.isSpike ? "bar-fg-rect is-accent" : "bar-fg-rect",
        });
        svg.appendChild(fg);
        barRects.push({ fg, targetW, isFocusBar: r.isSpike || idx === rows.length - 1 });

        rowEl.appendChild(meta);
        rowEl.appendChild(svg);
        barsWrap.appendChild(rowEl);
      });
    }

    renderBars(currentRows);
    fetchCsv(el.asset_path, (table) => {
      if (table) {
        renderBars(parseLegacyBarRows(table));
      }
    });

    return {
      ownsTarget(tid) {
        return Boolean(tid && (el.targets || []).some((t) => t.id === tid));
      },
      applyTransition(activeTarget) {
        const nextId = activeTarget ? activeTarget.id : null;
        if (nextId === currentTargetId) {
          return;
        }
        currentTargetId = nextId;
        if (barRaf !== null) {
          cancelAnimationFrame(barRaf);
          barRaf = null;
        }
        const belongs = nextId && (el.targets || []).some((t) => t.id === nextId);
        if (!belongs) {
          barRects.forEach((b) => b.fg.setAttribute("width", String(b.targetW)));
          return;
        }
        // Smooth sweep animation on focused spike bar
        const t0 = performance.now();
        const dur = 680;
        const tick = (now) => {
          const p = Math.min(1, (now - t0) / dur);
          const eased = easeOutQuint(p);
          barRects.forEach((b) => {
            if (b.isFocusBar) {
              b.fg.setAttribute("width", String(Math.round(b.targetW * eased)));
            }
          });
          if (p < 1) {
            barRaf = requestAnimationFrame(tick);
          } else {
            barRaf = null;
          }
        };
        barRaf = requestAnimationFrame(tick);
      },
    };
  }

  // Dynamic Scaling Line Chart Controller with SVG Camera Zoom & True Live Wavefront Redrawing
  function createScalingLineChartController(card, el, onTargetClick, fetchCsv) {
    // Clean Top Bar: Legend on Left, Live Telemetry Readout Pill on Right (never overlaps curves!)
    const topHud = document.createElement("div");
    topHud.className = "scaling-hud-bar";

    const legendWrap = document.createElement("div");
    legendWrap.className = "scaling-legend-row";
    topHud.appendChild(legendWrap);

    const metricBadge = document.createElement("div");
    metricBadge.className = "scaling-live-badge mono is-idle";
    metricBadge.textContent = "OVERVIEW · FULL DOMAIN";
    topHud.appendChild(metricBadge);

    card.appendChild(topHud);

    const svgWrap = document.createElement("div");
    svgWrap.className = "scaling-svg-wrap";
    card.appendChild(svgWrap);

    const W = 640;
    const H = 330;
    const PAD_L = 54;
    const PAD_R = 26;
    const PAD_T = 22;
    const PAD_B = 44;
    const PLOT_W = W - PAD_L - PAD_R;
    const PLOT_H = H - PAD_T - PAD_B;
    const FULL_VIEWBOX = { x: 0, y: 0, w: W, h: H };

    let dataset = DEFAULT_SCALING_DATASET;
    let currentViewBox = { ...FULL_VIEWBOX };
    let currentActiveTargetId = null;
    let completedPointsHistory = null; // Preserves 1->16 trace when advancing to 16->128!

    let rafId = null;
    let svgNode = null;
    let baseSeriesLayer = null;
    let idealLineNode = null;
    let liveLayer = null;
    let seriesGeometry = new Map();
    let idealPoints = [];

    function resolveSeriesSpecs(table) {
      const xCol = el.x_column || table.headers[0];
      const idealCol = el.ideal_column || "";
      if (Array.isArray(el.series_columns) && el.series_columns.length > 0) {
        return { xCol, idealCol, specs: el.series_columns };
      }
      const tones = ["accent", "ok", "warn", "muted"];
      const specs = [];
      table.headers.forEach((h) => {
        if (h !== xCol && h !== idealCol) {
          specs.push({
            id: h,
            label: h.replace(/_/g, " "),
            tone: tones[specs.length % tones.length],
          });
        }
      });
      return { xCol, idealCol, specs };
    }

    function setSvgViewBox(vb) {
      currentViewBox = vb;
      if (svgNode) {
        svgNode.setAttribute(
          "viewBox",
          `${vb.x.toFixed(2)} ${vb.y.toFixed(2)} ${vb.w.toFixed(2)} ${vb.h.toFixed(2)}`
        );
      }
    }

    function buildStaticScene() {
      if (rafId !== null) {
        cancelAnimationFrame(rafId);
        rafId = null;
      }
      svgWrap.textContent = "";
      legendWrap.textContent = "";
      seriesGeometry = new Map();
      idealPoints = [];

      const { xCol, idealCol, specs } = resolveSeriesSpecs(dataset);
      const rows = dataset.rows;

      let yMaxRaw = 1;
      rows.forEach((r) => {
        if (idealCol && typeof r[idealCol] === "number") {
          yMaxRaw = Math.max(yMaxRaw, r[idealCol]);
        }
        specs.forEach((sp) => {
          if (typeof r[sp.id] === "number") {
            yMaxRaw = Math.max(yMaxRaw, r[sp.id]);
          }
        });
      });
      const yMax = Math.ceil(yMaxRaw * 1.08);

      // Build clean minimal legend
      if (idealCol) {
        const idSpan = document.createElement("span");
        idSpan.className = "legend-item mono is-ideal";
        idSpan.textContent = "┄ Ideal";
        legendWrap.appendChild(idSpan);
      }
      specs.forEach((sp) => {
        const item = document.createElement("span");
        item.className = `legend-item mono tone-${sp.tone || "accent"}`;
        item.textContent = `● ${sp.label}`;
        legendWrap.appendChild(item);
      });

      svgNode = svgEl("svg", {
        viewBox: `0 0 ${W} ${H}`,
        class: "scaling-svg",
      });

      // Soft SVG gradients for swept area under curves (100% CSP safe declarative SVG <defs>)
      const defs = svgEl("defs");
      const tones = [
        { id: "accent", color: "#38bdf8" },
        { id: "ok", color: "#22c55e" },
        { id: "warn", color: "#f59e0b" },
      ];
      tones.forEach((t) => {
        const grad = svgEl("linearGradient", {
          id: `cf-area-${el.id}-${t.id}`,
          x1: "0",
          y1: "0",
          x2: "0",
          y2: "1",
        });
        grad.appendChild(
          svgEl("stop", { offset: "0%", "stop-color": t.color, "stop-opacity": "0.26" })
        );
        grad.appendChild(
          svgEl("stop", { offset: "100%", "stop-color": t.color, "stop-opacity": "0.02" })
        );
        defs.appendChild(grad);
      });
      svgNode.appendChild(defs);

      const xAt = (idx) =>
        rows.length <= 1 ? PAD_L + PLOT_W / 2 : PAD_L + (idx / (rows.length - 1)) * PLOT_W;
      const yAt = (val) => PAD_T + PLOT_H - Math.max(0, Math.min(1, val / yMax)) * PLOT_H;
      const baselineY = PAD_T + PLOT_H;

      // 1. Clean Cartesian Grid
      const gridG = svgEl("g", { class: "scaling-grid" });
      for (let g = 0; g <= 4; g += 1) {
        const frac = g / 4;
        const gy = baselineY - frac * PLOT_H;
        const gVal = (yMax * frac).toFixed(yMax >= 40 ? 0 : 1);
        gridG.appendChild(
          svgEl("line", {
            x1: PAD_L,
            y1: gy.toFixed(1),
            x2: W - PAD_R,
            y2: gy.toFixed(1),
            class: g === 0 ? "axis-baseline" : "grid-line",
          })
        );
        const yTxt = svgEl("text", {
          x: PAD_L - 8,
          y: (gy + 3.5).toFixed(1),
          "text-anchor": "end",
          class: "axis-tick-text",
        });
        yTxt.textContent = gVal;
        gridG.appendChild(yTxt);
      }

      rows.forEach((r, idx) => {
        const gx = xAt(idx);
        const xv = String(r[xCol]);
        gridG.appendChild(
          svgEl("line", {
            x1: gx.toFixed(1),
            y1: baselineY,
            x2: gx.toFixed(1),
            y2: baselineY + 4,
            class: "axis-baseline",
          })
        );
        const xTxt = svgEl("text", {
          x: gx.toFixed(1),
          y: baselineY + 18,
          "text-anchor": "middle",
          class: "axis-tick-text",
        });
        xTxt.textContent = xv;
        gridG.appendChild(xTxt);
      });

      if (el.x_label) {
        const xl = svgEl("text", {
          x: PAD_L + PLOT_W / 2,
          y: H - 6,
          "text-anchor": "middle",
          class: "axis-caption-text",
        });
        xl.textContent = el.x_label;
        gridG.appendChild(xl);
      }
      if (el.y_label) {
        const yl = svgEl("text", {
          x: 13,
          y: PAD_T + PLOT_H / 2,
          "text-anchor": "middle",
          transform: `rotate(-90 13 ${PAD_T + PLOT_H / 2})`,
          class: "axis-caption-text",
        });
        yl.textContent = el.y_label;
        gridG.appendChild(yl);
      }
      svgNode.appendChild(gridG);

      // 2. Dashed Linear Ideal Reference Line
      if (idealCol) {
        rows.forEach((r, idx) => {
          const v = Number(r[idealCol]);
          if (Number.isFinite(v)) {
            idealPoints.push({
              idx,
              xKey: String(r[xCol]),
              val: v,
              px: xAt(idx),
              py: yAt(v),
            });
          }
        });
        if (idealPoints.length >= 2) {
          idealLineNode = svgEl("path", {
            d: buildPathD(idealPoints),
            class: "scaling-ideal-line",
          });
          svgNode.appendChild(idealLineNode);
        }
      }

      // 3. Base Series Layer (clear in Overview; fades to faint blueprint track during active trace!)
      baseSeriesLayer = svgEl("g", { class: "scaling-series-layer" });
      specs.forEach((sp) => {
        const pts = [];
        rows.forEach((r, idx) => {
          const v = Number(r[sp.id]);
          if (Number.isFinite(v)) {
            pts.push({
              idx,
              xKey: String(r[xCol]),
              val: v,
              px: xAt(idx),
              py: yAt(v),
              baselineY,
            });
          }
        });
        seriesGeometry.set(sp.id, { spec: sp, points: pts });

        const g = svgEl("g", {
          class: `scaling-series-group tone-${sp.tone || "accent"}`,
          "data-series-id": sp.id,
        });
        if (pts.length >= 2) {
          g.appendChild(
            svgEl("path", {
              d: buildPathD(pts),
              class: "scaling-base-path",
            })
          );
        }
        pts.forEach((pt) => {
          g.appendChild(
            svgEl("circle", {
              cx: pt.px.toFixed(1),
              cy: pt.py.toFixed(1),
              r: "3.5",
              class: "scaling-node",
            })
          );
        });
        baseSeriesLayer.appendChild(g);
      });
      svgNode.appendChild(baseSeriesLayer);

      // 4. Live Dynamic Wavefront & Shading Layer
      liveLayer = svgEl("g", { class: "scaling-dynamic-overlay" });
      svgNode.appendChild(liveLayer);

      svgWrap.appendChild(svgNode);
      currentViewBox = { ...FULL_VIEWBOX };
    }

    // Computes zoomed SVG camera viewBox directly honoring `requestedZoom` (1.0x..2.8x)!
    function computeTargetCameraViewBox(segmentPts, action, idealSlice, requestedZoom) {
      if (!segmentPts || segmentPts.length === 0) {
        return { ...FULL_VIEWBOX };
      }

      const zReq = Number(requestedZoom);
      const hasExplicitZoom = Number.isFinite(zReq) && zReq >= 1.0;

      // In isolate_series, stay wide by default so the full multi-curve comparison is clear,
      // unless the user explicitly sets ZOOM > 1.25.
      if (action === "isolate_series" && (!hasExplicitZoom || zReq <= 1.25)) {
        return { ...FULL_VIEWBOX };
      }
      if (hasExplicitZoom && zReq <= 1.02) {
        return { ...FULL_VIEWBOX };
      }

      let minX = Infinity;
      let maxX = -Infinity;
      let minY = Infinity;
      let maxY = -Infinity;

      const includePt = (p) => {
        minX = Math.min(minX, p.px);
        maxX = Math.max(maxX, p.px);
        minY = Math.min(minY, p.py);
        maxY = Math.max(maxY, p.py);
      };

      segmentPts.forEach(includePt);
      if (action === "callout_delta" && idealSlice && idealSlice.length > 0) {
        idealSlice.forEach(includePt);
      }
      const axisBottom = PAD_T + PLOT_H + 24;
      maxY = Math.max(maxY, axisBottom);

      const cx = (minX + maxX) / 2;
      const cy = (minY + maxY) / 2;

      const aspect = W / H;
      let vw;
      if (hasExplicitZoom && zReq > 1.02) {
        vw = W / Math.min(2.8, zReq);
      } else {
        const spanW = Math.max(150, maxX - minX) + 96;
        const spanH = Math.max(115, maxY - minY) + 46;
        vw = Math.max(spanW, spanH * aspect);
        vw = Math.max(W * 0.42, Math.min(W, vw));
      }
      const vh = vw / aspect;
      const vx = Math.max(0, Math.min(W - vw, cx - vw / 2));
      const vy = Math.max(0, Math.min(H - vh, cy - vh / 2));

      return { x: vx, y: vy, w: vw, h: vh };
    }

    function computeHudSummary(target, seriesEntry, focusPt) {
      if (!focusPt) {
        return { text: target.label.toUpperCase(), tone: "accent" };
      }
      const tr = target.transition || {};
      const idealPt = idealPoints.find((p) => p.xKey === focusPt.xKey);

      if (tr.action === "callout_delta" && idealPt && idealPt.val > 0) {
        const eff = (focusPt.val / idealPt.val) * 100;
        const drop = 100 - eff;
        return {
          text: `KNEE @ ${focusPt.xKey} GPUs · ${eff.toFixed(1)}% EFF (-${drop.toFixed(1)}% LOSS)`,
          tone: "warn",
        };
      }

      let baselineVal = null;
      seriesGeometry.forEach((entry, sid) => {
        if (sid !== seriesEntry.spec.id) {
          const otherPt = entry.points.find((p) => p.xKey === focusPt.xKey);
          if (otherPt && otherPt.val > 0) {
            baselineVal = baselineVal === null ? otherPt.val : Math.min(baselineVal, otherPt.val);
          }
        }
      });

      if (tr.action === "isolate_series" && baselineVal !== null && focusPt.val > baselineVal) {
        const gain = focusPt.val / baselineVal;
        return {
          text: `${seriesEntry.spec.label.toUpperCase()} · ${gain.toFixed(2)}x GAIN @ ${focusPt.xKey}`,
          tone: "ok",
        };
      }

      if (idealPt && idealPt.val > 0) {
        const eff = (focusPt.val / idealPt.val) * 100;
        const rangeLabel = Array.isArray(tr.x_range)
          ? `${tr.x_range[0]} -> ${tr.x_range[1]}`
          : focusPt.xKey;
        return {
          text: `FLOW ${rangeLabel} · ${eff.toFixed(1)}% LINEAR SCALING`,
          tone: "accent",
        };
      }

      return {
        text: `${target.label.toUpperCase()} · ${focusPt.val.toFixed(1)}`,
        tone: "accent",
      };
    }

    function animateResetToOverview() {
      if (rafId !== null) {
        cancelAnimationFrame(rafId);
        rafId = null;
      }
      liveLayer.textContent = "";
      completedPointsHistory = null;
      if (baseSeriesLayer) {
        baseSeriesLayer.classList.remove("is-blueprint-mode");
      }
      metricBadge.className = "scaling-live-badge mono is-idle";
      metricBadge.textContent = "OVERVIEW · FULL DOMAIN";

      const startVB = { ...currentViewBox };
      const t0 = performance.now();
      const dur = 620;

      const step = (now) => {
        const p = Math.min(1, (now - t0) / dur);
        const ez = easeOutQuint(p);
        setSvgViewBox({
          x: lerp(startVB.x, FULL_VIEWBOX.x, ez),
          y: lerp(startVB.y, FULL_VIEWBOX.y, ez),
          w: lerp(startVB.w, FULL_VIEWBOX.w, ez),
          h: lerp(startVB.h, FULL_VIEWBOX.h, ez),
        });
        if (p < 1) {
          rafId = requestAnimationFrame(step);
        } else {
          rafId = null;
        }
      };
      rafId = requestAnimationFrame(step);
    }

    function buildTargetSig(t) {
      if (!t) {
        return null;
      }
      const tr = t.transition || {};
      const xr = Array.isArray(tr.x_range) ? tr.x_range.join("-") : "";
      return `${t.id}|${tr.action}|${tr.zoom || ""}|${tr.series || ""}|${xr}|${tr.callout_x || ""}`;
    }

    function applyTransition(activeTarget) {
      if (!svgNode || !liveLayer) {
        return;
      }
      const belongs =
        activeTarget && (el.targets || []).some((t) => t.id === activeTarget.id);
      const nextSig = belongs ? buildTargetSig(activeTarget) : null;

      // IDEMPOTENCY GUARD: never restart on 120ms status ticks, DO replay when user edits ZOOM/EFFECT!
      if (nextSig === currentActiveTargetId) {
        return;
      }
      currentActiveTargetId = nextSig;

      if (!belongs) {
        animateResetToOverview();
        return;
      }

      if (rafId !== null) {
        cancelAnimationFrame(rafId);
        rafId = null;
      }
      liveLayer.textContent = "";

      // Put static base curves into subtle blueprint track mode so the live redraw truly shines!
      if (baseSeriesLayer) {
        baseSeriesLayer.classList.add("is-blueprint-mode");
      }

      const tr = activeTarget.transition || {};
      const firstSid = seriesGeometry.keys().next().value;
      const targetSid = tr.series && seriesGeometry.has(tr.series) ? tr.series : firstSid;
      const seriesEntry = seriesGeometry.get(targetSid);
      if (!seriesEntry || seriesEntry.points.length < 2) {
        return;
      }

      const pts = seriesEntry.points;
      let startIdx = 0;
      let endIdx = pts.length - 1;
      if (Array.isArray(tr.x_range) && tr.x_range.length === 2) {
        const i0 = pts.findIndex((p) => p.xKey === String(tr.x_range[0]));
        const i1 = pts.findIndex((p) => p.xKey === String(tr.x_range[1]));
        if (i0 >= 0 && i1 > i0) {
          startIdx = i0;
          endIdx = i1;
        }
      }

      const segmentPts = pts.slice(startIdx, endIdx + 1);
      const idealSlice =
        idealPoints.length === pts.length ? idealPoints.slice(startIdx, endIdx + 1) : [];
      const tone =
        tr.action === "callout_delta" ? "warn" : seriesEntry.spec.tone || "accent";

      // If advancing sequentially along the same curve (e.g. 1->16 followed by 16->128),
      // keep the earlier 0..startIdx portion drawn subtly so the story feels continuous!
      if (startIdx > 0) {
        const priorPts = pts.slice(0, startIdx + 1);
        liveLayer.appendChild(
          svgEl("path", {
            d: buildPathD(priorPts),
            class: "scaling-prior-history-path",
          })
        );
      }
      completedPointsHistory = segmentPts;

      // Update clean HUD pill in top bar
      let focusPt = segmentPts[segmentPts.length - 1];
      if (tr.callout_x) {
        const foundPt = pts.find((p) => p.xKey === String(tr.callout_x));
        if (foundPt) {
          focusPt = foundPt;
        }
      }
      const hud = computeHudSummary(activeTarget, seriesEntry, focusPt);
      metricBadge.className = `scaling-live-badge mono tone-${hud.tone}`;
      metricBadge.textContent = hud.text;

      // Create dynamic SVG primitives animated continuously every frame
      const areaPolygon = svgEl("polygon", {
        points: "",
        fill:
          tr.action === "callout_delta" && idealSlice.length === segmentPts.length
            ? `url(#cf-area-${el.id}-warn)`
            : `url(#cf-area-${el.id}-${tone})`,
        class: "scaling-swept-area",
      });
      liveLayer.appendChild(areaPolygon);

      const glowPath = svgEl("path", {
        d: "",
        class: `scaling-wave-glow tone-${tone}`,
      });
      const wavePath = svgEl("path", {
        d: "",
        class: `scaling-wave-line tone-${tone}`,
      });
      liveLayer.appendChild(glowPath);
      liveLayer.appendChild(wavePath);

      // Pre-build vertex pop nodes + clean value labels that ignite sequentially as wavefront passes!
      const { fractions } = computePolylineMetrics(segmentPts);
      const nodeItems = segmentPts.map((pt, i) => {
        const g = svgEl("g", {
          class: `scaling-pop-vertex tone-${tone}`,
          opacity: "0",
        });
        g.appendChild(
          svgEl("circle", {
            cx: pt.px.toFixed(1),
            cy: pt.py.toFixed(1),
            r: pt.xKey === focusPt.xKey ? "5.5" : "4.2",
            class: "pop-circle",
          })
        );

        // Show crisp value tag on key vertices (first, last, or callout_x knee) without clutter!
        const isKeyLabel =
          i === segmentPts.length - 1 ||
          pt.xKey === focusPt.xKey ||
          (segmentPts.length <= 5 && i > 0);
        if (isKeyLabel) {
          const lbl = svgEl("text", {
            x: pt.px.toFixed(1),
            y: (pt.py - 11).toFixed(1),
            "text-anchor": i === segmentPts.length - 1 ? "end" : "middle",
            class: "pop-val-label",
          });
          lbl.textContent = pt.val.toFixed(1);
          g.appendChild(lbl);
        }
        liveLayer.appendChild(g);
        return { node: g, triggerT: fractions[i] };
      });

      // Leading-edge luminous wavefront beacon (outer pulse + inner core)
      const beaconHalo = svgEl("circle", {
        cx: segmentPts[0].px.toFixed(1),
        cy: segmentPts[0].py.toFixed(1),
        r: "11",
        class: `scaling-beacon-halo tone-${tone}`,
      });
      const beaconCore = svgEl("circle", {
        cx: segmentPts[0].px.toFixed(1),
        cy: segmentPts[0].py.toFixed(1),
        r: "5",
        class: `scaling-beacon-core tone-${tone}`,
      });
      liveLayer.appendChild(beaconHalo);
      liveLayer.appendChild(beaconCore);

      // Distinct effect visuals:
      //  - callout_delta: amber laser line + concentric target ring on the exact knee vertex
      //  - isolate_series: vertical comparison speedup bracket (↕ Nx GAIN) vs baseline series!
      let kneeLaser = null;
      let kneeRing = null;
      if (tr.action === "callout_delta" && focusPt) {
        kneeLaser = svgEl("line", {
          x1: focusPt.px.toFixed(1),
          y1: PAD_T,
          x2: focusPt.px.toFixed(1),
          y2: PAD_T + PLOT_H,
          opacity: "0",
          class: "knee-laser-line",
        });
        kneeRing = svgEl("circle", {
          cx: focusPt.px.toFixed(1),
          cy: focusPt.py.toFixed(1),
          r: "14",
          opacity: "0",
          class: "knee-target-ring",
        });
        liveLayer.appendChild(kneeLaser);
        liveLayer.appendChild(kneeRing);
      }

      let gainBracketG = null;
      if (tr.action === "isolate_series" && focusPt) {
        let baselinePt = null;
        seriesGeometry.forEach((entry, sid) => {
          if (sid !== targetSid) {
            const other = entry.points.find((p) => p.xKey === focusPt.xKey);
            if (other && (!baselinePt || other.val < baselinePt.val)) {
              baselinePt = other;
            }
          }
        });
        if (baselinePt && baselinePt.val > 0 && focusPt.val > baselinePt.val) {
          gainBracketG = svgEl("g", { class: "gain-bracket-group", opacity: "0" });
          const gx = focusPt.px - 16;
          gainBracketG.appendChild(
            svgEl("line", {
              x1: gx.toFixed(1),
              y1: focusPt.py.toFixed(1),
              x2: gx.toFixed(1),
              y2: baselinePt.py.toFixed(1),
              class: "gain-bracket-line",
            })
          );
          gainBracketG.appendChild(
            svgEl("line", {
              x1: (gx - 5).toFixed(1),
              y1: focusPt.py.toFixed(1),
              x2: (gx + 5).toFixed(1),
              y2: focusPt.py.toFixed(1),
              class: "gain-bracket-line",
            })
          );
          gainBracketG.appendChild(
            svgEl("line", {
              x1: (gx - 5).toFixed(1),
              y1: baselinePt.py.toFixed(1),
              x2: (gx + 5).toFixed(1),
              y2: baselinePt.py.toFixed(1),
              class: "gain-bracket-line",
            })
          );
          const ratio = (focusPt.val / baselinePt.val).toFixed(2);
          const midY = (focusPt.py + baselinePt.py) / 2;
          const lbl = svgEl("text", {
            x: (gx - 8).toFixed(1),
            y: (midY + 4).toFixed(1),
            "text-anchor": "end",
            class: "gain-bracket-text",
          });
          lbl.textContent = `${ratio}x`;
          gainBracketG.appendChild(lbl);
          liveLayer.appendChild(gainBracketG);
        }
      }

      // Compute camera target viewBox directly respecting ZOOM (1.0x..2.8x)
      const startVB = { ...currentViewBox };
      const targetVB = computeTargetCameraViewBox(segmentPts, tr.action, idealSlice, tr.zoom);

      const cameraDur = 780;
      const drawDur = Math.max(950, Math.min(1650, (Number(tr.duration_ms) || 500) * 2.35));
      const totalDur = Math.max(cameraDur, drawDur);
      const t0 = performance.now();
      const baselineY = PAD_T + PLOT_H;

      const tick = (now) => {
        const elapsed = now - t0;

        // 1. Smooth SVG Camera Pan & Zoom interpolation
        const camP = Math.min(1, elapsed / cameraDur);
        const camEz = easeOutQuint(camP);
        setSvgViewBox({
          x: lerp(startVB.x, targetVB.x, camEz),
          y: lerp(startVB.y, targetVB.y, camEz),
          w: lerp(startVB.w, targetVB.w, camEz),
          h: lerp(startVB.h, targetVB.h, camEz),
        });

        // 2. Smooth Progressive Wavefront Curve Redrawing
        const drawP = Math.min(1, elapsed / drawDur);
        const drawEz = easeInOutCubic(drawP);
        const { partial, tip } = slicePolylineAtProgress(segmentPts, drawEz);
        const dStr = buildPathD(partial);
        glowPath.setAttribute("d", dStr);
        wavePath.setAttribute("d", dStr);

        beaconHalo.setAttribute("cx", tip.px.toFixed(2));
        beaconHalo.setAttribute("cy", tip.py.toFixed(2));
        beaconCore.setAttribute("cx", tip.px.toFixed(2));
        beaconCore.setAttribute("cy", tip.py.toFixed(2));

        // 3. Swept Area Polygon (Loss Gap vs Ideal on callout_delta; Area under Curve on trace_segment;
        //    clean curve-only on isolate_series so the comparison bracket stands out!)
        if (partial.length >= 2 && tr.action !== "isolate_series") {
          if (tr.action === "callout_delta" && idealSlice.length === segmentPts.length) {
            const idealSliced = slicePolylineAtProgress(idealSlice, drawEz).partial;
            const polyPts = partial
              .map((p) => `${p.px.toFixed(1)},${p.py.toFixed(1)}`)
              .concat(
                idealSliced
                  .slice()
                  .reverse()
                  .map((p) => `${p.px.toFixed(1)},${p.py.toFixed(1)}`)
              )
              .join(" ");
            areaPolygon.setAttribute("points", polyPts);
          } else {
            const firstP = partial[0];
            const lastP = partial[partial.length - 1];
            const polyPts =
              `${firstP.px.toFixed(1)},${baselineY.toFixed(1)} ` +
              partial.map((p) => `${p.px.toFixed(1)},${p.py.toFixed(1)}`).join(" ") +
              ` ${lastP.px.toFixed(1)},${baselineY.toFixed(1)}`;
            areaPolygon.setAttribute("points", polyPts);
          }
        }

        // 4. Sequential Vertex Ignition & Knee Laser / Speedup Bracket Reveal
        nodeItems.forEach((item) => {
          if (drawEz >= item.triggerT - 0.015) {
            const localFade = Math.min(1, (drawEz - (item.triggerT - 0.015)) / 0.12);
            item.node.setAttribute("opacity", localFade.toFixed(2));
          }
        });
        if (kneeLaser && kneeRing && drawEz > 0.52) {
          const a = Math.min(1, (drawEz - 0.52) / 0.25);
          kneeLaser.setAttribute("opacity", a.toFixed(2));
          kneeRing.setAttribute("opacity", a.toFixed(2));
        }
        if (gainBracketG && drawEz > 0.72) {
          const a = Math.min(1, (drawEz - 0.72) / 0.24);
          gainBracketG.setAttribute("opacity", a.toFixed(2));
        }

        if (elapsed < totalDur) {
          rafId = requestAnimationFrame(tick);
        } else {
          rafId = null;
        }
      };

      rafId = requestAnimationFrame(tick);
    }

    buildStaticScene();
    fetchCsv(el.asset_path, (table) => {
      if (table) {
        dataset = table;
        const prevId = currentActiveTargetId;
        currentActiveTargetId = null;
        buildStaticScene();
        if (prevId) {
          const activeObj = (el.targets || []).find((t) => t.id === prevId);
          if (activeObj) {
            applyTransition(activeObj);
          }
        }
      }
    });

    return {
      ownsTarget(tid) {
        return Boolean(tid && (el.targets || []).some((t) => t.id === tid));
      },
      applyTransition,
    };
  }

  window.DeckavoxChartEngine = {
    parseCsvTable,
    buildChartElement(el, options) {
      const card = document.createElement("div");
      card.className = "chart-card";
      card.setAttribute("data-element-card", el.id);

      const tag = document.createElement("div");
      tag.className = "card-tag";
      tag.textContent =
        el.chart_kind === "line_scaling"
          ? `SCALING TELEMETRY · ${el.asset_path || "LIVE"}`
          : el.asset_path
            ? `BENCHMARK · ${el.asset_path}`
            : "DYNAMIC METRICS";
      card.appendChild(tag);

      const controller =
        el.chart_kind === "line_scaling"
          ? createScalingLineChartController(
              card,
              el,
              options.onTargetClick,
              options.fetchCsvTable
            )
          : createBarChartController(
              card,
              el,
              options.onTargetClick,
              options.fetchCsvTable
            );

      return { card, controller };
    },
  };
})();
