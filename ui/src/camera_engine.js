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

  function computeClampedCameraTransform(region, requestedZoom) {
    if (!region) {
      return "translate3d(0%, 0%, 0) scale(1)";
    }
    const z = clamp(Number(requestedZoom) || 1.6, 1.0, 2.8);
    if (z <= 1.01) {
      return "translate3d(0%, 0%, 0) scale(1)";
    }
    const cx = region.x + region.w / 2;
    const cy = region.y + region.h / 2;
    const tx = clamp(0.5 - cx * z, 1 - z, 0) * 100;
    const ty = clamp(0.5 - cy * z, 1 - z, 0) * 100;
    return `translate3d(${tx.toFixed(2)}%, ${ty.toFixed(2)}%, 0) scale(${z.toFixed(3)})`;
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
    const wps = Array.isArray(tr.waypoints) ? JSON.stringify(tr.waypoints) : "";
    return `${t.id}|${tr.action}|${tr.zoom || 1}|${reg}|${wps}`;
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

      if (el.asset_path) {
        if (options.isConnected) {
          // Crisp single-page PNG rendered by macOS PDFKit + CoreGraphics:
          // guarantees zero multi-page bleed, exact 1:1 coordinate lock, and 120fps GPU zoom.
          const img = document.createElement("img");
          img.className = "pdf-embed is-raster";
          img.setAttribute("alt", el.asset_path);
          img.setAttribute(
            "src",
            `/deck-pdf-page?asset=${encodeURIComponent(el.asset_path)}&page=${pageNum}`
          );
          cameraRig.appendChild(img);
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

      const maskId = `cf-spot-mask-${el.id}-${pageNum}`;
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

      // Spotlight SVG mask: dims everything OUTSIDE the active zoom region!
      const spotMask = svgEl("mask", { id: maskId });
      spotMask.appendChild(
        svgEl("rect", { x: 0, y: 0, width: STAGE_W, height: STAGE_H, fill: "#ffffff" })
      );
      const spotCutout = svgEl("rect", {
        x: 0,
        y: 0,
        width: 0,
        height: 0,
        rx: 10,
        fill: "#000000",
      });
      spotMask.appendChild(spotCutout);
      defs.appendChild(spotMask);
      svg.appendChild(defs);

      const dimBackdrop = svgEl("rect", {
        x: 0,
        y: 0,
        width: STAGE_W,
        height: STAGE_H,
        mask: `url(#${maskId})`,
        class: "spotlight-dim-backdrop",
      });
      svg.appendChild(dimBackdrop);

      (el.targets || []).forEach((t) => {
        if (!t.transition || !t.transition.region) {
          return;
        }
        const r = t.transition.region;
        const g = svgEl("g");
        const rect = svgEl("rect", {
          x: Math.round(r.x * STAGE_W),
          y: Math.round(r.y * STAGE_H),
          width: Math.round(r.w * STAGE_W),
          height: Math.round(r.h * STAGE_H),
          rx: 8,
          class: "hotspot-rect",
          "data-target-el": t.id,
        });
        rect.addEventListener("click", () => options.onTargetClick(t.id));

        const lbl = svgEl("text", {
          x: Math.round(r.x * STAGE_W) + 12,
          y: Math.round(r.y * STAGE_H) + 22,
          class: "hotspot-label",
        });
        lbl.textContent = t.label;

        g.appendChild(rect);
        g.appendChild(lbl);
        svg.appendChild(g);
      });

      const flowLayer = svgEl("g", { class: "hotspot-flow-layer" });
      svg.appendChild(flowLayer);

      // Interactive Studio EDIT drawing layer (Draw Box & Flow Path waypoints)
      const draftLayer = svgEl("g", { class: "studio-draft-layer" });
      svg.appendChild(draftLayer);

      let dragStart = null;
      let draftRect = null;
      let draftWaypoints = [];
      let draftPolyline = null;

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

      svg.addEventListener("pointerdown", (ev) => {
        const tool = options.getEditTool ? options.getEditTool() : "select";
        if (tool === "draw-box") {
          ev.preventDefault();
          dragStart = clientToNormalized(ev);
          draftLayer.textContent = "";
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

      svg.addEventListener("pointerup", (ev) => {
        if (!dragStart || !draftRect) {
          return;
        }
        const cur = clientToNormalized(ev);
        const rx = Math.min(dragStart.x, cur.x);
        const ry = Math.min(dragStart.y, cur.y);
        const rw = Math.abs(cur.x - dragStart.x);
        const rh = Math.abs(cur.y - dragStart.y);
        dragStart = null;
        draftRect = null;
        draftLayer.textContent = "";
        if (rw >= 0.03 && rh >= 0.03 && options.onCreateBoxRegion) {
          options.onCreateBoxRegion(el.id, {
            x: Number(rx.toFixed(4)),
            y: Number(ry.toFixed(4)),
            w: Number(rw.toFixed(4)),
            h: Number(rh.toFixed(4)),
          });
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

      let currentTransform = "translate3d(0%, 0%, 0) scale(1)";
      let currentSig = "overview";
      let flowRafId = null;

      function animateCameraTo(nextTransform, durationMs) {
        if (nextTransform === currentTransform) {
          return;
        }
        const prev = currentTransform;
        currentTransform = nextTransform;
        if (typeof cameraRig.animate === "function") {
          cameraRig.animate([{ transform: prev }, { transform: nextTransform }], {
            duration: durationMs,
            easing: "cubic-bezier(0.16, 1, 0.3, 1)",
            fill: "forwards",
          });
        }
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
          dimBackdrop.classList.remove("is-active");
          spotCutout.setAttribute("width", "0");
          spotCutout.setAttribute("height", "0");
          animateCameraTo("translate3d(0%, 0%, 0) scale(1)", 620);
          return;
        }

        const tr = activeTarget.transition || {};
        const camDur = Math.max(520, Math.min(1000, (Number(tr.duration_ms) || 360) * 1.8));

        // Mode A: Camera Zoom + Spotlight Vignette Mask
        if (tr.region && tr.action !== "flow_path") {
          const r = tr.region;
          spotCutout.setAttribute("x", String(Math.round(r.x * STAGE_W)));
          spotCutout.setAttribute("y", String(Math.round(r.y * STAGE_H)));
          spotCutout.setAttribute("width", String(Math.round(r.w * STAGE_W)));
          spotCutout.setAttribute("height", String(Math.round(r.h * STAGE_H)));
          dimBackdrop.classList.add("is-active");

          const requestedZoom = Number(tr.zoom) || 1.65;
          animateCameraTo(computeClampedCameraTransform(r, requestedZoom), camDur);
        } else {
          dimBackdrop.classList.remove("is-active");
          spotCutout.setAttribute("width", "0");
          spotCutout.setAttribute("height", "0");
          animateCameraTo("translate3d(0%, 0%, 0) scale(1)", 580);
        }

        // Mode B: Precision Hardware/Software Signal Bus Trace (`flow_path`)
        // Minimal engineering aesthetic: zero giant numbered balls, zero distracting banners,
        // calm deliberate draw followed by a subtle slow directional pulse along the trace.
        if (tr.action === "flow_path" && Array.isArray(tr.waypoints) && tr.waypoints.length >= 2) {
          const pts = tr.waypoints.map((pair) => ({
            px: pair[0] * STAGE_W,
            py: pair[1] * STAGE_H,
          }));

          // Subtle dashed guide track showing the bus route
          flowLayer.appendChild(svgEl("path", { d: buildPathD(pts), class: "flow-guide-track" }));

          // Soft glow + crisp 3px signal line ending in a clean directional arrowhead
          const glowTrack = svgEl("path", { d: "", class: "flow-path-glow" });
          const mainPath = svgEl("path", {
            d: "",
            "marker-end": `url(#cf-flow-arrow-${el.id})`,
            class: "flow-path-line",
          });
          flowLayer.appendChild(glowTrack);
          flowLayer.appendChild(mainPath);

          // Tiny precision solder-pad anchor at origin point only
          flowLayer.appendChild(
            svgEl("circle", {
              cx: pts[0].px.toFixed(1),
              cy: pts[0].py.toFixed(1),
              r: "4",
              class: "flow-origin-pin",
            })
          );

          // Small calm traveling signal pulse (no giant pulsing orb)
          const pulseDot = svgEl("circle", {
            cx: pts[0].px.toFixed(1),
            cy: pts[0].py.toFixed(1),
            r: "4.2",
            class: "flow-packet-cursor",
          });
          flowLayer.appendChild(pulseDot);

          const fullPathD = buildPathD(pts);
          const t0 = performance.now();
          const drawDur = 1750;
          const pulseLoopDur = 2600;

          const tick = (now) => {
            const elapsed = now - t0;
            if (elapsed <= drawDur) {
              const rawT = Math.min(1, elapsed / drawDur);
              const ez = easeInOutCubic(rawT);
              const { partial, tip } = sliceWaypointsAtProgress(pts, ez);
              const dStr = buildPathD(partial);
              glowTrack.setAttribute("d", dStr);
              mainPath.setAttribute("d", dStr);
              pulseDot.setAttribute("cx", tip.px.toFixed(1));
              pulseDot.setAttribute("cy", tip.py.toFixed(1));
              pulseDot.setAttribute("opacity", "1");
            } else {
              glowTrack.setAttribute("d", fullPathD);
              mainPath.setAttribute("d", fullPathD);
              const loopT = ((elapsed - drawDur) % pulseLoopDur) / pulseLoopDur;
              const { tip } = sliceWaypointsAtProgress(pts, easeInOutCubic(loopT));
              pulseDot.setAttribute("cx", tip.px.toFixed(1));
              pulseDot.setAttribute("cy", tip.py.toFixed(1));
              // Fade gently at both ends of the bus for calm continuity
              const edgeFade = Math.min(1, loopT * 6, (1 - loopT) * 6);
              pulseDot.setAttribute("opacity", (edgeFade * 0.85).toFixed(2));
            }
            flowRafId = requestAnimationFrame(tick);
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
          const lbl = svgEl("text", {
            x: rx + 10,
            y: ry + 20,
            class: "proposed-detect-label",
          });
          lbl.textContent = `${idx + 1}. ${r.label || "Region"}`;
          draftLayer.appendChild(lbl);
        });
      }

      return {
        card,
        controller: {
          ownsTarget(tid) {
            return Boolean(tid && (el.targets || []).some((t) => t.id === tid));
          },
          applyTransition,
          setProposedRegions,
        },
      };
    },
  };
})();
