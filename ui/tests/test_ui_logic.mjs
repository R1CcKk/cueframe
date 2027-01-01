import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import vm from "node:vm";

const ROOT = path.resolve(path.dirname(new URL(import.meta.url).pathname), "../..");
function loadBrowserModule(relPath, globalKey) {
  const ctx = { window: {}, globalThis: {} };
  ctx.window = ctx;
  ctx.globalThis = ctx;
  vm.runInNewContext(fs.readFileSync(path.join(ROOT, relPath), "utf8"), ctx, { filename: relPath });
  return ctx[globalKey];
}

const UpdateDeck = loadBrowserModule("ui/src/update_deck.js", "DeckavoxUpdateDeck");
const Rehearsal = loadBrowserModule("ui/src/rehearsal.js", "DeckavoxRehearsal");

test("UpdateDeck matches exact, moved, added, and removed slides while preserving cues & multi-charts", () => {
  const oldDeck = {
    slides: [
      {
        id: "s1",
        title: "Introduction & Goals",
        notes: "Speak slowly on the overview box and pause.",
        elements: [
          {
            id: "pdf-1",
            type: "pdf_hotspot",
            asset_path: "imports/v1.pdf",
            page: 1,
            targets: [{ id: "t1", label: "Overview Box", triggers: ["overview"], transition: { action: "zoom" } }],
          },
        ],
      },
      {
        id: "s2",
        title: "Scaling Benchmarks",
        elements: [
          {
            id: "pdf-2",
            type: "pdf_hotspot",
            asset_path: "imports/v1.pdf",
            page: 2,
            inline_charts: [
              { chart_id: "chart-1", start_empty: false },
              { chart_id: "chart-2", start_empty: true },
            ],
            targets: [
              { id: "c1", label: "Bar Peak", triggers: ["bar peak"], transition: { action: "callout_delta", chart_id: "chart-1" } },
              { id: "c2", label: "Line Drop", triggers: ["line drop"], transition: { action: "trace_segment", chart_id: "chart-2" } },
            ],
          },
        ],
      },
      {
        id: "s3",
        title: "Legacy Appendix",
        elements: [
          {
            id: "pdf-3",
            type: "pdf_hotspot",
            asset_path: "imports/v1.pdf",
            page: 3,
            targets: [{ id: "t-old", label: "Dropped Cue", triggers: ["dropped"], transition: { action: "zoom" } }],
          },
        ],
      },
    ],
  };

  const importedRevision = {
    kind: "pptx",
    renderer: "Keynote",
    is_fallback: false,
    slides: [
      { id: "n1", title: "Introduction & Goals", elements: [{ id: "p1", type: "pdf_hotspot", asset_path: "imports/v2.pdf", page: 1, targets: [] }] },
      { id: "n2", title: "New Architecture Diagram", elements: [{ id: "p2", type: "pdf_hotspot", asset_path: "imports/v2.pdf", page: 2, targets: [] }] },
      { id: "n3", title: "Scaling Benchmarks", elements: [{ id: "p3", type: "pdf_hotspot", asset_path: "imports/v2.pdf", page: 3, targets: [] }] },
    ],
    detected_charts: [
      { slide_number: 3, title: "Throughput", inline_chart: { chart_kind: "bar_col", values: [1, 2] }, inline_targets: [] },
      { slide_number: 3, title: "Latency", inline_chart: { chart_kind: "line", values: [9, 4] }, inline_targets: [] },
    ],
  };

  const plan = UpdateDeck.computeDeckUpdatePlan(oldDeck, importedRevision);
  assert.equal(plan.matchedCount, 2);
  assert.equal(plan.newCount, 1);
  assert.equal(plan.removedCount, 1);
  assert.equal(plan.preservedCues, 3);
  assert.equal(plan.orphanedCues, 1);
  // Slide 1 exact match (no review), Slide 3 moved from 2->3 (2 cues to review) + 1 orphaned = 3 review cues
  assert.equal(plan.reviewCues, 3);
  assert.equal(plan.rows[0].needsReview, false);
  assert.equal(plan.rows[1].kind, "new");
  assert.equal(plan.rows[2].needsReview, true);

  const updatedSlides = UpdateDeck.buildUpdatedSlidesFromPlan(plan);
  assert.equal(updatedSlides.length, 3);
  assert.equal(updatedSlides[0].notes, "Speak slowly on the overview box and pause.");
  assert.equal(updatedSlides[0].elements[0].targets.length, 1);
  assert.equal(updatedSlides[2].elements[0].targets.length, 2);
  assert.equal(updatedSlides[2].elements[0].detected_charts.length, 2);
  assert.equal(updatedSlides[2].elements[0].inline_charts.length, 2);
  assert.equal(updatedSlides[2].elements[0].inline_charts[0].start_empty, false);
  assert.equal(updatedSlides[2].elements[0].inline_charts[1].start_empty, true);
});

