# Deep research: avenue index

This is a working literature review and opportunity map, not a codec selection. The scope is lossless delivery of modern web resources, with decode time, end-to-end page speed, energy, wire bytes, memory, and deployability considered together. “Exhaustive” is used in the practical sense of covering the major independent design axes and historical families; the space of possible codecs and combinations is unbounded.

The recommended next phase is theory-first and is specified in [next-phase-theory.md](../next-phase-theory.md). The shortlist below is provisional; it should be replaced by a new algorithm hypothesis only after the corpus shows large, exploitable structure and a low-cost reconstruction path.

The first, explicitly exploratory source-structure measurement is in [source-structure-screen.md](../source-structure-screen.md). It points toward cross-representation component grammar as a new hypothesis and downgrades cross-resource dictionaries as a cold-visit breakthrough on the sampled sites.

The evidence-based cuts and continuing directions are recorded in [elimination-review.md](elimination-review.md). It rejects exact shortest-grammar search, DOM round-tripping for byte-exact input, full LLM decoding on the phone, and cross-resource history as the lead cold-page hypothesis, while retaining scoped or approximate versions where evidence does not support a general rejection.

The selected primary candidate is developed in [component-grammar-candidate.md](component-grammar-candidate.md). Its bounded, byte-exact template design and the decision gates for testing it are intentionally narrower than a general grammar compressor.

## Findings by avenue

1. [LZ families and decode-aware parsing](avenue-lz-parse.md) — finite windows, LZ encoders, match parsing, output copies, and offline optimization.
2. [Statistical, transform, and grammar methods](avenue-models-transforms-grammar.md) — Huffman/arithmetic/ANS, PPM, BWT, grammar compression, and context mixing.
3. [Web-aware and structured representations](avenue-web-structured.md) — content transforms, XML/JSON, fonts, Wasm, and semantic versus byte-exact conversion.
4. [Shared context, dictionaries, and deltas](avenue-shared-contexts.md) — reuse across files, page visits, resource versions, and cached client data.
5. [Framing, streaming, access, and parallelism](avenue-framing-parallel.md) — blocks, restart points, progressive decode, SIMD/GPU and decoder state.
6. [Mobile runtime, energy, and workload strategy](avenue-mobile-energy.md) — what page-level measurements say and how to avoid misleading codec-only claims.
7. [Security and deployment constraints](avenue-security-deployment.md) — compression side channels, HTTP negotiation, cache/CDN behavior, and rollout pathways.
8. [Learned models, hardware, and residual strategies](avenue-learned-and-hardware.md) — neural predictors, CPU/GPU accelerators, caching and adjacent byte-saving approaches.

## Current synthesis

The most interesting result is that there need not be one “new compression algorithm” lever. Plausible wins exist at several separable layers:

- **Encoder choice:** richer search, parse optimization for decode cost, syntax/model selection, and offline dictionary/grammar inference.
- **Representation:** standard byte coding versus reversible token/structure transforms or already-specialized formats.
- **State scope:** within an object, independent block, resource family, prior version, or page-visit cache.
- **Execution and delivery:** output dependency, framing, streaming, concurrency, cache state, and CPU/network-aware choice.
- **Shared prediction resources:** trained dictionaries, compact models, and potentially distilled learned predictors; full LLM models are a ratio frontier but currently appear too costly for browser decode.

An updated deployment fact sharpens the first comparison: ordinary Zstandard `Content-Encoding` is now supported in Chrome 123, Firefox 126, and Safari 26.3 (Safari support depends on the matching newer OS). Thus, for at least one fast modern baseline, research can ask whether improved parsing, parameters, transforms, or framing provide enough value without requiring a new browser coding token. Dictionary-based `dcb`/`dcz` remain a separate support and deployment question. [Chrome](https://developer.chrome.com/blog/chrome-123-beta) · [Firefox](https://www.mozilla.org/en/firefox/126.0/releasenotes/) · [Safari](https://webkit.org/blog/17798/webkit-features-for-safari-26-3/) · [RFC 9842](https://www.rfc-editor.org/rfc/rfc9842.html).

The next lead candidates are (a) decode-cost-aware phrase/grammar selection, (b) byte-preserving web syntax transforms, and (c) capturing JSON/API traffic before deciding its importance. Cross-resource/version dictionaries remain for repeat-visit evaluation, but the small cold-page sample does not support them as the presumed breakthrough. BWT, GPU decoding and large learned models are narrowed to workload-specific controls; compact predictors, PPM and approximate grammars remain open. A decisive design comparison needs a captured web corpus and modified-browser phone runs; existing literature alone cannot establish a winner.

## Review discipline and evidence status

- Standards and primary technical papers are preferred. Vendor reports and historical mobile measurements are labeled as workload-specific evidence, not universal performance claims.
- Published numbers are not pooled when hardware, corpus, codec level, output metrics, or test path differ.
- Candidate directions are not ranked as “best” until they have been tested on real web resources and representative phone hardware.
- Research that is unsuitable as a direct content codec may still contribute ideas: WOFF2 is a strong precedent for content-aware reversible preprocessing; HTTP field compression teaches state/ordering/security; BWT and PPM provide distinct source-model controls.

## Current gaps before a design decision

1. Build and characterize the actual corpus: representation sizes, resource order, repeated versions, dictionary hits, streaming behavior, and existing compression.
2. Obtain a matched baseline of Brotli, Zstandard, gzip, LZ4/Snappy-class codecs, and identity on modified-browser phones.
3. Prototype only after profiling identifies which part is expensive: entropy decoding, literal handling, match expansion, memory copies, startup/allocation, or network wait.
4. Run a security and standards review for any cross-request state or new `Content-Encoding` before deployment claims.
5. Refresh the browser/OS/CDN matrix regularly; Safari's Zstd release notes and a newly filed HTTP/1.1 interaction bug show that nominal algorithm support and reliable deployment are different questions. [WebKit bug 311087](https://bugs.webkit.org/show_bug.cgi?id=311087).
