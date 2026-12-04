# Research plan: compression for the modern web

## Purpose and scope

This document lays out the research to do before choosing a codec design. It is a plan, not a findings report: the links below are starting points from a short scoping search, not a literature review or endorsement of any approach.

The project described in [DESIGN.md](DESIGN.md) prioritizes fast client-side decompression on modern smartphones, with compressed size and energy also in scope. It targets web payloads and HTTP delivery rather than general-purpose archival compression. Research should therefore compare complete page-delivery outcomes, including codec costs and browser integration, instead of treating compression ratio as the only score.

## Questions to resolve

### 1. What should “winning” mean?

- What quantitative goals should we set for bytes transferred, decode latency, CPU time, peak memory, and energy?
- Should the primary objective be time-to-usable-page, time-to-first-render, or decode throughput? How do those measures vary with network quality and device speed?
- What trade-off curve between wire size and decode cost would constitute a meaningful advance over deployed Brotli, gzip, and other relevant baselines?
- How should we weight common, small resources against large resources and full page loads?

### 2. What does the modern web actually send?

- Which resource types dominate transferred bytes and decode work on mobile and desktop: HTML, CSS, JavaScript, JSON, SVG, fonts, or other text formats?
- How much JSON arrives as fetched API data versus inline state embedded inside HTML/JavaScript, and how does that vary between initial page load and interaction-driven use?
- How do payload sizes and compression practices vary by site, page type, geography, and cache state?
- Which assets are already compressed internally or use specialized formats, making HTTP-level recompression unhelpful?
- What representative corpus can be built from real HTTP Archive or browser-captured traffic while respecting privacy, licensing, and reproducibility?
- Should the corpus retain per-resource and page-level structure, repeated resources, and ordering rather than flattening everything into unrelated files?