test("Rehearsal classifies matched, ambiguous, and empty-slide mic probe correctly", () => {
  const slide = { id: "s1", title: "Bench" };
  const flat = [
    { target: { id: "t1", label: "NVLink GEMM", triggers: ["nvlink gemm"] } },
    { target: { id: "t2", label: "InfiniBand", triggers: ["infiniband"] } },
  ];
  const items = Rehearsal.buildRehearsalItemsForSlide(slide, 0, flat, "en");
  assert.equal(items.length, 2);
  assert.match(items[0].promptPhrase, /nvlink gemm/i);

  // Low separation margin -> ambiguous, does NOT advance cursor
  const rAmb = Rehearsal.evaluateTranscriptOnItems(items, 0, {
    text: "nvlink",
    target_id: "t1",
    confidence: 0.62,
    margin: 0.03,
  });
  assert.equal(items[0].status, "ambiguous");
  assert.equal(rAmb.advanced, false);

  // Clear match -> matched and advances cursor
  const rOk = Rehearsal.evaluateTranscriptOnItems(items, 0, {
    text: "let us look at nvlink gemm",
    target_id: "t1",
    confidence: 0.88,
    margin: 0.25,
  });
  assert.equal(items[0].status, "matched");
  assert.equal(rOk.advanced, true);

  // Empty slide produces a mic probe that passes after >= 3 spoken words
  const probeItems = Rehearsal.buildRehearsalItemsForSlide(slide, 0, [], "it");
  assert.equal(probeItems.length, 1);
  assert.equal(probeItems[0].isMicProbe, true);
  assert.match(probeItems[0].promptPhrase, /Prova microfono/i);
  Rehearsal.evaluateTranscriptOnItems(probeItems, 0, { text: "prova microfono uno due tre" });
  assert.equal(probeItems[0].status, "matched");

  // Italian cue prompt uses natural Italian read-aloud framing
  const itItems = Rehearsal.buildRehearsalItemsForSlide(slide, 0, flat, "it");
  assert.match(itItems[0].promptPhrase, /^"Qui vediamo nvlink gemm"$/);
});

test("Strict CSP, Neutral Carbon zero-gradient, reduced-motion, and DOM ID parity across all UI modules", () => {
  const html = fs.readFileSync(path.join(ROOT, "ui/preview.html"), "utf8");
  const css = fs.readFileSync(path.join(ROOT, "ui/src/styles/preview.css"), "utf8");
  const tokens = fs.readFileSync(path.join(ROOT, "ui/src/styles/tokens.css"), "utf8");

  assert.equal((html.match(/\sstyle=/g) || []).length, 0, "HTML must have zero inline styles for CSP");
  assert.equal(((css + tokens).match(/linear-gradient|radial-gradient/g) || []).length, 0, "CSS must have zero gradients");
  assert.ok(tokens.includes("prefers-reduced-motion"), "tokens.css must support prefers-reduced-motion");
  assert.equal((html.match(/data-lang-choice="auto"/g) || []).length, 0, "Language switcher must only offer English / Italiano (no auto)");

  const idsInHtml = new Set([...html.matchAll(/id="([^"]+)"/g)].map((m) => m[1]));
  const jsFiles = [
    "ui/src/preview.js",
    "ui/src/studio_editor.js",
    "ui/src/rehearsal.js",
    "ui/src/onboarding_tour.js",
    "ui/src/update_deck.js",
  ];
  const missing = [];
  for (const rel of jsFiles) {
    const src = fs.readFileSync(path.join(ROOT, rel), "utf8");
    for (const m of src.matchAll(/getElementById\("([^"]+)"\)/g)) {
      if (!idsInHtml.has(m[1])) {
        missing.push(`${rel}:#${m[1]}`);
      }
    }
  }
  assert.deepEqual(missing, [], `Missing DOM IDs: ${missing.join(", ")}`);
});
