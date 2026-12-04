# Phase 1: workload and target metrics

Back to [research index](README.md) · See also [directions](phase-1-directions.md) and [evaluation protocol](phase-1-evaluation.md).

## What the project can affect

The HTTP Archive's 2025 Web Almanac reports a median mobile home page of about 2.6 MB in July 2025. Its median resource-type breakdown lists approximately 632 KB of JavaScript, 122 KB of fonts, 77 KB of CSS, 22 KB of HTML, and 911 KB of images. Images are a major share of the transfer total but mostly use media formats whose bytes a lossless HTTP text codec cannot substantially reduce. The codec's direct opportunity is therefore concentrated in text resources and in repeated resources across requests/pages, not total page weight as a single number. The same source notes JavaScript brings a compute/performance cost beyond its transfer size.

Source: [HTTP Archive Web Almanac 2025: Page Weight](https://almanac.httparchive.org/en/2025/page-weight); crawl and dataset context: [Methodology](https://almanac.httparchive.org/en/2025/methodology).

## Workload strata to preserve

The corpus should retain at least these distinctions:

- Resource class: HTML, CSS, JavaScript, JSON/API text, SVG, fonts, and already-compressed or binary controls.
- Object size and role: tiny critical resources, typical assets, large bundles, and dynamically generated responses.
- Delivery/cache state: first visit with no dictionary, warm repeat visit with dictionary cached, stale or missing dictionary, and updated resource versions.
- Resource relationship: standalone objects, sibling assets from one origin, and successive versions of the same asset.
- Browser pipeline: stream arrival and decode interleaved, decode before use, and resources needed for critical rendering.

Do not treat the Almanac's aggregate page weight as a codec corpus. Build a trace/corpus from captured response bodies and metadata, and report byte-weighted and resource-weighted outcomes separately. Include real page sequences where possible so dictionary reuse and cache behavior can be represented. Protect user data and document sampling, retention, and licensing.

## Success measures

The project brief gives decompression performance priority and energy a bonus. For decisions, keep these outcomes distinct:

1. Transferred encoded bytes, including any dictionary bytes and framing/metadata.
2. Time to decode output and CPU time, both per resource and aggregated over a page.
3. User-facing milestones (first useful render / usable page) under controlled network conditions.
4. Peak memory and decoder startup/code footprint.
5. Energy for decoder and complete page load, reported separately where instrumentation allows.

No numeric targets are proposed yet. Set thresholds after corpus characterization and a baseline run, using distributions and per-stratum regressions rather than one average. A large win on repeat visits should not hide worse first-visit behavior.

## Initial inference

Because most median page bytes include images/video and other formats outside the codec's remit, overall page-weight claims must be carefully scoped. For text compression alone, JavaScript and CSS appear to offer a more important volume target than HTML in the median mobile home-page profile; fonts need separate examination because font packaging and internal compression matter. Cross-resource dictionaries could change this balance by amortizing shared code over repeat visits. These are workload hypotheses derived from aggregate measurements, not yet validated against the actual sampled response bytes.
