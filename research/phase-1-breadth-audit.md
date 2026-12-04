# Phase 1: breadth audit of research directions

Back to [research index](README.md) · See the existing [codec direction shortlist](phase-1-directions.md), [workload framing](phase-1-workload.md), and [evaluation protocol](phase-1-evaluation.md).

## Verdict

**Our research is not yet sufficiently expansive to claim we have considered all promising directions.** The existing notes are a reasonable early shortlist for the stated goal, but they center LZ-style coding, shared dictionaries, and mobile decode efficiency. Several of the original plan's intended areas remain questions rather than investigated alternatives. In particular, we have not compared distinct compression families, web-specific reversible transforms, or deployment-level strategies in a systematic way.

This does not mean every family is a sensible product candidate. It means we should map and screen them before concluding that the project is simply “new LZ plus a dictionary.” Some methods may be rejected quickly because they decode too slowly, need too much memory, or fit poorly with browser streaming. That rejection should follow evidence or an explicit fit argument.

## Missing or underdeveloped directions

### A. Broaden the algorithm-family comparison

The notes mention LZ variants, Huffman/FSE, and SIMD, but should explicitly survey:

- **Prediction by partial matching (PPM) and context modeling:** potentially strong text modeling; investigate decoder state, memory, and throughput on HTML/JS/CSS. This is a serious ratio-oriented comparator, not an assumed browser design. A study of PPM highlights the memory/ratio trade-off in its context model. [Compressed Context Modeling for PPM](https://arxiv.org/abs/1211.2636).
- **Burrows–Wheeler transform (BWT) families:** BWT + move-to-front/run-length/entropy coding can expose repeated symbol contexts differently from LZ. Measure decode cost and buffering needs; likely less suitable to streaming but that should be tested, not presumed. An illustrative comparison reports distinct BWT and PPM families alongside LZ-family codecs. [Compression/decompression comparison study](https://pmc.ncbi.nlm.nih.gov/articles/PMC1939857/).
- **Grammar-based compression and phrase dictionaries:** repeated syntax or templates may be represented as reusable grammar rules. Compare static/dynamic dictionary cost, decoder complexity, and update behavior, especially for templated HTML and code bundles.
- **Entropy coding alternatives:** canonical Huffman, arithmetic/range coding, ANS/FSE, and hybrid/raw blocks have different serial dependencies, table sizes, and SIMD opportunities. Treat these as separate knobs from the match finder.
- **Non-LZ predictors / context mixing:** investigate whether a small, bounded predictor helps text enough to justify decoder work. High-end context mixers are probably too expensive for the target, but a constrained version could be screened.
- **Encoder-chosen decode-friendly parsing:** optimize match choices for decoder cost (copy length, back-reference distance, overlap, branch pattern), not only minimum encoded bits. Since static assets can be encoded offline, extra encoder work may buy faster and more regular decode. Bicriteria LZ77 parsing explicitly studies compression versus decompression speed and space trade-offs. [Farruggia et al., SODA 2014](https://epubs.siam.org/doi/10.1137/1.9781611973402.115).

Brotli itself combines LZ77 with context modeling, Huffman coding, and a transformed static dictionary, so “LZ versus non-LZ” is not a complete description of a codec. [Brotli paper](https://research.google/pubs/brotli-a-general-purpose-data-compressor/) · [Brotli static dictionary and transforms in RFC 7932](https://www.rfc-editor.org/info/rfc7932/).

### B. Investigate content-aware reversible transforms

The current plan asks about context models and dictionaries but does not call out transforms that make web syntax cheaper before generic compression:

- Token-aware HTML/XML/JSON transforms: encode common tags, attributes, separators, or key/value structure compactly and reconstruct exact bytes.
- JavaScript/CSS lexical transforms: exploit tokens and repeated identifiers while preserving exact source. Measure parsing/serialization overhead and whether minifiers already capture the available redundancy.
- Static and trained dictionaries by language, framework, or content type, plus Brotli's word transforms and per-site dictionaries.
- Binary/text representation choices for structured data, including existing standards such as CBOR/EXI where applicable, with a careful accounting of application-level compatibility and conversion costs.
- Evaluate UTF-8/token-level, byte-level, and word-level modeling, including multilingual and non-ASCII content.

These strategies could improve ratio but introduce parser complexity, content-type detection, and canonicalization risks. Their most plausible form may be optional preprocessing in the server/build pipeline with a simple browser inverse transform.

### C. Treat redundancy at multiple scopes

Shared dictionaries are one instance of a wider question. Compare:

- Within-resource repetition (ordinary LZ references and phrase reuse).
- Across resources and page loads (shared dictionaries and cached prior versions).
- Delta coding between versioned assets, generated API responses, templates, and application bundles.
- Cross-request dictionaries at the origin versus user-specific/client-cached dictionaries.
- Dictionary training/update strategies: generic web-wide, content-type, site-specific, version-family, or dynamically selected; assess cache hit rate, staleness, dictionary shipping amortization, and privacy.

RFC 9842 standardizes dictionary transport with `dcb` (Dictionary-Compressed Brotli) and `dcz` (Dictionary-Compressed Zstandard), including cache variation and dictionary negotiation details. This makes dictionary transport a concrete standards-based path; actual client and infrastructure support still needs a measured support matrix. Chrome has documented a production deployment, while ordinary `zstd` content coding is now supported in Chrome 123, Firefox 126, and Safari 26.3 (with Safari support tied to newer OS releases). [RFC 9842](https://www.rfc-editor.org/rfc9842.html) · [Chrome deployment account](https://developer.chrome.com/blog/search-compression-dictionaries) · [Chrome 123](https://developer.chrome.com/blog/chrome-123-beta) · [Firefox 126](https://www.mozilla.org/en/firefox/126.0/releasenotes/) · [Safari 26.3](https://webkit.org/blog/17798/webkit-features-for-safari-26-3/).

### D. Expand the systems and format design space

Algorithm choice alone is insufficient for the project goal. Research:

- **Block size and restart points:** independent blocks can support early output, bounded memory, random access, fault recovery, or parallel decode at the cost of ratio and metadata.
- **Progressive/streaming decode:** whether the browser can parse/render useful prefixes before the full object arrives; interaction with block boundaries and LZ history.
- **Parallel decode:** parallelize independent resources and blocks; test whether within-resource parallelism pays off for typical web object sizes. GPU decode remains an option to screen, not reject without evidence.
- **CPU-aware implementation:** ARM NEON/SIMD paths, scalar fallback, branch behavior, cache footprint, memory copies, and energy per output byte. Evaluate heterogeneous big/little cores and throttled states.
- **Asymmetric encode/decode:** since static web assets can be compressed at build/deploy time, consider slower encoder searches, parse optimization, or content-specific model selection to produce streams that decode faster. Dynamic responses need a separate operating point.
- **Decoder and format footprint:** code size, startup, allocations, memory bounds, and browser maintenance cost are first-class constraints.

### E. Expand deployment and representation strategies

- Select encoding per resource and request based on size, type, client support, network estimate, cache state, and CPU budget; include identity for tiny or already compressed files.
- Compare on-the-fly compression with build-time precompression and CDN edge recompression. Encoder cost may be low priority for static assets but critical for dynamic responses.
- Consider a family of profiles or levels under one format, with explicit fast-decode and dense modes, versus one universal stream.
- Explore migration paths: a content coding negotiated over HTTP, a browser built-in decoder, or a controlled application/browser experiment. Quantify rollout and interoperability constraints.
- Model compression against TLS record framing, HTTP/2/3 delivery, cache keys, content negotiation, and object fetch concurrency, while keeping header compression separate from body compression.

### F. Make workload coverage more adversarial and representative

The workload note appropriately emphasizes text bytes, but the corpus should also ask about:

- Wasm modules and other binary but structured web assets; SVG; source maps; JSON/API bodies; service-worker and offline-cache resources.
- Tiny resources where headers and framing dominate; large bundles; dynamically generated responses; compressible and incompressible controls.
- Cold versus warm page visits, resource updates, stale dictionaries, cache eviction, and offline/resume behavior.
- Mobile-first critical path versus full-page total; weak radio/network versus fast network and slow CPU versus fast CPU.
- Charset, minification/bundling, existing format-level compression, and server/CDN compression settings.

The HTTP compression guide distinguishes media-format, end-to-end, and hop-by-hop compression and cautions that recompressing already-compressed formats can add overhead without benefit. That is a reason to make codec selection and identity fallback explicit. [MDN: Compression in HTTP](https://developer.mozilla.org/en-US/docs/Web/HTTP/Guides/Compression).

## What to pursue versus what to screen

| Direction | Suggested treatment now | Why |
|---|---|---|
| Shared dictionary / version delta | **Pursue early** | Standards-based, web-specific redundancy; measure first visit and repeat visits separately. |
| Decode-oriented LZ/entropy design | **Pursue as core algorithm track** | Closest to stated goal; retain optimized Brotli baseline and compare independent design knobs. |
| Content-aware reversible transforms | **Screen early on corpus samples** | Could exploit syntax not captured by generic byte codecs; decoder and compatibility cost uncertain. |
| PPM / context models | **Benchmark representative bounded variants** | Tests whether web text gains from stronger modeling justify decode and memory expense. |
| BWT and grammar methods | **Literature review plus small representative tests** | Distinct families currently absent; assess buffering, ratio, and decode speed before deeper work. |
| Entropy coding, block independence, SIMD | **Design-space dimensions for core track** | Likely interactions; measure separately and in combinations. |
| GPU / broad context mixing / huge windows | **Keep on the map; low-cost screen only** | Potential mismatch with small streaming resources, but no evidence yet to close them categorically. |
| Adaptive per-resource selection / identity fallback | **Include in system design** | A single codec need not be the best choice for every asset or client state. |

## Updated initial conclusion

The two-track conclusion remains useful, but is too narrow as a full research map. Keep dictionary transport and a decode-oriented codec as lead tracks, and add a **third screening track for web-aware transforms and non-LZ families**. Also test encoder-side parse optimization as a distinct tactic: it may preserve a simple decoder while spending more offline effort to improve its decode path. Begin the broader screens with a representative corpus slice rather than attempting to engineer every method. The algorithm track should be decomposed into matching/prediction, entropy coding, transforms/dictionaries, framing/blocking, and implementation architecture so each hypothesis can be tested independently.

Do not use the current “defer GPU” or “defer large windows” phrasing as a settled finding: downgrade them to low-priority screening questions until corpus and device measurements justify exclusion. The aim is breadth of consideration followed by ruthless, evidence-based down-selection.

## Scoping sources

- [RFC 7932: Brotli](https://www.rfc-editor.org/info/rfc7932/) — static word dictionary and transforms; format details.
- [RFC 9841: Shared Brotli](https://www.rfc-editor.org/info/rfc9841/) — shared/custom dictionaries, larger windows, container.
- [RFC 9842: Compression Dictionary Transport](https://www.rfc-editor.org/info/rfc9842/) — HTTP mechanisms for `dcb` and `dcz`.
- [Brotli: A General-Purpose Data Compressor](https://research.google/pubs/brotli-a-general-purpose-data-compressor/) — analysis of a web-targeted hybrid design.
- [PPM compressed-context modeling](https://arxiv.org/abs/1211.2636) — model memory/ratio trade-off.
- [Compression/decompression comparison study](https://pmc.ncbi.nlm.nih.gov/articles/PMC1939857/) — an illustrative evaluation of LZ, PPM, and BWT-derived techniques (not a modern web benchmark).
- [MDN: Compression in HTTP](https://developer.mozilla.org/en-US/docs/Web/HTTP/Guides/Compression) — high-level distinction among media, end-to-end, dictionary, and hop-by-hop compression.
- [Chrome compression dictionary deployment](https://developer.chrome.com/blog/search-compression-dictionaries) — real deployment example, useful but vendor-specific.
