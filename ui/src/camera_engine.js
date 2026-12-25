// Cueframe GPU Camera Pan & Zoom + Spotlight Mask + Hardware Dataflow Path Engine (100% strict CSP).
// Uses isolated single-page PNG renders (/deck-pdf-page?asset=...&page=N) so every slide displays
// strictly ONE page as a native GPU texture with silky 120fps Web Animations API zoom & pan.

(function () {
  const SVG_NS = "http://www.w3.org/2000/svg";
  const STAGE_W = 1000;
  const STAGE_H = 562;

  function svgEl(tag, attrs) {
    const node = document.createElementNS(SVG_NS, tag);
    if (attrs) {
      Object.keys(attrs).forEach((k) => {
        node.setAttribute(k, String(attrs[k]));
      });
    }
    return node;
  }

  function clamp(val, lo, hi) {
    return Math.max(lo, Math.min(hi, val));
  }

  function easeInOutCubic(t) {
    return t < 0.5 ? 4 * t * t * t : 1 - Math.pow(-2 * t + 2, 3) / 2;
  }

  const OVERVIEW_CAM = { tx: 0, ty: 0, z: 1 };

  function computeClampedCameraState(region, requestedZoom) {
    if (!region) {
      return OVERVIEW_CAM;
    }
    const z = clamp(Number(requestedZoom) || 1.6, 1.0, 2.8);
    if (z <= 1.01) {
      return OVERVIEW_CAM;
    }
    const cx = region.x + region.w / 2;
    const cy = region.y + region.h / 2;
    const tx = clamp(0.5 - cx * z, 1 - z, 0) * 100;
    const ty = clamp(0.5 - cy * z, 1 - z, 0) * 100;
    return { tx, ty, z };
  }

  function formatCameraState(st) {
    return `translate3d(${st.tx.toFixed(2)}%, ${st.ty.toFixed(2)}%, 0) scale(${st.z.toFixed(3)})`;
  }

  function buildEvenOddSpotlightD(regions, padPx = 14) {
    const outer = `M 0 0 H ${STAGE_W} V ${STAGE_H} H 0 Z`;
    if (!Array.isArray(regions) || regions.length === 0) {
      return outer;
    }
    const parts = [outer];
    for (let i = 0; i < regions.length; i += 1) {
      const r = regions[i];
      if (!r) continue;
      const x = clamp(r.x * STAGE_W - padPx, 0, STAGE_W - 2);
      const y = clamp(r.y * STAGE_H - padPx, 0, STAGE_H - 2);
      const w = clamp(r.w * STAGE_W + padPx * 2, 2, STAGE_W - x);
      const h = clamp(r.h * STAGE_H + padPx * 2, 2, STAGE_H - y);
      const rad = Math.min(14, w / 2, h / 2);
      parts.push(
        `M ${(x + rad).toFixed(1)} ${y.toFixed(1)}` +
          ` H ${(x + w - rad).toFixed(1)}` +
          ` A ${rad.toFixed(1)} ${rad.toFixed(1)} 0 0 1 ${(x + w).toFixed(1)} ${(y + rad).toFixed(1)}` +
          ` V ${(y + h - rad).toFixed(1)}` +
          ` A ${rad.toFixed(1)} ${rad.toFixed(1)} 0 0 1 ${(x + w - rad).toFixed(1)} ${(y + h).toFixed(1)}` +
          ` H ${(x + rad).toFixed(1)}` +
          ` A ${rad.toFixed(1)} ${rad.toFixed(1)} 0 0 1 ${x.toFixed(1)} ${(y + h - rad).toFixed(1)}` +
          ` V ${(y + rad).toFixed(1)}` +
          ` A ${rad.toFixed(1)} ${rad.toFixed(1)} 0 0 1 ${(x + rad).toFixed(1)} ${y.toFixed(1)} Z`
      );
    }
    return parts.join(" ");
  }

  function buildPathD(pts) {
    if (pts.length === 0) {
      return "";
    }
    return pts
      .map((p, i) => `${i === 0 ? "M" : "L"}${p.px.toFixed(1)} ${p.py.toFixed(1)}`)
      .join(" ");
  }

  function sliceWaypointsAtProgress(pts, progress) {
    if (pts.length === 0) {
      return { partial: [], tip: { px: 0, py: 0 }, fractions: [] };
    }
    let total = 0;
    const cum = [0];
    const lens = [];
    for (let i = 1; i < pts.length; i += 1) {
      const len = Math.hypot(pts[i].px - pts[i - 1].px, pts[i].py - pts[i - 1].py);
      lens.push(len);
      total += len;
      cum.push(total);
    }
    const fractions = cum.map((c) => (total > 1e-4 ? c / total : 1));
    if (pts.length === 1 || progress <= 0) {
      return { partial: [pts[0]], tip: pts[0], fractions };
    }
    if (progress >= 1 || total <= 1e-4) {
      return { partial: pts.slice(), tip: pts[pts.length - 1], fractions };
    }
    const target = progress * total;
    const partial = [pts[0]];
    let acc = 0;
    for (let i = 0; i < lens.length; i += 1) {
      if (acc + lens[i] >= target) {
        const t = lens[i] > 0 ? (target - acc) / lens[i] : 0;
        const tip = {
          px: pts[i].px + (pts[i + 1].px - pts[i].px) * t,
          py: pts[i].py + (pts[i + 1].py - pts[i].py) * t,
        };
        partial.push(tip);
        return { partial, tip, fractions };
      }
      acc += lens[i];
      partial.push(pts[i + 1]);
    }
    return { partial, tip: pts[pts.length - 1], fractions };
  }

  function transitionSignature(t) {
    if (!t) {
      return "overview";
    }
    const tr = t.transition || {};
    const reg = tr.region ? `${tr.region.x},${tr.region.y},${tr.region.w},${tr.region.h}` : "";
    const regs = Array.isArray(tr.regions) ? JSON.stringify(tr.regions) : "";
    const wps = Array.isArray(tr.waypoints) ? JSON.stringify(tr.waypoints) : "";
    const xr = Array.isArray(tr.x_range) ? tr.x_range.join("..") : "";
    const sb = Array.isArray(tr.selected_bars) ? tr.selected_bars.join(",") : "";
    return `${t.id}|${tr.action}|${tr.chart_id || ""}|${tr.zoom || 1}|${tr.duration_ms || ""}|${tr.dim_opacity ?? ""}|${
      tr.feather ?? ""
    }|${tr.accent_color || ""}|${tr.mask_color || ""}|${tr.caption || ""}|${
      tr.threshold_y ?? ""
    }|${reg}|${regs}|${wps}|${xr}|${sb}|${tr.callout_x || ""}`;
  }

  window.CueframeCameraEngine = {
    buildPdfStageElement(el, options) {
      const card = document.createElement("div");
      card.className = "pdf-card";
      card.setAttribute("data-element-card", el.id);

      const pageNum = Math.max(1, Number(el.page) || 1);
      const tag = document.createElement("div");
      tag.className = "card-tag";
      tag.textContent = el.asset_path
        ? `SLIDE STAGE · ${el.asset_path} (P.${pageNum})`
        : "DIAGRAM STAGE";
      card.appendChild(tag);

      const stageWrap = document.createElement("div");
      stageWrap.className = "pdf-stage-wrap";

      const cameraRig = document.createElement("div");
      cameraRig.className = "pdf-camera-rig";

      let rasterImgEl = null;
      let hiResCanvas = null;
      let sampleCanvas = null;
      let sampleCtx = null;

      if (el.asset_path) {
        if (options.isConnected) {
          // Unsampled 4K Metal-backed <canvas> eliminates WebKit's <img> subsampling blur on 2x+ zooms!
          const canvas = document.createElement("canvas");
          canvas.className = "pdf-embed-canvas is-hidden";
          hiResCanvas = canvas;

          const img = document.createElement("img");
          img.className = "pdf-embed is-raster";
          img.setAttribute("alt", el.asset_path);
          const revQ = options.assetRev ? `&rev=${encodeURIComponent(String(options.assetRev))}` : "";
          const srcUrl = `/deck-pdf-page?asset=${encodeURIComponent(el.asset_path)}&page=${pageNum}${revQ}`;
          const paintTo4kCanvas = () => {
            if (!hiResCanvas || img.naturalWidth <= 0 || img.naturalHeight <= 0) return;
            cameraRig.classList.toggle("is-ratio-4x3", img.naturalWidth / img.naturalHeight < 1.5);
            hiResCanvas.width = img.naturalWidth;
            hiResCanvas.height = img.naturalHeight;
            const c2d = hiResCanvas.getContext("2d", { alpha: false });
            if (c2d) {
              c2d.imageSmoothingEnabled = true;
              c2d.imageSmoothingQuality = "high";
              c2d.drawImage(img, 0, 0, img.naturalWidth, img.naturalHeight);
              hiResCanvas.classList.remove("is-hidden");
              img.classList.add("is-hidden");
            }
          };
          img.addEventListener("load", paintTo4kCanvas);
          img.setAttribute("src", srcUrl);
          rasterImgEl = img;
          cameraRig.appendChild(img);
          cameraRig.appendChild(canvas);
          if (img.complete && img.naturalWidth > 0) {
            paintTo4kCanvas();
          }
        } else {
          cameraRig.classList.add("is-fallback-obj");
          const obj = document.createElement("object");
          obj.setAttribute("type", "application/pdf");
          obj.setAttribute(
            "data",
            `../examples/${el.asset_path}#page=${pageNum}&toolbar=0&navpanes=0&scrollbar=0&view=Fit`
          );
          obj.className = "pdf-embed";
          cameraRig.appendChild(obj);
        }
      }

      const svg = svgEl("svg", {
        viewBox: `0 0 ${STAGE_W} ${STAGE_H}`,
        preserveAspectRatio: "none",
        class: "hotspot-overlay-svg",
      });

      const defs = svgEl("defs");

      const marker = svgEl("marker", {
        id: `cf-flow-arrow-${el.id}`,
        viewBox: "0 0 10 10",
        refX: "8",
        refY: "5",
        markerWidth: "7",
        markerHeight: "7",
        orient: "auto-start-reverse",
      });
      marker.appendChild(svgEl("path", { d: "M 0 1 L 10 5 L 0 9 z", class: "flow-arrow-head" }));
      defs.appendChild(marker);
      svg.appendChild(defs);

      function easeOutCubic(t) {
        return 1 - Math.pow(1 - t, 3);
      }

      function formatChartVal(v) {
        const num = Number(v);
        if (!Number.isFinite(num)) return "";
        if (Math.abs(num) >= 1000) return Math.round(num).toLocaleString("en-US");
        if (Math.abs(num - Math.round(num)) < 0.05) return String(Math.round(num));
        return num.toFixed(1);
      }

      // In-Place Original-Slide Animated Chart Layer(s) — supports multiple charts on the SAME slide!
      // Pixel-locked to measured PDF plot_region: leaves original PowerPoint text 100% untouched.
      const inlineChartsList =
        Array.isArray(el.inline_charts) && el.inline_charts.length > 0
          ? el.inline_charts
          : el.inline_chart
            ? [el.inline_chart]
            : [];
      const inlineChartCtrls = [];
      inlineChartsList.forEach((ic, icIdx) => {
        if (!ic || !ic.region || !Array.isArray(ic.values)) {
          return;
        }
        const chartId = ic.chart_id || `chart-${icIdx + 1}`;
        const reg = ic.region;
        const hasMeasuredPlot = Boolean(ic.plot_region && ic.plot_region.w > 0.05 && ic.plot_region.h > 0.05);

        const bx = reg.x * STAGE_W;
        const by = reg.y * STAGE_H;
        const bw = reg.w * STAGE_W;
        const bh = reg.h * STAGE_H;

        let plotX;
        let plotY;
        let plotW;
        let plotH;
        const gChart = svgEl("g", { class: "inline-chart-layer" });

        if (hasMeasuredPlot) {
          // Exact pixel-measured plot area directly from the rendered slide:
          // mask ONLY the interior plot area so ALL original text around the chart stays untouched!
          plotX = ic.plot_region.x * STAGE_W;
          plotY = ic.plot_region.y * STAGE_H;
          plotW = ic.plot_region.w * STAGE_W;
          plotH = ic.plot_region.h * STAGE_H;
          gChart.appendChild(
            svgEl("rect", {
              x: (plotX + 0.5).toFixed(1),
              y: (plotY - 1.5).toFixed(1),
              width: (plotW + 1).toFixed(1),
              height: (plotH + 1.5).toFixed(1),
              fill: ic.bg_color || "#FFFDF8",
            })
          );
        } else {
          // Fallback if plot_region wasn't measured
          const topInset = Math.min(13, Math.max(8, bh * 0.045));
          gChart.appendChild(
            svgEl("rect", {
              x: (bx - 1).toFixed(1),
              y: (by + topInset).toFixed(1),
              width: (bw + 2).toFixed(1),
              height: Math.max(20, bh - topInset).toFixed(1),
              fill: ic.bg_color || "#FFFDF8",
            })
          );
          const padL = Math.max(36, Math.min(54, bw * 0.085));
          plotX = bx + padL;
          plotY = by + topInset + 7;
          plotW = Math.max(40, bw - padL - 10);
          plotH = Math.max(40, bh - (topInset + 7) - 22);
        }

        const yMin = Number(ic.y_min) || 0;
        const yMax = Math.max(yMin + 1, Number(ic.y_max) || Math.max(...ic.values, 1));
        const major = Number(ic.major_unit) > 0 ? Number(ic.major_unit) : (yMax - yMin) / 4;
        const cats = ic.categories || ic.values.map((_, i) => String(i + 1));
        const vals = ic.values.map((v) => Number(v) || 0);
        const cols = ic.colors || vals.map(() => ic.default_color || "#EAB308");
        const gridStroke = ic.grid_color || "#DBD3C2";
        const axisFill = ic.axis_color || "#55524B";

        // Redraw matching horizontal gridlines cleanly inside the plot area
        const tickCount = Math.min(8, Math.max(2, Math.round((yMax - yMin) / major)));
        for (let t = 0; t <= tickCount; t += 1) {
          const val = yMin + t * ((yMax - yMin) / tickCount);
          const frac = (val - yMin) / (yMax - yMin);
          const ly = plotY + plotH * (1 - frac);
          gChart.appendChild(
            svgEl("line", {
              x1: plotX.toFixed(1),
              y1: ly.toFixed(1),
              x2: (plotX + plotW).toFixed(1),
              y2: ly.toFixed(1),
              stroke: gridStroke,
              "stroke-width": t === 0 ? "1.1" : "0.85",
            })
          );
          if (!hasMeasuredPlot) {
            const yLbl = svgEl("text", {
              x: (plotX - 7).toFixed(1),
              y: (ly + 3.5).toFixed(1),
              "text-anchor": "end",
              fill: axisFill,
              class: "inline-chart-tick",
            });
            yLbl.textContent = String(Math.round(val));
            gChart.appendChild(yLbl);
          }
        }
        if (!hasMeasuredPlot) {
          gChart.appendChild(
            svgEl("line", {
              x1: plotX.toFixed(1),
              y1: plotY.toFixed(1),
              x2: plotX.toFixed(1),
              y2: (plotY + plotH).toFixed(1),
              stroke: gridStroke,
              "stroke-width": "0.85",
            })
          );
        }

        const n = vals.length;
        const slotW = plotW / Math.max(1, n);
        const gapRatio = Math.max(0.1, Math.min(2.0, (Number(ic.gap_width) || 55) / 100));
        const barW = slotW / (1 + gapRatio);
        const startEmpty = ic.start_empty !== false;

        const barItems = vals.map((v, idx) => {
          const frac = clamp((v - yMin) / (yMax - yMin), 0, 1);
          const fullH = Math.max(1.5, frac * plotH);
          const cx = plotX + (idx + 0.5) * slotW;
          const x = cx - barW / 2;
          const baseY = plotY + plotH;

          const initH = startEmpty ? 0 : fullH;
          const initOp = startEmpty ? 0 : 1;
          const rect = svgEl("rect", {
            x: x.toFixed(1),
            y: (baseY - initH).toFixed(1),
            width: barW.toFixed(1),
            height: initH.toFixed(1),
            fill: cols[idx] || ic.default_color || "#EAB308",
            opacity: String(initOp),
          });
          gChart.appendChild(rect);

          const vTxt = svgEl("text", {
            x: cx.toFixed(1),
            y: Math.max(plotY + 12, baseY - fullH - 6).toFixed(1),
            "text-anchor": "middle",
            fill: axisFill,
            opacity: "0",
            class: "inline-chart-val-label",
          });
          vTxt.textContent = formatChartVal(v);
          gChart.appendChild(vTxt);

          if (!hasMeasuredPlot) {
            const xLbl = svgEl("text", {
              x: cx.toFixed(1),
              y: (baseY + 13).toFixed(1),
              "text-anchor": "middle",
              fill: axisFill,
              class: "inline-chart-tick",
            });
            xLbl.textContent = String(cats[idx] || idx + 1);
            gChart.appendChild(xLbl);
          }

          return { idx, cat: String(cats[idx]), val: v, fullH, baseY, rect, vTxt, curH: initH, curOp: initOp };
        });

        const chartOverlayG = svgEl("g", { class: "inline-chart-annot-layer" });
        gChart.appendChild(chartOverlayG);
        svg.appendChild(gChart);

        let chartRaf = null;
        inlineChartCtrls.push({
          chartId,
          region: reg,
          destroy() {
            if (chartRaf !== null) {
              cancelAnimationFrame(chartRaf);
              chartRaf = null;
            }
          },
          animateForTarget(activeTarget) {
            if (chartRaf !== null) {
              cancelAnimationFrame(chartRaf);
              chartRaf = null;
            }
            chartOverlayG.textContent = "";
            const tr = activeTarget ? activeTarget.transition || {} : null;
            const isChartCue =
              tr &&
              (tr.action === "trace_segment" ||
                tr.action === "callout_delta" ||
                tr.action === "isolate_series" ||
                tr.action === "threshold_line" ||
                tr.action === "delta_bracket");

            if (!isChartCue) {
              // Base case / Reset (0): return to user's chosen base state (empty axes OR full chart)
              const t0 = performance.now();
              const dur = 480;
              const startState = barItems.map((b) => ({ h: b.curH, op: b.curOp }));
              const isEmptyBase = ic.start_empty !== false;
              const step = (now) => {
                const rawT = Math.min(1, (now - t0) / dur);
                const ez = easeOutCubic(rawT);
                barItems.forEach((b, i) => {
                  const dstH = isEmptyBase ? 0 : b.fullH;
                  const dstOp = isEmptyBase ? 0 : 1;
                  b.curH = startState[i].h + (dstH - startState[i].h) * ez;
                  b.curOp = startState[i].op + (dstOp - startState[i].op) * ez;
                  b.rect.setAttribute("y", (b.baseY - b.curH).toFixed(1));
                  b.rect.setAttribute("height", Math.max(0, b.curH).toFixed(1));
                  b.rect.setAttribute("opacity", b.curOp.toFixed(2));
                  b.vTxt.setAttribute("opacity", "0");
                });
                if (rawT < 1) {
                  chartRaf = requestAnimationFrame(step);
                } else {
                  chartRaf = null;
                }
              };
              chartRaf = requestAnimationFrame(step);
              return;
            }

            // Build exact selected bar set (supports custom bar chips `selected_bars` AND `x_range`)
            const selectedSet = new Set();
            if (tr.action === "isolate_series" || tr.action === "threshold_line") {
              barItems.forEach((_, i) => selectedSet.add(i));
            } else if (Array.isArray(tr.selected_bars) && tr.selected_bars.length > 0) {
              const wanted = new Set(tr.selected_bars.map(String));
              barItems.forEach((b, i) => {
                if (wanted.has(b.cat)) selectedSet.add(i);
              });
            } else if (Array.isArray(tr.x_range) && tr.x_range.length === 2) {
              let f0 = barItems.findIndex((b) => b.cat === String(tr.x_range[0]));
              let f1 = barItems.findIndex((b) => b.cat === String(tr.x_range[1]));
              if (f0 < 0) f0 = 0;
              if (f1 < 0) f1 = n - 1;
              if (f1 < f0) {
                const tmp = f0;
                f0 = f1;
                f1 = tmp;
              }
              for (let k = f0; k <= f1; k += 1) selectedSet.add(k);
            } else {
              barItems.forEach((_, i) => selectedSet.add(i));
            }
            if (selectedSet.size === 0) {
              barItems.forEach((_, i) => selectedSet.add(i));
            }

            const selectedIndices = Array.from(selectedSet).sort((a, b) => a - b);
            const firstSel = selectedIndices[0];
            const calloutIdx = tr.callout_x
              ? barItems.findIndex((b) => b.cat === String(tr.callout_x))
              : selectedIndices[selectedIndices.length - 1];

            const isThreshold = tr.action === "threshold_line";
            const isDelta = tr.action === "delta_bracket";
            const isFullHighlight = tr.action === "callout_delta" || isDelta;
            const isWaveAll = tr.action === "isolate_series";
            const accentCol = tr.accent_color || (isThreshold ? "#EF4444" : "#EAB308");
            const startState = barItems.map((b) => ({ h: b.curH, op: b.curOp }));
            const t0 = performance.now();
            const riseDur = clamp(Number(tr.duration_ms) || 680, 220, 1800);
            const stagger = isWaveAll ? 85 : 90;
            const totalDur = riseDur + Math.max(0, selectedIndices.length - 1) * stagger + 220;

            // Prepare Threshold Line SVG overlay (sweeps smoothly left-to-right across plot_region)
            let threshLine = null;
            let threshBadge = null;
            if (isThreshold) {
              const rawThr = Number(tr.threshold_y);
              const thrVal = Number.isFinite(rawThr) ? rawThr : (yMin + yMax) * 0.5;
              const frac = clamp((thrVal - yMin) / (yMax - yMin), 0.02, 0.98);
              const ty = plotY + plotH * (1 - frac);
              threshLine = svgEl("line", {
                x1: plotX.toFixed(1),
                y1: ty.toFixed(1),
                x2: plotX.toFixed(1),
                y2: ty.toFixed(1),
                stroke: accentCol,
                "stroke-width": "2.2",
                "stroke-dasharray": "7 5",
              });
              chartOverlayG.appendChild(threshLine);

              const labelTxt = tr.caption || `Threshold: ${formatChartVal(thrVal)}`;
              const bwBadge = Math.max(88, labelTxt.length * 7.2 + 18);
              const bxBadge = plotX + plotW - bwBadge - 4;
              const byBadge = Math.max(plotY + 2, ty - 24);
              threshBadge = svgEl("g", { opacity: "0" });
              threshBadge.appendChild(
                svgEl("rect", {
                  x: bxBadge.toFixed(1),
                  y: byBadge.toFixed(1),
                  width: bwBadge.toFixed(1),
                  height: "20",
                  rx: "4",
                  fill: accentCol,
                })
              );
              const bTxt = svgEl("text", {
                x: (bxBadge + bwBadge / 2).toFixed(1),
                y: (byBadge + 13.5).toFixed(1),
                "text-anchor": "middle",
                fill: "#ffffff",
                class: "inline-chart-badge-txt",
              });
              bTxt.textContent = labelTxt;
              threshBadge.appendChild(bTxt);
              chartOverlayG.appendChild(threshBadge);
            }

            // Prepare Speedup / Delta Bracket overlay spanning two selected bars
            let deltaG = null;
            if (isDelta && barItems.length >= 2) {
              const ia = selectedIndices[0];
              const ib =
                selectedIndices.length >= 2
                  ? selectedIndices[selectedIndices.length - 1]
                  : barItems.length - 1;
              const ba = barItems[ia];
              const bb = barItems[ib];
              const xa = plotX + (ia + 0.5) * slotW;
              const xb = plotX + (ib + 0.5) * slotW;
              const topA = ba.baseY - ba.fullH;
              const topB = bb.baseY - bb.fullH;
              const yPeak = Math.max(plotY + 18, Math.min(topA, topB) - 18);

              let autoCaption = tr.caption || "";
              if (!autoCaption) {
                if (ba.val > 1e-6 && bb.val > ba.val * 1.4) {
                  autoCaption = `${(bb.val / ba.val).toFixed(1)}×`;
                } else if (ba.val > 1e-6) {
                  const pct = ((bb.val - ba.val) / ba.val) * 100;
                  autoCaption = `${pct >= 0 ? "+" : ""}${pct.toFixed(0)}%`;
                } else {
                  autoCaption = `${formatChartVal(ba.val)} → ${formatChartVal(bb.val)}`;
                }
              }

              deltaG = svgEl("g", { opacity: "0" });
              deltaG.appendChild(
                svgEl("path", {
                  d: `M ${xa.toFixed(1)} ${(topA - 4).toFixed(1)} L ${xa.toFixed(1)} ${yPeak.toFixed(
                    1
                  )} L ${xb.toFixed(1)} ${yPeak.toFixed(1)} L ${xb.toFixed(1)} ${(
                    topB - 4
                  ).toFixed(1)}`,
                  fill: "none",
                  stroke: accentCol,
                  "stroke-width": "2.2",
                  "stroke-linecap": "round",
                  "stroke-linejoin": "round",
                })
              );
              const bwPill = Math.max(54, autoCaption.length * 8 + 18);
              const midX = (xa + xb) / 2;
              deltaG.appendChild(
                svgEl("rect", {
                  x: (midX - bwPill / 2).toFixed(1),
                  y: (yPeak - 11).toFixed(1),
                  width: bwPill.toFixed(1),
                  height: "22",
                  rx: "5",
                  fill: accentCol,
                })
              );
              const dTxt = svgEl("text", {
                x: midX.toFixed(1),
                y: (yPeak + 4).toFixed(1),
                "text-anchor": "middle",
                fill: "#ffffff",
                class: "inline-chart-badge-txt",
              });
              dTxt.textContent = autoCaption;
              deltaG.appendChild(dTxt);
              chartOverlayG.appendChild(deltaG);
            }

            const step = (now) => {
              const elapsed = now - t0;
              barItems.forEach((b, i) => {
                const selPos = selectedIndices.indexOf(i);
                if (selPos >= 0) {
                  const localT = clamp((elapsed - selPos * stagger) / riseDur, 0, 1);
                  const ez = easeOutCubic(localT);
                  const fromH =
                    (isFullHighlight || isThreshold) && startState[i].h > b.fullH * 0.5
                      ? startState[i].h
                      : 0;
                  b.curH = fromH + (b.fullH - fromH) * ez;
                  b.curOp = localT > 0.01 ? Math.max(startState[i].op, ez) : startState[i].op;
                  b.rect.setAttribute("y", (b.baseY - b.curH).toFixed(1));
                  b.rect.setAttribute("height", Math.max(0, b.curH).toFixed(1));
                  b.rect.setAttribute("opacity", Math.min(1, b.curOp).toFixed(2));
                  const showVal =
                    !isThreshold &&
                    (isFullHighlight || i === calloutIdx || selectedIndices.length <= 2) &&
                    localT > 0.65;
                  b.vTxt.setAttribute(
                    "opacity",
                    showVal ? clamp((localT - 0.65) / 0.35, 0, 1).toFixed(2) : "0"
                  );
                } else if (isFullHighlight) {
                  const ctxT = clamp(elapsed / 520, 0, 1);
                  const ez = easeOutCubic(ctxT);
                  b.curH = startState[i].h + (b.fullH - startState[i].h) * ez;
                  b.curOp = startState[i].op + (0.28 - startState[i].op) * ez;
                  b.rect.setAttribute("y", (b.baseY - b.curH).toFixed(1));
                  b.rect.setAttribute("height", Math.max(0, b.curH).toFixed(1));
                  b.rect.setAttribute("opacity", b.curOp.toFixed(2));
                  b.vTxt.setAttribute("opacity", "0");
                } else if (i < firstSel) {
                  const ctxT = clamp(elapsed / 420, 0, 1);
                  const ez = easeOutCubic(ctxT);
                  b.curH = startState[i].h + (b.fullH - startState[i].h) * ez;
                  b.curOp = startState[i].op + (0.36 - startState[i].op) * ez;
                  b.rect.setAttribute("y", (b.baseY - b.curH).toFixed(1));
                  b.rect.setAttribute("height", Math.max(0, b.curH).toFixed(1));
                  b.rect.setAttribute("opacity", b.curOp.toFixed(2));
                  b.vTxt.setAttribute("opacity", "0");
                } else {
                  const hideT = clamp(elapsed / 320, 0, 1);
                  const ez = easeOutCubic(hideT);
                  b.curH = startState[i].h * (1 - ez);
                  b.curOp = startState[i].op * (1 - ez);
                  b.rect.setAttribute("y", (b.baseY - b.curH).toFixed(1));
                  b.rect.setAttribute("height", Math.max(0, b.curH).toFixed(1));
                  b.rect.setAttribute("opacity", b.curOp.toFixed(2));
                  b.vTxt.setAttribute("opacity", "0");
                }
              });

              if (threshLine && threshBadge) {
                const lt = clamp((elapsed - 140) / Math.max(420, riseDur), 0, 1);
                const lez = easeInOutCubic(lt);
                threshLine.setAttribute("x2", (plotX + plotW * lez).toFixed(1));
                threshBadge.setAttribute("opacity", clamp((lt - 0.55) / 0.45, 0, 1).toFixed(2));
              }
              if (deltaG) {
                const dt = clamp((elapsed - riseDur * 0.5) / 420, 0, 1);
                deltaG.setAttribute("opacity", easeOutCubic(dt).toFixed(2));
              }

              if (elapsed < totalDur) {
                chartRaf = requestAnimationFrame(step);
              } else {
                chartRaf = null;
              }
            };
            chartRaf = requestAnimationFrame(step);
          },
        });
      });

      // Dedicated Zero-Spoiler Reveal Curtain layer (hides chosen regions until spoken!)
      const curtainLayer = svgEl("g", { class: "curtain-layer" });
      const curtainNodes = new Map(); // targetId -> { rect, editBadge }
      const revealedCurtains = new Set();
      (el.targets || []).forEach((t) => {
        if (!t.transition || t.transition.action !== "reveal_curtain" || !t.transition.region) {
          return;
        }
        const r = t.transition.region;
        const g = svgEl("g", { "data-curtain-id": t.id });
        const maskFill = t.transition.mask_color || "#FFFDF8";
        const crect = svgEl("rect", {
          x: (r.x * STAGE_W).toFixed(1),
          y: (r.y * STAGE_H).toFixed(1),
          width: (r.w * STAGE_W).toFixed(1),
          height: (r.h * STAGE_H).toFixed(1),
          rx: "4",
          fill: maskFill,
          opacity: "1",
          class: "reveal-curtain-rect",
        });
        g.appendChild(crect);
        // Edit-only dashed indicator so author sees where the hidden curtain sits
        const ebadge = svgEl("rect", {
          x: (r.x * STAGE_W).toFixed(1),
          y: (r.y * STAGE_H).toFixed(1),
          width: (r.w * STAGE_W).toFixed(1),
          height: (r.h * STAGE_H).toFixed(1),
          rx: "4",
          class: "reveal-curtain-edit-frame",
          "data-guide-id": t.id,
        });
        g.appendChild(ebadge);
        curtainLayer.appendChild(g);
        curtainNodes.set(t.id, { group: g, rect: crect });
      });
      svg.appendChild(curtainLayer);

      // Dual-layer even-odd vector spotlight dimmers: 100% GPU opacity cross-fade, ZERO <mask>, ZERO rAF!
      const dimSlots = [0, 1].map(() => {
        const pathNode = svgEl("path", {
          d: "",
          "fill-rule": "evenodd",
          fill: "#080b12",
          opacity: "0",
          class: "spotlight-dim-backdrop",
        });
        svg.appendChild(pathNode);
        return { node: pathNode, anim: null, opacity: 0 };
      });
      let activeDimSlot = 0;

      (el.targets || []).forEach((t, tIdx) => {
        if (!t.transition) {
          return;
        }
        const cueNum =
          typeof options.getTargetIndex === "function" ? options.getTargetIndex(t.id) : tIdx + 1;
        const regs =
          Array.isArray(t.transition.regions) && t.transition.regions.length > 0
            ? t.transition.regions
            : t.transition.region
              ? [t.transition.region]
              : [];
        regs.forEach((r, rIdx) => {
          const rx = Math.round(r.x * STAGE_W);
          const ry = Math.round(r.y * STAGE_H);
          const rw = Math.round(r.w * STAGE_W);
          const rh = Math.round(r.h * STAGE_H);
          const g = svgEl("g", {
            class: "hotspot-group",
            "data-target-el": t.id,
            "data-guide-id": t.id,
          });
          const halo = svgEl("rect", {
            x: rx,
            y: ry,
            width: rw,
            height: rh,
            rx: 8,
            class: "hotspot-rect-halo",
          });
          const rect = svgEl("rect", {
            x: rx,
            y: ry,
            width: rw,
            height: rh,
            rx: 8,
            class: "hotspot-rect",
            "data-target-el": t.id,
          });
          rect.addEventListener("click", () => {
            if (options.getEditTool && options.getEditTool() !== "select") {
              return;
            }
            options.onTargetClick(t.id);
          });

          // Minimal numbered corner badge (never covers slide copy with long titles!)
          const badgeTxt = regs.length > 1 ? `${cueNum}.${rIdx + 1}` : String(cueNum);
          const pillW = badgeTxt.length > 2 ? 28 : 20;
          const pillH = 20;
          const pillX = clamp(rx - 2, 4, STAGE_W - pillW - 4);
          const pillY = ry >= pillH + 4 ? ry - pillH - 3 : ry + 4;

          const lblBg = svgEl("rect", {
            x: pillX.toFixed(1),
            y: pillY.toFixed(1),
            width: pillW,
            height: pillH,
            rx: 5,
            class: "hotspot-label-bg",
            "data-target-el": t.id,
          });
          const lbl = svgEl("text", {
            x: (pillX + pillW / 2).toFixed(1),
            y: (pillY + 13.5).toFixed(1),
            "text-anchor": "middle",
            class: "hotspot-label",
          });
          lbl.textContent = badgeTxt;

          const titleNode = svgEl("title");
          titleNode.textContent = `${cueNum}. ${t.label}`;
          g.appendChild(titleNode);
          g.appendChild(halo);
          g.appendChild(rect);
          g.appendChild(lblBg);
          g.appendChild(lbl);
          svg.appendChild(g);
        });

        // Also provide a clean toggleable Edit guide for flow_path cues (which have waypoints, not boxes)
        if (
          t.transition.action === "flow_path" &&
          Array.isArray(t.transition.waypoints) &&
          t.transition.waypoints.length >= 2
        ) {
          const pts = t.transition.waypoints.map((pair) => ({
            px: pair[0] * STAGE_W,
            py: pair[1] * STAGE_H,
          }));
          const g = svgEl("g", {
            class: "hotspot-group",
            "data-target-el": t.id,
            "data-guide-id": t.id,
          });
          const dStr = buildPathD(pts);
          g.appendChild(svgEl("path", { d: dStr, class: "hotspot-flow-halo" }));
          const fp = svgEl("path", { d: dStr, class: "hotspot-flow-guide", "data-target-el": t.id });
          fp.addEventListener("click", () => {
            if (options.getEditTool && options.getEditTool() !== "select") {
              return;
            }
            options.onTargetClick(t.id);
          });
          g.appendChild(fp);
          const p0 = pts[0];
          const pillX = clamp(p0.px - 10, 4, STAGE_W - 24);
          const pillY = clamp(p0.py - 10, 4, STAGE_H - 24);
          g.appendChild(
            svgEl("rect", {
              x: pillX.toFixed(1),
              y: pillY.toFixed(1),
              width: 20,
              height: 20,
              rx: 5,
              class: "hotspot-label-bg",
              "data-target-el": t.id,
            })
          );
          const lbl = svgEl("text", {
            x: (pillX + 10).toFixed(1),
            y: (pillY + 13.5).toFixed(1),
            "text-anchor": "middle",
            class: "hotspot-label",
          });
          lbl.textContent = String(cueNum);
          g.appendChild(lbl);
          svg.appendChild(g);
        }
      });

      const flowLayer = svgEl("g", { class: "hotspot-flow-layer" });
      svg.appendChild(flowLayer);

      // Interactive Studio EDIT drawing layer (Draw Box, Multi-Focus, Flow Path waypoints)
      const draftLayer = svgEl("g", { class: "studio-draft-layer" });
      svg.appendChild(draftLayer);

      let dragStart = null;
      let draftRect = null;
      let draftWaypoints = [];
      let draftPolyline = null;
      let draftRegions = [];

      const BOX_TOOLS = new Set([
        "draw-box",
        "multi-focus",
        "reveal-curtain",
        "term-highlight",
        "table-highlight",
        "node-pulse",
      ]);

      function clientToNormalized(ev) {
        const rect = svg.getBoundingClientRect();
        if (rect.width <= 1 || rect.height <= 1) {
          return { x: 0.5, y: 0.5 };
        }
        return {
          x: clamp((ev.clientX - rect.left) / rect.width, 0, 1),
          y: clamp((ev.clientY - rect.top) / rect.height, 0, 1),
        };
      }

      function sampleSlideHexAt(nx, ny) {
        if (rasterImgEl && rasterImgEl.complete && rasterImgEl.naturalWidth > 0) {
          if (
            !sampleCanvas ||
            sampleCanvas.width !== rasterImgEl.naturalWidth ||
            sampleCanvas.height !== rasterImgEl.naturalHeight
          ) {
            sampleCanvas = document.createElement("canvas");
            sampleCanvas.width = rasterImgEl.naturalWidth;
            sampleCanvas.height = rasterImgEl.naturalHeight;
            sampleCtx = sampleCanvas.getContext("2d", { willReadFrequently: true });
            if (sampleCtx) {
              sampleCtx.drawImage(rasterImgEl, 0, 0);
            }
          }
          if (sampleCtx) {
            const cx = Math.max(
              0,
              Math.min(sampleCanvas.width - 1, Math.round(nx * (sampleCanvas.width - 1)))
            );
            const cy = Math.max(
              0,
              Math.min(sampleCanvas.height - 1, Math.round(ny * (sampleCanvas.height - 1)))
            );
            const x0 = Math.max(0, cx - 1);
            const y0 = Math.max(0, cy - 1);
            const w = Math.min(sampleCanvas.width - x0, 3);
            const h = Math.min(sampleCanvas.height - y0, 3);
            const data = sampleCtx.getImageData(x0, y0, w, h).data;
            let rSum = 0;
            let gSum = 0;
            let bSum = 0;
            const count = w * h;
            for (let i = 0; i < data.length; i += 4) {
              rSum += data[i];
              gSum += data[i + 1];
              bSum += data[i + 2];
            }
            const toHex = (v) =>
              Math.max(0, Math.min(255, Math.round(v)))
                .toString(16)
                .padStart(2, "0")
                .toUpperCase();
            return `#${toHex(rSum / count)}${toHex(gSum / count)}${toHex(bSum / count)}`;
          }
        }
        return "#38BDF8";
      }

      let loupeGroup = null;
      function clearLoupe() {
        if (loupeGroup) {
          loupeGroup.remove();
          loupeGroup = null;
        }
      }

      function renderLoupe(nx, ny, hex) {
        clearLoupe();
        const px = nx * STAGE_W;
        const py = ny * STAGE_H;
        const boxW = 94;
        const boxH = 26;
        const ox = px + 16 + boxW > STAGE_W ? px - 16 - boxW : px + 16;
        const oy = py - 34 < 6 ? py + 16 : py - 34;

        loupeGroup = svgEl("g", { "pointer-events": "none" });
        loupeGroup.appendChild(
          svgEl("rect", {
            x: ox.toFixed(1),
            y: oy.toFixed(1),
            width: String(boxW),
            height: String(boxH),
            rx: "6",
            class: "eyedropper-loupe-bg",
          })
        );
        loupeGroup.appendChild(
          svgEl("rect", {
            x: (ox + 5).toFixed(1),
            y: (oy + 5).toFixed(1),
            width: "16",
            height: "16",
            rx: "3",
            fill: hex,
            stroke: "#ffffff",
            "stroke-width": "1",
          })
        );
        const lbl = svgEl("text", {
          x: (ox + 28).toFixed(1),
          y: (oy + 17).toFixed(1),
          class: "eyedropper-loupe-text",
        });
        lbl.textContent = hex;
        loupeGroup.appendChild(lbl);
        svg.appendChild(loupeGroup);
      }

      svg.addEventListener("pointerdown", (ev) => {
        const tool = options.getEditTool ? options.getEditTool() : "select";
        if (tool === "pick-accent" || tool === "pick-mask") {
          ev.preventDefault();
          ev.stopPropagation();
          const pt = clientToNormalized(ev);
          const hex = sampleSlideHexAt(pt.x, pt.y);
          clearLoupe();
          if (options.onPickSlideColor) {
            options.onPickSlideColor(hex, tool);
          }
          return;
        }
        if (BOX_TOOLS.has(tool)) {
          ev.preventDefault();
          dragStart = clientToNormalized(ev);
          if (tool !== "multi-focus") {
            draftLayer.textContent = "";
          }
          draftRect = svgEl("rect", {
            x: (dragStart.x * STAGE_W).toFixed(1),
            y: (dragStart.y * STAGE_H).toFixed(1),
            width: "2",
            height: "2",
            rx: "6",
            class: "draft-box-rect",
          });
          draftLayer.appendChild(draftRect);
        } else if (tool === "flow-path") {
          ev.preventDefault();
          const pt = clientToNormalized(ev);
          draftWaypoints.push([Number(pt.x.toFixed(4)), Number(pt.y.toFixed(4))]);
          if (!draftPolyline) {
            draftLayer.textContent = "";
            draftPolyline = svgEl("polyline", { points: "", class: "draft-flow-line" });
            draftLayer.appendChild(draftPolyline);
          }
          draftPolyline.setAttribute(
            "points",
            draftWaypoints
              .map((p) => `${(p[0] * STAGE_W).toFixed(1)},${(p[1] * STAGE_H).toFixed(1)}`)
              .join(" ")
          );
          draftLayer.appendChild(
            svgEl("circle", {
              cx: (pt.x * STAGE_W).toFixed(1),
              cy: (pt.y * STAGE_H).toFixed(1),
              r: "6",
              class: "flow-waypoint-node",
            })
          );
          if (options.onFlowPathProgress) {
            options.onFlowPathProgress(draftWaypoints.length);
          }
          if (draftWaypoints.length >= 4 && options.onCreateFlowPath) {
            const finalized = draftWaypoints.slice();
            draftWaypoints = [];
            draftPolyline = null;
            draftLayer.textContent = "";
            options.onCreateFlowPath(el.id, finalized);
          }
        }
      });

      svg.addEventListener("pointermove", (ev) => {
        const tool = options.getEditTool ? options.getEditTool() : "select";
        if (tool === "pick-accent" || tool === "pick-mask") {
          const cur = clientToNormalized(ev);
          renderLoupe(cur.x, cur.y, sampleSlideHexAt(cur.x, cur.y));
          return;
        }
        if (loupeGroup) {
          clearLoupe();
        }
        if (!dragStart || !draftRect) {
          return;
        }
        const cur = clientToNormalized(ev);
        const rx = Math.min(dragStart.x, cur.x);
        const ry = Math.min(dragStart.y, cur.y);
        const rw = Math.abs(cur.x - dragStart.x);
        const rh = Math.abs(cur.y - dragStart.y);
        draftRect.setAttribute("x", (rx * STAGE_W).toFixed(1));
        draftRect.setAttribute("y", (ry * STAGE_H).toFixed(1));
        draftRect.setAttribute("width", (rw * STAGE_W).toFixed(1));
        draftRect.setAttribute("height", (rh * STAGE_H).toFixed(1));
      });

      svg.addEventListener("pointerleave", () => {
        clearLoupe();
      });

      svg.addEventListener("pointerup", (ev) => {
        if (!dragStart || !draftRect) {
          return;
        }
        const tool = options.getEditTool ? options.getEditTool() : "select";
        const cur = clientToNormalized(ev);
        const rx = Math.min(dragStart.x, cur.x);
        const ry = Math.min(dragStart.y, cur.y);
        const rw = Math.abs(cur.x - dragStart.x);
        const rh = Math.abs(cur.y - dragStart.y);
        dragStart = null;
        const finishedRect = draftRect;
        draftRect = null;

        if (rw < 0.025 || rh < 0.02) {
          finishedRect.remove();
          return;
        }
        const regObj = {
          x: Number(rx.toFixed(4)),
          y: Number(ry.toFixed(4)),
          w: Number(rw.toFixed(4)),
          h: Number(rh.toFixed(4)),
        };

        if (tool === "multi-focus") {
          draftRegions.push(regObj);
          if (options.onMultiFocusProgress) {
            options.onMultiFocusProgress(draftRegions.length);
          }
          if (draftRegions.length >= 3 && options.onCreateMultiFocus) {
            const finalized = draftRegions.slice();
            draftRegions = [];
            draftLayer.textContent = "";
            options.onCreateMultiFocus(el.id, finalized);
          }
          return;
        }

        draftLayer.textContent = "";
        if (options.onCreateBoxRegion) {
          options.onCreateBoxRegion(el.id, regObj, tool);
        }
      });

      svg.addEventListener("dblclick", (ev) => {
        const tool = options.getEditTool ? options.getEditTool() : "select";
        if (tool === "flow-path" && draftWaypoints.length >= 2 && options.onCreateFlowPath) {
          ev.preventDefault();
          const finalized = draftWaypoints.slice();
          draftWaypoints = [];
          draftPolyline = null;
          draftLayer.textContent = "";
          options.onCreateFlowPath(el.id, finalized);
        }
      });

      cameraRig.appendChild(svg);
      stageWrap.appendChild(cameraRig);
      card.appendChild(stageWrap);

      let camFrom = { ...OVERVIEW_CAM };
      let camTo = { ...OVERVIEW_CAM };
      let camStartMs = 0;
      let camDurMs = 0;
      let currentSig = "overview";
      let flowRafId = null;
      let cameraAnim = null;

      function animateDimSlot(slot, targetOp, durationMs) {
        const startOp = slot.opacity;
        slot.opacity = targetOp;
        if (slot.anim) {
          try {
            slot.anim.cancel();
          } catch (_) {}
          slot.anim = null;
        }
        if (Math.abs(targetOp - startOp) < 0.005) {
          slot.node.setAttribute("opacity", targetOp.toFixed(3));
          return;
        }
        if (typeof slot.node.animate === "function") {
          slot.anim = slot.node.animate([{ opacity: startOp }, { opacity: targetOp }], {
            duration: Math.max(120, Math.min(300, durationMs)),
            easing: "cubic-bezier(0.22, 1, 0.36, 1)",
            fill: "forwards",
          });
        }
        slot.node.setAttribute("opacity", targetOp.toFixed(3));
      }

      function setSpotlight(regions, targetOp, durationMs, padPx = 14) {
        if (!Array.isArray(regions) || regions.length === 0 || targetOp <= 0.005) {
          dimSlots.forEach((slot) => animateDimSlot(slot, 0, durationMs));
          return;
        }
        const prevSlot = dimSlots[activeDimSlot];
        const nextIdx = 1 - activeDimSlot;
        const nextSlot = dimSlots[nextIdx];
        activeDimSlot = nextIdx;

        // Cross-fade purely on the Metal GPU compositor — ZERO SVG mask re-rasterization!
        animateDimSlot(prevSlot, 0, Math.min(220, durationMs));
        nextSlot.node.setAttribute("d", buildEvenOddSpotlightD(regions, padPx));
        nextSlot.opacity = 0;
        animateDimSlot(nextSlot, targetOp, durationMs);
      }

      function currentInterpolatedCamState(nowMs) {
        if (camDurMs <= 0 || nowMs - camStartMs >= camDurMs) {
          return { ...camTo };
        }
        const rawT = clamp((nowMs - camStartMs) / camDurMs, 0, 1);
        const ez = easeOutCubic(rawT);
        return {
          tx: camFrom.tx + (camTo.tx - camFrom.tx) * ez,
          ty: camFrom.ty + (camTo.ty - camFrom.ty) * ez,
          z: camFrom.z + (camTo.z - camFrom.z) * ez,
        };
      }

      function animateCameraTo(targetState, durationMs) {
        const dst = targetState || OVERVIEW_CAM;
        if (
          Math.abs(dst.tx - camTo.tx) < 0.01 &&
          Math.abs(dst.ty - camTo.ty) < 0.01 &&
          Math.abs(dst.z - camTo.z) < 0.002
        ) {
          return;
        }
        const nowMs = performance.now();
        const cur = currentInterpolatedCamState(nowMs);
        if (cameraAnim) {
          try {
            cameraAnim.cancel();
          } catch (_) {}
          cameraAnim = null;
        }
        const dur = Math.max(180, Math.min(380, durationMs));
        camFrom = cur;
        camTo = { ...dst };
        camStartMs = nowMs;
        camDurMs = dur;

        if (typeof cameraRig.animate === "function") {
          cameraAnim = cameraRig.animate(
            [{ transform: formatCameraState(cur) }, { transform: formatCameraState(dst) }],
            {
              duration: dur,
              easing: "cubic-bezier(0.22, 1, 0.36, 1)",
              fill: "forwards",
            }
          );
        }
      }

      function setCurtainState(targetId, revealed, durMs) {
        const entry = curtainNodes.get(targetId);
        if (!entry) return;
        const targetOp = revealed ? "0" : "1";
        const startOp = entry.group.getAttribute("opacity") || "1";
        if (entry.anim) {
          try {
            entry.anim.cancel();
          } catch (_) {}
          entry.anim = null;
        }
        if (startOp === targetOp) {
          return;
        }
        if (typeof entry.group.animate === "function") {
          entry.anim = entry.group.animate([{ opacity: Number(startOp) }, { opacity: Number(targetOp) }], {
            duration: Math.max(140, Math.min(300, durMs)),
            easing: "cubic-bezier(0.22, 1, 0.36, 1)",
            fill: "forwards",
          });
        }
        entry.group.setAttribute("opacity", targetOp);
      }

      function revealCurtainsOverlapping(regions, durMs) {
        if (!Array.isArray(regions) || regions.length === 0 || curtainNodes.size === 0) return;
        (el.targets || []).forEach((t) => {
          if (!t.transition || t.transition.action !== "reveal_curtain" || !t.transition.region) {
            return;
          }
          if (revealedCurtains.has(t.id)) return;
          const cr = t.transition.region;
          const overlaps = regions.some(
            (r) =>
              r &&
              cr.x < r.x + r.w &&
              cr.x + cr.w > r.x &&
              cr.y < r.y + r.h &&
              cr.y + cr.h > r.y
          );
          if (overlaps) {
            revealedCurtains.add(t.id);
            setCurtainState(t.id, true, durMs);
          }
        });
      }

      function applyTransition(activeTarget) {
        const belongs =
          activeTarget && (el.targets || []).some((t) => t.id === activeTarget.id);
        const nextSig = belongs ? transitionSignature(activeTarget) : "overview";

        if (nextSig === currentSig) {
          return;
        }
        currentSig = nextSig;

        if (flowRafId !== null) {
          cancelAnimationFrame(flowRafId);
          flowRafId = null;
        }
        flowLayer.textContent = "";

        if (!belongs) {
          setSpotlight([], 0, 220);
          // Re-cover any reveal curtains when user resets to Overview (0)
          revealedCurtains.clear();
          curtainNodes.forEach((_, cid) => setCurtainState(cid, false, 220));
          inlineChartCtrls.forEach((ctrl) => ctrl.animateForTarget(null));
          animateCameraTo(OVERVIEW_CAM, 280);
          return;
        }

        const tr = activeTarget.transition || {};
        const durMs = clamp(Number(tr.duration_ms) || 340, 160, 560);
        const dimStrength = clamp(
          tr.dim_opacity !== undefined && tr.dim_opacity !== "" ? Number(tr.dim_opacity) : 0.36,
          0,
          0.78
        );
        const accentCol = tr.accent_color || "#38BDF8";

        // 1. In-Place Animated Chart filters (routes by chart_id when multiple charts exist on slide)
        const isChartActionKind =
          tr.action === "trace_segment" ||
          tr.action === "callout_delta" ||
          tr.action === "isolate_series" ||
          tr.action === "threshold_line" ||
          tr.action === "delta_bracket";
        let matchedChartCtrl = null;
        if (isChartActionKind && inlineChartCtrls.length > 0) {
          const wantedId = tr.chart_id || "chart-1";
          matchedChartCtrl =
            inlineChartCtrls.find((c) => c.chartId === wantedId) || inlineChartCtrls[0];
        }
        const isInlineChartCue = Boolean(matchedChartCtrl);
        inlineChartCtrls.forEach((ctrl) => {
          ctrl.animateForTarget(ctrl === matchedChartCtrl ? activeTarget : null);
        });

        if (isInlineChartCue) {
          const requestedZoom = Number(tr.zoom) || 1.0;
          if (requestedZoom > 1.05) {
            setSpotlight([matchedChartCtrl.region], dimStrength, durMs, 14);
            animateCameraTo(
              computeClampedCameraState(matchedChartCtrl.region, requestedZoom),
              durMs
            );
          } else {
            setSpotlight([], 0, 240);
            animateCameraTo(OVERVIEW_CAM, 280);
          }
          return;
        }

        // 2. Reveal Curtain (zero-spoiler fade out of the covering mask!)
        if (tr.action === "reveal_curtain") {
          revealedCurtains.add(activeTarget.id);
          setCurtainState(activeTarget.id, true, durMs);
          setSpotlight([], 0, 240);
          const z = Number(tr.zoom) || 1.0;
          if (tr.region && z > 1.05) {
            animateCameraTo(computeClampedCameraState(tr.region, z), durMs);
          } else {
            animateCameraTo(OVERVIEW_CAM, 280);
          }
          return;
        }

        // 3. Multi-Focus Compare (2-3 simultaneous spotlight cutouts!)
        if (tr.action === "multi_focus") {
          const regs =
            Array.isArray(tr.regions) && tr.regions.length > 0
              ? tr.regions
              : tr.region
                ? [tr.region]
                : [];
          if (regs.length > 0) {
            revealCurtainsOverlapping(regs, durMs);
            setSpotlight(regs, dimStrength, durMs, 12);
          }
          animateCameraTo(OVERVIEW_CAM, durMs);
          return;
        }

        // 4. Equation Term / Table Row-Column Highlighter (`term_highlight`)
        if (tr.action === "term_highlight" && tr.region) {
          const r = tr.region;
          const rx = r.x * STAGE_W;
          const ry = r.y * STAGE_H;
          const rw = r.w * STAGE_W;
          const rh = r.h * STAGE_H;
          const col = tr.accent_color || "#EAB308";

          setSpotlight([r], clamp(dimStrength * 0.72, 0, 0.55), durMs, 10);

          const z = Number(tr.zoom) || 1.0;
          if (z > 1.05) {
            animateCameraTo(computeClampedCameraState(r, z), durMs);
          } else {
            animateCameraTo(OVERVIEW_CAM, durMs);
          }

          // Subtle translucent highlight wash + animated precision underline bar
          const wash = svgEl("rect", {
            x: rx.toFixed(1),
            y: ry.toFixed(1),
            width: rw.toFixed(1),
            height: rh.toFixed(1),
            rx: "5",
            fill: col,
            opacity: "0",
          });
          const uline = svgEl("line", {
            x1: rx.toFixed(1),
            y1: (ry + rh + 2).toFixed(1),
            x2: rx.toFixed(1),
            y2: (ry + rh + 2).toFixed(1),
            stroke: col,
            "stroke-width": "3",
            "stroke-linecap": "round",
          });
          flowLayer.appendChild(wash);
          flowLayer.appendChild(uline);

          let capG = null;
          if (tr.caption) {
            const capW = Math.min(360, Math.max(90, tr.caption.length * 7.6 + 22));
            const cx = clamp(rx + rw / 2, capW / 2 + 10, STAGE_W - capW / 2 - 10);
            const cy = Math.min(STAGE_H - 30, ry + rh + 12);
            capG = svgEl("g", { opacity: "0" });
            capG.appendChild(
              svgEl("rect", {
                x: (cx - capW / 2).toFixed(1),
                y: cy.toFixed(1),
                width: capW.toFixed(1),
                height: "24",
                rx: "5",
                fill: col,
              })
            );
            const ct = svgEl("text", {
              x: cx.toFixed(1),
              y: (cy + 16).toFixed(1),
              "text-anchor": "middle",
              fill: "#ffffff",
              class: "inline-chart-badge-txt",
            });
            ct.textContent = tr.caption;
            capG.appendChild(ct);
            flowLayer.appendChild(capG);
          }

          const t0 = performance.now();
          const tick = (now) => {
            const rawT = Math.min(1, (now - t0) / durMs);
            const ez = easeInOutCubic(rawT);
            wash.setAttribute("opacity", (0.14 * ez).toFixed(3));
            uline.setAttribute("x2", (rx + rw * ez).toFixed(1));
            if (capG) {
              capG.setAttribute("opacity", clamp((rawT - 0.35) / 0.65, 0, 1).toFixed(2));
            }
            if (rawT < 1) {
              flowRafId = requestAnimationFrame(tick);
            } else {
              flowRafId = null;
            }
          };
          flowRafId = requestAnimationFrame(tick);
          return;
        }

        // 5. Architecture Node Perimeter Pulse (`node_pulse`)
        if (tr.action === "node_pulse" && tr.region) {
          const r = tr.region;
          const rx = r.x * STAGE_W;
          const ry = r.y * STAGE_H;
          const rw = r.w * STAGE_W;
          const rh = r.h * STAGE_H;
          const perim = 2 * (rw + rh);

          setSpotlight([], 0, 220);
          const z = Number(tr.zoom) || 1.0;
          if (z > 1.05) {
            animateCameraTo(computeClampedCameraState(r, z), durMs);
          } else {
            animateCameraTo(OVERVIEW_CAM, 280);
          }

          const glowBox = svgEl("rect", {
            x: rx.toFixed(1),
            y: ry.toFixed(1),
            width: rw.toFixed(1),
            height: rh.toFixed(1),
            rx: "8",
            fill: "none",
            stroke: accentCol,
            "stroke-width": "8",
            opacity: "0.24",
            class: "node-pulse-glow",
            "stroke-dasharray": perim.toFixed(1),
            "stroke-dashoffset": perim.toFixed(1),
          });
          const crispBox = svgEl("rect", {
            x: rx.toFixed(1),
            y: ry.toFixed(1),
            width: rw.toFixed(1),
            height: rh.toFixed(1),
            rx: "8",
            fill: "none",
            stroke: accentCol,
            "stroke-width": "2.6",
            "stroke-dasharray": perim.toFixed(1),
            "stroke-dashoffset": perim.toFixed(1),
          });
          flowLayer.appendChild(glowBox);
          flowLayer.appendChild(crispBox);

          const t0 = performance.now();
          const drawMs = Math.min(340, durMs);
          const tick = (now) => {
            const rawT = Math.min(1, (now - t0) / drawMs);
            const off = perim * (1 - easeOutCubic(rawT));
            glowBox.setAttribute("stroke-dashoffset", off.toFixed(1));
            crispBox.setAttribute("stroke-dashoffset", off.toFixed(1));
            if (rawT < 1) {
              flowRafId = requestAnimationFrame(tick);
            } else {
              glowBox.classList.add("is-pulsing");
              flowRafId = null;
            }
          };
          flowRafId = requestAnimationFrame(tick);
          return;
        }

        // 6. Standard Cinema Camera Zoom + Pure-GPU Even-Odd Spotlight (`zoom`)
        if (tr.region && tr.action !== "flow_path") {
          const r = tr.region;
          revealCurtainsOverlapping([r], durMs);
          setSpotlight([r], dimStrength, durMs, 14);

          const requestedZoom = Number(tr.zoom) || 1.65;
          animateCameraTo(computeClampedCameraState(r, requestedZoom), durMs);
        } else {
          setSpotlight([], 0, 240);
          animateCameraTo(OVERVIEW_CAM, 280);
        }

        // 7. Precision Signal / Dataflow Bus Trace (`flow_path`)
        if (tr.action === "flow_path" && Array.isArray(tr.waypoints) && tr.waypoints.length >= 2) {
          const pts = tr.waypoints.map((pair) => ({
            px: pair[0] * STAGE_W,
            py: pair[1] * STAGE_H,
          }));
          const arrowPath = marker.querySelector("path");
          if (arrowPath) {
            arrowPath.setAttribute("fill", accentCol);
          }

          flowLayer.appendChild(
            svgEl("path", {
              d: buildPathD(pts),
              fill: "none",
              stroke: accentCol,
              opacity: "0.22",
              "stroke-width": "1.5",
              "stroke-dasharray": "4 6",
            })
          );

          const glowTrack = svgEl("path", {
            d: "",
            fill: "none",
            stroke: accentCol,
            opacity: "0.22",
            "stroke-width": "8",
            "stroke-linecap": "round",
            "stroke-linejoin": "round",
          });
          const mainPath = svgEl("path", {
            d: "",
            fill: "none",
            stroke: accentCol,
            "stroke-width": "2.8",
            "stroke-linecap": "round",
            "stroke-linejoin": "round",
            "marker-end": `url(#cf-flow-arrow-${el.id})`,
          });
          flowLayer.appendChild(glowTrack);
          flowLayer.appendChild(mainPath);

          flowLayer.appendChild(
            svgEl("circle", {
              cx: pts[0].px.toFixed(1),
              cy: pts[0].py.toFixed(1),
              r: "4",
              fill: "#0b0d10",
              stroke: accentCol,
              "stroke-width": "2.2",
            })
          );

          const pulseDot = svgEl("circle", {
            cx: pts[0].px.toFixed(1),
            cy: pts[0].py.toFixed(1),
            r: "4.2",
            fill: "#ffffff",
            stroke: accentCol,
            "stroke-width": "1.8",
          });
          flowLayer.appendChild(pulseDot);

          // Optional clean wire caption pill at midpoint (e.g. "PCIe Gen5 · 63 GB/s")
          if (tr.caption) {
            const { tip: mid } = sliceWaypointsAtProgress(pts, 0.5);
            const cw = Math.min(280, Math.max(80, tr.caption.length * 7.4 + 20));
            flowLayer.appendChild(
              svgEl("rect", {
                x: (mid.px - cw / 2).toFixed(1),
                y: (mid.py - 26).toFixed(1),
                width: cw.toFixed(1),
                height: "20",
                rx: "5",
                fill: accentCol,
              })
            );
            const ct = svgEl("text", {
              x: mid.px.toFixed(1),
              y: (mid.py - 12.5).toFixed(1),
              "text-anchor": "middle",
              fill: "#ffffff",
              class: "inline-chart-badge-txt",
            });
            ct.textContent = tr.caption;
            flowLayer.appendChild(ct);
          }

          const fullPathD = buildPathD(pts);
          const t0 = performance.now();
          const drawDur = Math.min(480, Math.max(280, durMs));

          const tick = (now) => {
            const rawT = Math.min(1, (now - t0) / drawDur);
            const ez = easeOutCubic(rawT);
            const { partial, tip } = sliceWaypointsAtProgress(pts, ez);
            const dStr = rawT >= 1 ? fullPathD : buildPathD(partial);
            glowTrack.setAttribute("d", dStr);
            mainPath.setAttribute("d", dStr);
            pulseDot.setAttribute("cx", tip.px.toFixed(1));
            pulseDot.setAttribute("cy", tip.py.toFixed(1));
            if (rawT < 1) {
              flowRafId = requestAnimationFrame(tick);
            } else {
              pulseDot.setAttribute("opacity", "0.9");
              flowRafId = null;
            }
          };
          flowRafId = requestAnimationFrame(tick);
        }
      }

      function setProposedRegions(regions) {
        draftLayer.textContent = "";
        if (!Array.isArray(regions) || regions.length === 0) {
          return;
        }
        regions.forEach((r, idx) => {
          const rx = Math.round(r.x * STAGE_W);
          const ry = Math.round(r.y * STAGE_H);
          const rw = Math.round(r.w * STAGE_W);
          const rh = Math.round(r.h * STAGE_H);
          draftLayer.appendChild(
            svgEl("rect", {
              x: rx,
              y: ry,
              width: rw,
              height: rh,
              rx: 8,
              class: "proposed-detect-rect",
            })
          );
          const detText = `${idx + 1}. ${r.label || "Region"}`;
          const detW = Math.min(Math.max(82, detText.length * 7.2 + 18), STAGE_W - 16);
          const detX = clamp(rx + 6, 6, STAGE_W - detW - 6);
          const detY = ry >= 28 ? ry - 26 : ry + 6;
          draftLayer.appendChild(
            svgEl("rect", {
              x: detX.toFixed(1),
              y: detY.toFixed(1),
              width: detW.toFixed(1),
              height: 22,
              rx: 5,
              class: "proposed-detect-label-bg",
            })
          );
          const lbl = svgEl("text", {
            x: (detX + 9).toFixed(1),
            y: (detY + 14.5).toFixed(1),
            class: "proposed-detect-label",
          });
          lbl.textContent = detText;
          draftLayer.appendChild(lbl);
        });
      }

      function clearDrafts() {
        dragStart = null;
        draftRect = null;
        draftWaypoints = [];
        draftPolyline = null;
        draftRegions = [];
        draftLayer.textContent = "";
      }

      function finishDraftTool() {
        if (draftWaypoints.length >= 2 && options.onCreateFlowPath) {
          const finalized = draftWaypoints.slice();
          clearDrafts();
          options.onCreateFlowPath(el.id, finalized);
          return true;
        }
        if (draftRegions.length >= 2 && options.onCreateMultiFocus) {
          const finalized = draftRegions.slice();
          clearDrafts();
          options.onCreateMultiFocus(el.id, finalized);
          return true;
        }
        return false;
      }

      function destroy() {
        if (flowRafId !== null) {
          cancelAnimationFrame(flowRafId);
          flowRafId = null;
        }
        if (cameraAnim) {
          try {
            cameraAnim.cancel();
          } catch (_) {}
          cameraAnim = null;
        }
        dimSlots.forEach((slot) => {
          if (slot.anim) {
            try {
              slot.anim.cancel();
            } catch (_) {}
            slot.anim = null;
          }
        });
        curtainNodes.forEach((entry) => {
          if (entry.anim) {
            try {
              entry.anim.cancel();
            } catch (_) {}
            entry.anim = null;
          }
        });
        inlineChartCtrls.forEach((ctrl) => {
          if (typeof ctrl.destroy === "function") {
            ctrl.destroy();
          }
        });
        if (hiResCanvas) {
          hiResCanvas.width = 0;
          hiResCanvas.height = 0;
          hiResCanvas = null;
        }
      }

      return {
        card,
        controller: {
          ownsTarget(tid) {
            return Boolean(tid && (el.targets || []).some((t) => t.id === tid));
          },
          applyTransition,
          setProposedRegions,
          clearDrafts,
          finishDraftFlowPath: finishDraftTool,
          destroy,
        },
      };
    },
  };
})();
