# Historical lineage and older directions worth revisiting

Back to [research index](README.md) · See the [breadth audit](phase-1-breadth-audit.md) for the current algorithm map and [directions](phase-1-directions.md) for project priorities.

## Scope note

“All possible avenues” cannot be literally exhausted: compression is an open-ended design space, and ideas can be combined in many ways. This note gives a historically anchored map of major branches and deliberately includes work that was not continued into mainstream web formats. It is a source list and screening map, not a claim that every historical paper has been read. Work dated to the Xerox PARC era is treated as prior art; it is not assumed to be a deployed algorithm or directly applicable to lossless HTTP body coding.

The distinction matters: Xerox PARC did publish both a 1981 report called *Trellis Data Compression* and a 1989 report called *Data Compression with Finite Windows*. The former concerns trellis methods developed for predictive quantization and vector quantization, which are generally lossy and outside our exact-reconstruction objective. The latter is directly relevant: it studies adaptive, invertible compression in the Lempel–Ziv textual-substitution family with finite sliding windows. [PARC report digest, Trellis (1981)](https://f6.erista.me/files/bitsavers/pdf/xerox/parc/techReports/CSL-91-12_CSL_Technical_Reports_Digest_1973-1991_199111.pdf) · [Fiala & Greene, *Data Compression with Finite Windows* (1989)](https://www.bitsavers.org/pdf/xerox/parc/techReports/CSL-89-3_Data_Compression_with_Finite_Windows.pdf).

## Milestones and lessons

| Period / work | Core idea | Why it belongs in our review |
|---|---|---|
| Shannon (1948), Huffman (1952), and related source coding | Assign codes from symbol probabilities; prefix codes give simple decoding, while arithmetic coding can approach model entropy more closely. | Entropy coding is a distinct design axis from match finding. Compare code density, dependency depth, tables, and decoder cost. |
| Ziv–Lempel (1977, 1978) | Universal sequential compression through textual substitution; the first two papers seed the major LZ77/LZ78 families. | Establishes match references, sliding-window versus growing dictionaries, causality, and the roots of codecs still used in browsers. [1977 paper](https://ieeexplore.ieee.org/abstract/document/1055714/authors) |
| Xerox PARC, *Trellis Data Compression* (1981) | Iterative design of tree/trellis codes matched to a source; report description centers adaptive delta modulation and predictive/vector quantization. | Mostly a lossy-coding branch, so not a direct codec candidate. Retain as a reminder to define lossless constraints and distinguish compression of media payloads from exact HTTP body coding. [PARC technical-report digest](https://f6.erista.me/files/bitsavers/pdf/xerox/parc/techReports/CSL-91-12_CSL_Technical_Reports_Digest_1973-1991_199111.pdf) |
| Storer–Szymanski (1982), *Data Compression via Textual Substitution* | A general “macro scheme” model: repeated patterns are replaced by pointers, which may refer to prior text, the original string, or an external dictionary. | The conceptual ancestor to local references, phrase dictionaries, and cross-resource dictionary coding; use its framework to avoid treating these as unrelated tricks. [JACM article](https://doi.org/10.1145/322344.322346) |
| Welch (1984), LZW | Dictionary coding intended for high-performance system use; transparent compression and practical integration are explicit concerns. | The paper explicitly identifies runtime speed, different redundancy types, and variable compressed block sizing as system constraints. It frames a decoder-first systems question that still applies. [Paper PDF](https://pages.cs.wisc.edu/~markhill/restricted/computer84_lzw.pdf) |
| Cleary–Witten (1984), PPM | Adaptive prediction from partial matches / variable-order contexts, usually paired with arithmetic coding. | A fundamentally different path from LZ match emission; investigate bounded-memory/order variants as a ratio-oriented control and understand why they are not common browser decoders. [Paper scan](https://par.cse.nsysu.edu.tw/resource/paper/2024/241217/Data_Compression_Using_Adaptive_Coding_and_Partial_String_Matching.pdf) |
| Fiala–Greene, Xerox PARC (1989), finite windows | Adaptive invertible LZ-style coding with explicit bounded windows and cyclic suffix-tree maintenance. | Directly adjacent to our aim. The authors analyze compression/decompression trade-offs and codeword selection; evaluate the design principles, not necessarily the historical implementation. [PARC report](https://www.bitsavers.org/pdf/xerox/parc/techReports/CSL-89-3_Data_Compression_with_Finite_Windows.pdf) · [CACM record](https://dblp.dagstuhl.de/pid/58/6779.html) |
| Farruggia et al. (2014), bicriteria LZ77 parsing | Choose among LZ77 parses to minimize compressed size subject to a decode-time bound, or vice versa. | A particularly direct precedent for spending encoder effort to optimize the client decode point; this is not simply “write faster decoder code.” Revisit with modern smartphone cost models and web objects. [SODA paper](https://epubs.siam.org/doi/10.1137/1.9781611973402.115) · [arXiv version](https://arxiv.org/abs/1307.3872) |
| Burrows–Wheeler (1994) and block sorting | Reversible block transform groups similar contexts, then simple MTF/run-length/entropy coding compresses the result. | It is not LZ and historically offered LZ-like speed with statistical-model-like ratios in the paper's experiments; its block buffering is a key question for web streaming. [Original report](https://www.mit.edu/~6.454/www_fall_2002/bwt/burrowswheeler94.pdf) |
| 1990s onward: grammar / macro compression (Sequitur, Re-Pair, LZ-End and relatives) | Infer reusable phrases or a grammar, sometimes enabling random access over compressed text. | May fit repeated templates and versioned assets. A static build-time encoder can afford expensive grammar inference; browser decoder complexity and index/metadata costs need screening. [Grammar-compressed random access paper](https://epubs.siam.org/doi/abs/10.1137/130936889) |
| 1990s–2000s: PAQ, context mixing, high-order statistical compressors | Combine predictions from many contexts/models and arithmetic-code the result. | A useful upper-bound family for text density and predictor ideas; likely poor decode speed/memory for phones, but test small or distilled models rather than dismiss the whole branch. [PPM/context-model memory study](https://arxiv.org/abs/1211.2636) |
| 1990s onward: fast LZ derivatives (LZO, LZRW, Snappy, LZ4 and related formats) | Restrict search and/or use simple token layouts for very fast decode. | Relevant low-latency endpoint and design source; a new format must improve materially on this family or beat its ratio while keeping similar decode cost. [LZ4 format references](https://github.com/lz4/lz4/tree/dev/doc) |
| W3C Efficient XML Interchange (EXI), 2014 | Grammar- and schema-informed compact event representation, with an optional DEFLATE step. | Important counterexample to generic byte compression: structured data may be represented more directly. Investigate JSON/HTML analogues, while accounting for semantic conversion and ecosystem compatibility. [W3C EXI Recommendation](https://www.w3.org/TR/exi/) |
| HTTP/2 HPACK and HTTP/3 QPACK | Stateful compression of headers, with design adapted to transport ordering and head-of-line constraints. | Not a replacement for body compression, but a valuable precedent for state, synchronization, privacy, memory limits, and protocol-specific encoding. [HPACK RFC 7541](https://httpwg.org/specs/rfc7541.html) · [QPACK RFC 9204](https://www.rfc-editor.org/info/rfc9204/) |
| Shared Dictionary Compression for HTTP (SDCH), Chromium history beginning in 2008; Compression Dictionary Transport (RFC 9842, 2025) | Reuse cached/prior resources as dictionaries across responses. | Direct precedent and cautionary tale. Chrome's account says SDCH was disabled after security concerns including oracle-style side channels; modern standardized transport adds explicit negotiation and restrictions. Study what changed in the threat model, lifecycle, deployment friction, and performance. [Chromium SDCH source README](https://chromium.googlesource.com/chromium/src/%2B/f867673f2/net/sdch/README.md) · [Chrome history / current deployment](https://developer.chrome.com/blog/search-compression-dictionaries) · [RFC 9842](https://www.rfc-editor.org/info/rfc9842/). |

## Older ideas that should become explicit screening tracks

### 1. Finite-window and parse optimization (Xerox PARC connection)

The PARC 1989 finite-window paper is especially pertinent because our original question was essentially revisiting a longstanding trade-off: how a compression format can remain decodable with bounded memory while its encoder spends more work finding a good parse. Examine its window maintenance, copy/literal decisions, greedy versus dynamic parse, and ratio bounds. Re-express the questions with current ARM cores, modern memory hierarchies, and web resource sizes. Do not claim that the old suffix-tree approach itself is a good implementation today.

### 2. Predictor and statistical coding lineages

Build a compact lineage map across fixed Huffman, adaptive Huffman, range/arithmetic coding, PPM, finite-context models, context mixing, ANS/FSE, and hybrid literal/sequence coding. For each, note serial dependency, model state, warm-up cost, decode tables, and suitability for independent blocks. Historical “best compression” methods are worth studying for model ideas and upper bounds even if their full decoder is inappropriate for a mobile browser.

### 3. Transform and block-sort lineages

Screen BWT/MTF/RLE, move-to-front and zero-run transforms, byte-pair/grammar substitutions, delta transforms, and syntax-aware transforms. Evaluate block-size overhead and whether the transformed stream can be decoded incrementally. BWT in particular is a block method; the original report states that useful compression needs blocks of several kilobytes, which could be a poor fit for tiny critical assets but may suit large bundles.

### 4. Macro schemes and external dictionaries

Use Storer–Szymanski's macro-scheme formulation to unify prior-text references, static phrase dictionaries, dynamic phrase sets, and external dictionaries. Then compare with the web-specific lifecycle: pre-shipped dictionary, cached previous version, site-wide template, framework/library dictionary, and per-user/application-specific context. The question is not only which dictionary compresses best, but who pays to acquire it, how it is invalidated, and whether contexts create security or privacy risks.

### 5. Structured encodings and semantic transforms

Study EXI and other XML binary encodings, schema-informed grammars, JSON binary representations, token coding for HTML/JS/CSS, font formats such as WOFF2, and existing formats with internal compression. Treat them as possible transformations or alternative representations, not all as transparent HTTP content-codings: conversion cost, exact byte reconstruction, source maps/debuggability, content-type semantics, and compatibility may dominate.

### 6. Historical deployment failures and non-codec constraints

The legacy SDCH line is a required case study before recommending broad shared contexts. Compare SDCH's semantics and deployment assumptions with RFC 9842's standard mechanism and protections. Also separate header compression (HPACK/QPACK), body content-coding, file-format compression, and hop-by-hop link compression; these operate at different layers and should not be conflated in benchmark claims.

## Broad algorithm taxonomy for the eventual survey

Every candidate can be placed along independent axes rather than filed under one flat list:

- **Prediction / match model:** no predictor; fixed/adaptive symbol model; finite-context/PPM/context mixing; LZ77 sliding window; LZ78/LZW phrase dictionary; static dictionary; grammar/macro; cross-resource delta; domain-specific grammar.
- **Transform:** none; run-length; BWT/block sorting; MTF; byte/word/Unicode/token transform; delta/XOR; schema/grammar serialization; domain-specific transform.
- **Entropy coding:** fixed-width/raw; unary/Golomb/Rice; Huffman (fixed, canonical, adaptive); arithmetic/range; ANS/FSE; hybrid coding or stored blocks.
- **Framing / execution:** whole stream or independent blocks; linked or independent history; restart points; indexes; checksums; progressive streaming; random access; parallel blocks; decode state and memory bounds.
- **Encoder/decoder balance:** one-pass online; bounded streaming; offline expensive parse; trained/shared models; static asset versus dynamic-response operating points.
- **Deployment scope:** within file; across files; across versions; across page visits; across an origin; per connection; per representation/content type.
- **Data fidelity:** exact bytes; semantically equivalent transformed content; lossy media. The main product target is exact HTTP body reconstruction; semantic transforms must prove reversible behavior or explicitly be considered a separate product direction.

This taxonomy is the working definition of “broad enough to screen.” It still cannot enumerate every paper, coding variant, specialized media codec, or hardware accelerator. It does prevent our next review from overlooking a major family or layer.

## Initial implications for project priorities

1. Add the Xerox PARC finite-window work and Storer–Szymanski macro schemes to required foundational reading before specifying a new format.
2. Add explicit screening for BWT, PPM/context modeling, grammar-based coding, and syntax-aware representations; compare small prototypes or published measurements against the mobile constraints.
3. Retain Trellis Data Compression as historical context only unless the project scope expands to lossy media or transform-domain coding.
4. Treat statistical/context-mixing codecs as ratio-oriented bounds and sources of distilled ideas; do not assume the heavy full models are deployable.
5. Treat old shared-dictionary HTTP systems as both prior art and a security/deployment lesson. Any modern dictionary strategy must include cold-cache cost, cache variation, dictionary invalidation, and side-channel boundaries.
6. Do not define the candidate set as “new LZ.” A practical winner could be an encoder-only parse strategy, a reversible preprocessing transform plus a simple decoder, a block-wise hybrid, or a dictionary deployment policy around existing codecs.

## Historical sources cited above

- [Ziv & Lempel, 1977](https://ieeexplore.ieee.org/abstract/document/1055714/authors)
- [Storer & Szymanski, 1982](https://doi.org/10.1145/322344.322346)
- [Welch, 1984](https://pages.cs.wisc.edu/~markhill/restricted/computer84_lzw.pdf)
- [Cleary & Witten, 1984](https://par.cse.nsysu.edu.tw/resource/paper/2024/241217/Data_Compression_Using_Adaptive_Coding_and_Partial_String_Matching.pdf)
- [Fiala & Greene, 1989 / Xerox PARC CSL-89-3](https://www.bitsavers.org/pdf/xerox/parc/techReports/CSL-89-3_Data_Compression_with_Finite_Windows.pdf)
- [Farruggia et al., 2014 / bicriteria LZ77 parsing](https://epubs.siam.org/doi/10.1137/1.9781611973402.115)
- [Burrows & Wheeler, 1994](https://www.mit.edu/~6.454/www_fall_2002/bwt/burrowswheeler94.pdf)
- [W3C EXI](https://www.w3.org/TR/exi/)
- [RFC 9842: Compression Dictionary Transport](https://www.rfc-editor.org/info/rfc9842/)
