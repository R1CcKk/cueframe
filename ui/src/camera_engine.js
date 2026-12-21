// Cueframe GPU Camera Pan & Zoom + Hardware Dataflow Path Engine (100% strict CSP, zero inline styles).
// Drives silky 60/120fps Web Animations API compositor transforms on PDF/diagram stages and
// renders true progressive wavefront flow paths (`flow_path` waypoints) with sequential node ignition.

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
    const fitZoom = Math.min(0.76 / Math.max(0.08, region.w), 0.76 / Math.max(0.08, region.h));
    const z = clamp(requestedZoom || fitZoom, 1.0, 2.65);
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

  window.CueframeCameraEngine = {
    buildPdfStageElement(el, options) {
      const card = document.createElement("div");
      card.className = "pdf-card";
      card.setAttribute("data-element-card", el.id);

      const tag = document.createElement("div");
      tag.className = "card-tag";
      tag.textContent = el.asset_path ? `ARCHITECTURE STAGE · ${el.asset_path}` : "DIAGRAM STAGE";
      card.appendChild(tag);

      const stageWrap = document.createElement("div");
      stageWrap.className = "pdf-stage-wrap";

      const cameraRig = document.createElement("div");
      cameraRig.className = "pdf-camera-rig";

      if (el.asset_path) {
        const obj = document.createElement("object");
        obj.setAttribute("type", "application/pdf");
        const pdfSrc = options.isConnected
          ? `/deck-asset/${el.asset_path}`
          : `../examples/${el.asset_path}`;
        const pageNum = Math.max(1, Number(el.page) || 1);
        obj.setAttribute(
          "data",
          `${pdfSrc}#page=${pageNum}&toolbar=0&navpanes=0&scrollbar=0&view=Fit`
        );
        obj.className = "pdf-embed";
        cameraRig.appendChild(obj);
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
        markerWidth: "6",
        markerHeight: "6",
        orient: "auto-start-reverse",
      });
      marker.appendChild(svgEl("path", { d: "M 0 1 L 10 5 L 0 9 z", class: "flow-arrow-head" }));
      defs.appendChild(marker);
      svg.appendChild(defs);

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
          x: Math.round(r.x * STAGE_W) + 14,
          y: Math.round(r.y * STAGE_H) + 24,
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
      let currentActiveId = null;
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
        const nextId = belongs ? activeTarget.id : null;

        // IDEMPOTENCY GUARD: never cancel in-flight camera zoom or flow draw on 120ms status ticks!
        if (nextId === currentActiveId) {
          return;
        }
        currentActiveId = nextId;

        if (flowRafId !== null) {
          cancelAnimationFrame(flowRafId);
          flowRafId = null;
        }
        flowLayer.textContent = "";

        if (!belongs) {
          animateCameraTo("translate3d(0%, 0%, 0) scale(1)", 640);
          return;
        }

        const tr = activeTarget.transition || {};
        const camDur = Math.max(580, Math.min(1100, (Number(tr.duration_ms) || 360) * 1.9));

        if (tr.region && (tr.action === "zoom" || (tr.zoom && tr.zoom > 1.05))) {
          const nextMatrix = computeClampedCameraTransform(tr.region, tr.zoom || 1.55);
          animateCameraTo(nextMatrix, camDur);
        } else {
          animateCameraTo("translate3d(0%, 0%, 0) scale(1)", 640);
        }

        if (Array.isArray(tr.waypoints) && tr.waypoints.length >= 2) {
          const pts = tr.waypoints.map((pair) => ({
            px: pair[0] * STAGE_W,
            py: pair[1] * STAGE_H,
          }));

          // Faint guide track + live growing glow & arrow path
          flowLayer.appendChild(
            svgEl("path", {
              d: buildPathD(pts),
              class: "flow-guide-track",
            })
          );

          const glowTrack = svgEl("path", { d: "", class: "flow-path-glow" });
          const mainPath = svgEl("path", {
            d: "",
            "marker-end": `url(#cf-flow-arrow-${el.id})`,
            class: "flow-path-line",
          });
          flowLayer.appendChild(glowTrack);
          flowLayer.appendChild(mainPath);

          const initialSlice = sliceWaypointsAtProgress(pts, 0);
          const wpNodes = pts.map((p, idx) => {
            const c = svgEl("circle", {
              cx: p.px.toFixed(1),
              cy: p.py.toFixed(1),
              r: idx === 0 || idx === pts.length - 1 ? "7" : "5.5",
              opacity: "0",
              class: "flow-waypoint-node",
            });
            flowLayer.appendChild(c);
            return { node: c, triggerT: initialSlice.fractions[idx] };
          });

          const packetHalo = svgEl("circle", {
            cx: pts[0].px.toFixed(1),
            cy: pts[0].py.toFixed(1),
            r: "13",
            class: "flow-packet-halo",
          });
          const packetDot = svgEl("circle", {
            cx: pts[0].px.toFixed(1),
            cy: pts[0].py.toFixed(1),
            r: "6.5",
            class: "flow-packet-cursor",
          });
          flowLayer.appendChild(packetHalo);
          flowLayer.appendChild(packetDot);

          const t0 = performance.now();
          const flowDur = 1220;

          const tick = (now) => {
            const rawT = Math.min(1, (now - t0) / flowDur);
            const ez = easeInOutCubic(rawT);
            const { partial, tip } = sliceWaypointsAtProgress(pts, ez);
            const dStr = buildPathD(partial);
            glowTrack.setAttribute("d", dStr);
            mainPath.setAttribute("d", dStr);

            packetHalo.setAttribute("cx", tip.px.toFixed(1));
            packetHalo.setAttribute("cy", tip.py.toFixed(1));
            packetDot.setAttribute("cx", tip.px.toFixed(1));
            packetDot.setAttribute("cy", tip.py.toFixed(1));

            wpNodes.forEach((wp) => {
              if (ez >= wp.triggerT - 0.02) {
                const alpha = Math.min(1, (ez - (wp.triggerT - 0.02)) / 0.12);
                wp.node.setAttribute("opacity", alpha.toFixed(2));
              }
            });

            if (rawT < 1) {
              flowRafId = requestAnimationFrame(tick);
            } else {
              flowRafId = null;
            }
          };
          flowRafId = requestAnimationFrame(tick);
        }
      }

      return {
        card,
        controller: {
          ownsTarget(tid) {
            return Boolean(tid && (el.targets || []).some((t) => t.id === tid));
          },
          applyTransition,
        },
      };
    },
  };
})();
