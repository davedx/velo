# Phase 1: proposed evaluation protocol

Back to [research index](README.md) · See [workload framing](phase-1-workload.md) and [codec directions](phase-1-directions.md).

## Comparison matrix

Use a fixed set of original response bodies and preserve origin, resource type, size, sequence, and cache relationships where permitted. Compare:

- Identity (no content compression) as a transfer/decode reference.
- gzip/DEFLATE and Brotli at representative server settings, including an optimized Brotli baseline.
- Zstandard where the browser/runtime path can be evaluated fairly.
- A fast LZ baseline such as LZ4.
- Dictionary-enabled Brotli / Compression Dictionary Transport, with first-visit, warm-dictionary, and stale/missing dictionary cases.
- Each experimental candidate with all framing, dictionary, and metadata bytes counted.

Do not compare a highly optimized experimental decoder to an unoptimized baseline implementation. Record versions, compiler flags, architecture-specific code paths, and encoder settings. Verify exact output equivalence for every resource.

## Staged measurements

1. **Corpus characterization:** encoded/unencoded sizes, types, percentiles, repetition, and cross-version similarity.
2. **Codec microbenchmarks on phones:** decode latency, throughput, CPU time, peak memory, startup overhead, and streaming behavior for each stratum.
3. **Controlled page replay:** same pages under reproducible network profiles, cold/warm cache states, and repeat visits; collect decode timing and page milestones.
4. **Energy:** measure decoder-only and end-to-end page energy separately where reliable device instrumentation exists; report device, OS, thermal and battery conditions, repetitions, and uncertainty.
5. **Robustness:** malformed/truncated streams, output limits, memory limits, dictionary mismatch, and security review before browser-facing experiments.

## Reporting rules

- Report wire bytes including dictionary transfer and protocol overhead, plus amortized bytes across defined visit counts.
- Report medians and tail behavior by resource type and page; show regressions alongside aggregate wins.
- Separate codec decode time from script parsing/execution, style/layout, and network time, while retaining full-page metrics.
- State if results use native code, modified browser code, WebAssembly, or another path; include decoder code size and startup cost.
- Repeat phone runs across at least one constrained and one recent device class before generalizing to “smartphones.”
- Treat energy as an empirical result and disclose instrumentation limits.

This protocol is a proposal to refine after the corpus and available device lab are known; it is not a completed benchmark or a declaration of numerical targets.
