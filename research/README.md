# Research notes

This folder contains the evolving research record for the web compression project. The top-level [RESEARCH.md](../RESEARCH.md) remains the broad research-question map; [DESIGN.md](../DESIGN.md) states the project brief.

## Phase 1: framing and direction selection

1. [Workload and target metrics](phase-1-workload.md) — what part of web delivery this codec can affect and which outcomes matter.
2. [Codec directions](phase-1-directions.md) — initial comparison of where research and prototypes should focus.
3. [Evaluation protocol](phase-1-evaluation.md) — a proposed basis for fair, end-to-end measurement.
4. [Breadth audit](phase-1-breadth-audit.md) — a review of omitted technique families and system-level strategies.
5. [Historical lineage](compression-history.md) — foundational and less-followed work, including Xerox PARC reports.

## Deep research notes

The current literature and design-space pass is indexed in [`deep/README.md`](deep/README.md). It separates the broad avenues into focused notes, with evidence, plausible combinations, and questions that still need empirical answers.

The latest evidence-based elimination pass is [`deep/elimination-review.md`](deep/elimination-review.md). It distinguishes directions rejected for this project from those narrowed to larger assets, repeat visits, or later API traffic.

The chosen candidate and its research rationale are in [`deep/component-grammar-candidate.md`](deep/component-grammar-candidate.md). The corresponding clean-room implementation proposal is [`spikes/component-grammar-spike.md`](spikes/component-grammar-spike.md).

Implementation proposals are indexed in [`spikes/README.md`](spikes/README.md). They are decision experiments rather than commitments to a browser format.

## Initial conclusion

Prioritize two connected tracks:

- **Track A: measure cross-resource redundancy, especially on repeat visits and versioned assets.** Shared dictionaries remain a credible systems track, but the first cold-page sample found only about 3% extra savings from same-origin history. It is no longer the presumed cold-visit breakthrough; its value depends on real cache hit rates, stable resource families, browser/server coverage, and safe dictionary lifecycle.
- **Track B: investigate a decode-oriented codec or profile for ordinary per-resource delivery.** Make decode simplicity and mobile CPU/memory cost central design criteria, with LZ-style matching and low-cost entropy decoding as hypotheses. Brotli is already explicitly designed for Internet decoding constraints; therefore a new codec must demonstrate end-to-end gains over a tuned Brotli baseline, not merely beat a weak decoder or synthetic benchmark.
- **Track C: screen web-aware transforms and non-LZ families.** Compare syntax-aware reversible transforms and bounded PPM/context, BWT, and grammar-based approaches on a representative corpus slice to determine whether the promising ratio gains justify decode and implementation cost.

Use existing codecs as controls and borrow design ideas (including LZ4-like simple decoding and Zstandard-style entropy coding) rather than assume either is a web replacement. Keep large-window and GPU approaches on the map as low-priority screens rather than ruled-out directions. Energy should remain a measured objective, not an assumed consequence of fewer bytes or fewer instructions.

These are provisional directions, not final codec decisions. The latest review has rejected a few specific formulations, while keeping broader families available for targeted evidence and experiments. The lead theory track is now byte-preserving component/structure coding with bounded decode work, alongside fuller capture of API/JSON and repeat-visit workloads. The key next gate is representative corpus characterization followed by matched decode and page-load measurements on phones.

The [historical lineage](compression-history.md) adds another important qualification: some strategies we described as modern or speculative have long precedents. Xerox PARC's finite-window work, textual substitution schemes, and earlier shared-dictionary HTTP experiments should be treated as prior art to understand and learn from, not rediscovered.

One especially relevant extension from the historical review is **encoder-side decode-cost-aware parsing**: choose LZ matches that make the decoder faster or more regular, even if the encoder spends more work and/or the bitstream gives up a little ratio. This differs from only optimizing decoder implementation and is well suited to precompressed static assets.
