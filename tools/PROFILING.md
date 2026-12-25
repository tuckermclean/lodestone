# Profiling an embedded document

The experiment adapter reads the numeric diagnostics from the C core. It can
also read navigation and host counters from the original browser. The reduced
host has no network stack or Back history. Preserve those counters on the
Stele side. The sample here is historical guest evidence.

## Capture

```sh
cargo build --locked --examples
python3 tools/profile.py --detail -- target/debug/examples/render examples/demo.html > trial.jsonl
python3 tools/profile.py < tools/evidence/32/serial.log > replay.jsonl
cmp replay.jsonl tools/evidence/32/pages.jsonl
```

The wrapper discards child stdout and streams JSONL on its own stdout.
Direct rendering sends the PPM to stdout and numeric events to stderr.
For a fresh capture use a trusted local fixture. Diagnostic stderr may
contain URLs, query strings, CSS selectors and host paths. Treat it as
private. Keep images and user fields out of the JSON output.

## Page and frame semantics for the future status window

[Example session](evidence/32/pages.jsonl) and [the adapter](profile.py)
are the versioned event contract. Each row has `schema`, `line`, `page`,
`event` and `values`. Live wrapper sessions also carry `host_elapsed_us`.
Line preserves the source order. Page zero means pre-document work.
A document or history restore advances the page number. The early Back
snapshot and its restore share one page. A same-document fragment, scroll,
resize, style change and text zoom belong to the current page. A failed
navigation before document creation has no new page identifier. Use one
input per browser process. Labels come from the benchmark case or a future
chrome session. The numbers are sufficient for a local per-page timeline.

| Chart | Records and units |
| --- | --- |
| First paint and completion | M14 OPEN_US and M18 FIRST / PREVIEW / FINAL_PRESENT_US are elapsed microseconds. First is the first browser band. Final can precede deferred assets. |
| Document costs | M13 document/sheet byte counts, M14 CSS attempts, M19 budgets, M20 retained rules, M22 convergence, M27 HTML + sheets, cascade and layout in µs. |
| Frame and scroll | M29 begin/interruption, M15 rows, passes, setup, raster, pack, teardown, M28 presentation µs, M30 relayout. Repaints can occur repeatedly at one offset. |
| Paint hot spots | M16 per-pass exclusive nanoseconds and call counts, M17 fast/legacy text and skipped lines, M35 SVG µs and smoothing. |
| Pressure and history | M31 cached rows, M33 memory, bands, Back saves/previews and uploads, M34 restored content and reused assets. Memory availability uses KiB. Budget, retained rows, Back and evictions use bytes in MEMORY. |
| Update area | M41 raster bounds and changed pixels, rows and rectangles. M42 bounded top/bottom. Changed pixel count describes transfer damage. Rows painted describes CPU work. |

Graph the latest progressive frame and distinct completed actions. Preserve
event order across the first band, delayed images and subsequent interaction.
A phase nested in another timer includes some of the same work. Never sum
first/final, paint stages and elapsed presentation together. Independent
requests can overlap. For a UI, keep bounded per-tab counters in the browser
and let an optional subscriber read snapshots. Keep page identity independent
of the URL so that Reload and Back can be compared. Store samples off the
paint path. Space a history ring according to available RAM. A status window
can use these records later. This baseline supplies counters, a CLI and traces.

## Host and engine switches

M18_DEFER_IMAGES and M34_CSS_SERIAL are historical shell switches. The new
host decides when to service image tickets and whether to overlap requests.
The offline host loads styles synchronously. M25_EAGER_IMAGES selects the
eager path. The legacy X11 presentation switches remain in the baseline.
For the current comparison use stage and publish versus full present.
The control checker excludes the shell-only switches. Pass a linked
executable that actually uses paint, forms and zoom, such as the viewer.

## Existing controls

The compiled-in inventory is in `profile.py:GROUPS`. Presence switches read
the **presence** of a variable. Unset them for control runs. A value of zero
still sets a presence switch. Numeric limits and paths take actual arguments.
Run variants in fresh processes and log the settings alongside each sample.

* **Timing** — `M15_PROFILE` enables aggregate CSS, layout, scroll, memory,
  rows and presentation details. `M16_PROFILE`, `M17_STATS`, `M35_SVG_PROFILE`
  add exclusive paint timing, text counts and SVG timing. `M21_LAYOUT_DIAG`
  and `M23_LAYOUT_TRACE=/path/to/output.tsv` retain box diagnostics.
* **Image and fetch scheduling** — `M18_DEFER_IMAGES`, `M25_EAGER_IMAGES`,
  `M27_EAGER_BACKGROUNDS`, `M30_EAGER_INTRINSIC`, `M34_CSS_SERIAL`.
  M35's historical A/B enables eager images. The cold baseline uses the
  normal deferred policy. Preserve the settings on both sides of an A/B.
* **CSS/layout** — `M19_CSS_BUDGET_KIB`, `M20_DOC_BUDGET_KIB`,
  `M20_NO_PRUNE`, `M22_NO_CQ`, `M23_NO_RATIO_CALC`, `M27_CACHE_UA`.
  Layout ablations can change the page. Match the frozen input hashes.
* **Drawing** — `M14_FULL_REDRAW`, `M16_CULL_MARGIN`, `M17_SLOW_TEXT`,
  `M21_NO_SVG`, `M28_FULL_IMAGE_REDRAW`,
  `M35_FILTERED_IMAGES`, `M35_SVG_AA`. The live AA control is covered by
  M41. Vary one switch per run and report pixel changes with timing.
* **Cache** — `M33_CACHE_KIB` sets the upper bound in KiB. Use
  `M33_MEMINFO` with a trusted Linux meminfo sample for reproducible
  pressure tests. Call the memory sampler during idle and at navigation.
  The Stele host owns document history and must budget its preview separately.
  Use `Document::invalidate` as the full-paint reference. Check the
  [interaction log](evidence/paint-comparison.log) for matched guest markers.

## Comparison discipline

The [historical record](../docs/baseline.md) and adapter preserve the original
page and frame vocabulary. Capture the revision, flags, binary digest,
page and resource hashes, CPU model, clock, RAM, viewport and color depth for
each run. A user-mode QEMU test establishes ISA compatibility and functional
output. Compare wall times on the same held-clock full guest. Count a first
readable frame separately from first upload, final paint and image settlement.
Keep the profiling window optional. Consume events in a bounded host buffer
outside the paint callbacks. A host must supply history and request timings.