Starting point: [HTTP Archive Web Almanac 2025: Page Weight](https://almanac.httparchive.org/en/2025/page-weight) and its [methodology](https://almanac.httparchive.org/en/2025/methodology).

### 3. What are the right baselines and prior art?

- How do current Brotli implementations and quality settings perform on actual web payloads, especially in decoding on ARM smartphone cores?
- Which gzip/DEFLATE and Zstandard configurations are relevant deployed or practical comparisons?
- What do fast codecs such as LZ4/Snappy-style designs gain or lose on web text, and where do they sit on the size/decode-speed frontier?
- Which recent academic work, technical reports, conference talks, and production codec changes address fast decoding, asymmetric encode/decode cost, or workload-specific modeling?
- Which benchmark suites are useful, and where do conventional corpora fail to represent modern web traffic?
- How should we make comparisons fair across implementations, compiler settings, hardware, warm/cold cache conditions, and compression levels?

Starting points: [Brotli format specification (RFC 7932)](https://www.rfc-editor.org/info/rfc7932/), [Shared Brotli Data Format (RFC 9841, 2025)](https://www.rfc-editor.org/info/rfc9841/), [Zstandard project and format references](https://facebook.github.io/zstd/), and [Canterbury Corpus](https://corpus.canterbury.ac.nz/).

### 4. Which codec design families merit investigation?

- Can simpler or more predictable match finding reduce decoder branches, dependencies, and memory traffic while retaining useful ratios?
- Which LZ-style window sizes, match lengths, parsing strategies, and block boundaries fit typical web object sizes?
- Could entropy coding be made cheaper to decode through simpler tables, bounded lookup work, or a different coding family?
- What do context modeling and static dictionaries contribute for HTML, CSS, JavaScript, JSON, and common framework output? Can a decoder exploit such structure cheaply?
- Could shared or trained dictionaries across sites/resources help enough to justify distribution, versioning, cache, and privacy costs?
- Are format features such as independent blocks, checkpoints, or framing useful for streaming, parallelism, random access, or error recovery?
- Which ideas are incremental refinements to existing formats, and which warrant a substantially different format?
- What alternatives to the LZ family (for example PPM/context prediction, Burrows–Wheeler transforms, grammar-based methods, and different entropy coders) offer useful ratio/speed trade-offs on actual web payloads?
- Can reversible syntax-aware transforms for HTML, CSS, JavaScript, JSON, or WebAssembly reduce entropy or expose repeated structure without adding expensive parse/serialization work in the browser?
- How should adaptive per-resource codec selection, uncompressed fallback, and precompression at build time be incorporated into the format and deployment strategy?

These are candidate directions only. The later review should connect each one to papers, specifications, implementation evidence, and measurable hypotheses.

### 5. How do transport and browser constraints shape the format?

- How do HTTP content negotiation, `Accept-Encoding`, `Content-Encoding`, caches, CDNs, proxies, and content variants constrain rollout?
- What must a new format provide for streaming decode, incremental rendering, partial content, range requests, and interrupted transfers?
- How do HTTP/2 and HTTP/3 affect practical gains, and how should content compression be distinguished from header compression?
- What browser changes, server support, fallback behavior, and deployment period would a new content coding require?
- Could a format be used first for controlled deployments, precompressed assets, or browser/application-level decoding before broad server negotiation is possible?
- What are the costs and implications of shipping a decoder in a lightly modified browser, including code size, startup time, maintenance, and compatibility?

Starting points: [HTTP Semantics (RFC 9110)](https://www.rfc-editor.org/info/rfc9110/), [HTTP/2 (RFC 9113)](https://www.rfc-editor.org/info/rfc9113/), and [HTTP/3 (RFC 9114)](https://www.rfc-editor.org/info/rfc9114/).

### 6. Can the gains hold on real smartphones, including energy?

- Which device classes, ARM cores, browser builds, thermal states, and operating-system versions should represent “modern smartphone” use?
- How do decode throughput and latency change with small payloads, cold startup, streaming input, contention, and memory pressure?
- What is the energy cost of decompression relative to radio energy saved by transferring fewer bytes, across Wi-Fi and mobile networks?
- How can energy be measured repeatably, separating decoder CPU use from network, browser parsing, rendering, and background activity?
- Which codec properties improve energy in practice: fewer instructions, better cache behavior, less memory bandwidth, lower wall-clock time, or reduced radio activity?
- Can a codec avoid regressions on low-end or thermally constrained devices while improving results on high-end phones?

Starting point: [Deconstructing the Energy Consumption of the Mobile Page Load](https://www3.cs.stonybrook.edu/~anshul/sigm17_recon.pdf). This older study is a pointer to measurement questions, not current device evidence.

### 7. What security and robustness properties are required?

- How can compression side channels arise when attacker-controlled and secret data share a compression context, and what isolation rules or usage restrictions are needed?
- What limits should constrain decoder memory, CPU time, output size, malformed streams, and resource-exhaustion attacks?
- How should the format detect corruption and handle truncation without making common decoding slower?
- What fuzzing, differential testing, and formal specification techniques should be used before browser deployment?

Starting point: the compression security guidance in [RFC 9114, section 10.6](https://www.rfc-editor.org/rfc/rfc9114.html#section-10.6).

### 8. What implementation and evaluation plan will produce credible evidence?

- Which parts of the design should be prototyped first to test the highest-risk assumptions?
- What encoder effort is acceptable if servers can precompress assets, and what changes if content is generated dynamically?
- What exact baselines, input corpus, phone models, browser versions, network profiles, and repetitions are needed for reproducible comparisons?
- How should results report compressed bytes, encoder cost, decoder CPU and wall time, page milestones, peak memory, energy, and uncertainty?
- How can we measure codec-only decode separately from full browser page-load effects without losing the end-to-end result?
- What independent validation, source release, format documentation, and interoperability tests would make a claimed improvement credible?

## Planned research sequence

1. Define the target workloads, success metrics, and fair comparison protocol.
2. Assemble a representative web corpus and characterize its resource types, sizes, and existing encodings.
3. Review deployed codecs, specifications, recent research, and production engineering reports for fast decoding and web-specific compression.
4. Build a map of design options and their predicted effects on size, decode speed, memory, energy, streaming, and deployability.
5. Identify security, protocol, browser, and operational constraints that could rule out otherwise promising ideas.
6. Select a small set of testable hypotheses for prototype evaluation, with milestones for dropping unpromising directions.

## Working notes

The Phase 1 notes live in [`research/README.md`](research/README.md). They record the initial workload framing, comparison protocol, codec-direction assessment, breadth audit, and historical lineage; they are linked so this overview remains an index rather than a duplicate report.

The detailed avenue-by-avenue research pass is indexed at [`research/deep/README.md`](research/deep/README.md). Each avenue has its own note so sources, hypotheses, constraints, and later results can grow without turning this plan into a monolith.

The theory-first next phase is laid out in [`research/next-phase-theory.md`](research/next-phase-theory.md). It prioritizes discovering large web-specific source structure and deriving a new decoder-conscious code, rather than optimizing an existing implementation.

The first source-data result is in [`research/source-structure-screen.md`](research/source-structure-screen.md). It documents a small public-site sample, measured byte and cross-resource structure, limitations, and the next sampling/modeling steps.

The current evidence-based research iteration is in [`research/deep/elimination-review.md`](research/deep/elimination-review.md). It records rejected formulations, directions narrowed to specific workloads, the JSON prevalence-versus-tail distinction, and live hypotheses.

The primary candidate is documented in [`research/deep/component-grammar-candidate.md`](research/deep/component-grammar-candidate.md): a byte-exact, shallow template code with bounded decoder work. Its implementation spike proposal is [`research/spikes/component-grammar-spike.md`](research/spikes/component-grammar-spike.md).

The breadth review is in [`research/phase-1-breadth-audit.md`](research/phase-1-breadth-audit.md). It expands the design space and flags where the initial shortlist was premature.

## Scoping-search notes

The initial web searches surfaced HTTP Archive's 2025 page-weight chapter, the 2025 Shared Brotli RFC, the core HTTP semantics and HTTP/2/3 specifications, Zstandard references, a standard compression corpus, and a mobile page-load energy study. These items informed the questions and links above. No claims about current codec rankings, browser support, or achievable gains are made here; checking those is part of the planned research.
