# Avenue 1: LZ families and decode-aware parsing

Back to [deep research index](README.md) · Historical sources: [compression lineage](../compression-history.md).

## Why revisit LZ if Brotli already uses it?

The relevant question is not merely “can we invent another LZ codec?” It is whether web assets can be encoded so the decoder does less dependent work per output byte, with acceptable encoded size. LZ77 turns repeated strings into back-references and has a simple causal decoder, but its reference layout, codeword choices, output-copy behavior, and match parse determine parallelism and speed. Huffman or ANS adds another independent decoding layer. Brotli combines LZ77 with context modeling, a built-in transformed dictionary, and Huffman coding; therefore improvements could come from one carefully isolated component without discarding the entire design.

The project's static resources are often compressed at build time and then decoded repeatedly by clients. This asymmetry permits costly encoder-side search and optimization as long as the decoder stays bounded, robust, and small. Dynamic responses need a different operating point, perhaps a faster encoder or a server-side decision to use another coding.

## Historical work with direct relevance

- Ziv and Lempel's 1977/1978 sequential compression papers established textual-substitution families that evolved into sliding-window and growing-dictionary methods. [1977 paper](https://ieeexplore.ieee.org/abstract/document/1055714/authors)
- Xerox PARC's Fiala–Greene finite-window work (1989) studied adaptive invertible coding with a bounded recent-history window, cyclic suffix-tree maintenance, and trade-offs in compression time, expansion time, storage and ratio. It also compared a one-pass phrase-selection policy with a dynamic-programming optimum, reporting a small gap on tested files and proving a bound for the studied policy. It is prior art for bounded state and encoder/decoder asymmetry; its suffix-tree encoder is not a recommendation for a modern implementation. [Original report](https://www.bitsavers.org/pdf/xerox/parc/techReports/CSL-89-3_Data_Compression_with_Finite_Windows.pdf)
- Farruggia et al.'s Bicriteria LZ77 Parsing (SODA 2014) formalizes choosing a parse that minimizes compressed bits under a decompression-time bound, or minimizes decode time under a size bound. This most directly matches the project's willingness to trade size for speed. Their model/results need translation to modern out-of-order mobile CPUs and current web corpora. [Paper](https://epubs.siam.org/doi/10.1137/1.9781611973402.115) · [preprint](https://arxiv.org/abs/1307.3872)
- Zstandard and LZ4 show useful points on the practical design frontier. RFC 8878 describes independent frames, bounded streaming and LZ/FSE/Huffman machinery; LZ4 explicitly favors a simple, fast block decoder. They provide implementation and format controls, not evidence of superiority on web text. [Zstandard RFC](https://www.rfc-editor.org/rfc/rfc8878.html) · [LZ4 block format](https://android.1.googlesource.com/platform/external/lz4/%2B/HEAD/doc/lz4_Block_format.md)

## Hypotheses to test

### H0: Improve the stream before inventing a coding token

Current Chrome, Firefox and Safari releases can already decode ordinary Zstandard responses. First ask how much client time can be saved by choosing different legal Zstandard sequences, block types, entropy tables, window sizes, and frame boundaries while retaining the standard decoder and `Content-Encoding: zstd`. This isolates encoder decisions from the much higher deployment cost of a new decoder. Repeat the question for Brotli where suitable encoder controls exist. Compare stock encoder settings, a slower offline encoder search, and any decode-cost objective on the same assets. If a standard format cannot express the desired regularity or parallelism, that becomes evidence for a profile/format extension rather than an assumption at the start. [Chrome](https://developer.chrome.com/blog/chrome-123-beta) · [Firefox](https://www.mozilla.org/en/firefox/126.0/releasenotes/) · [Safari](https://webkit.org/blog/17798/webkit-features-for-safari-26-3/).

### H1: Parse for decode cost

For every input position, a slower encoder can select among candidate matches using an objective that includes bit cost and estimated client decode cost. Possible cost terms: number of tokens; distance and length decode complexity; overlapping-copy length; short copies that add branches; pointer distance/cache behavior; output-store granularity; and decoder dependency chain. The optimization can be a weighted objective, a size cap plus latency minimization, or a Pareto search that emits multiple variants.

Do not assume fewer tokens always means faster decode: long copies can improve control overhead but create serial copy dependencies or unaligned memory work. Back-reference length and distance affect expansion speed differently by architecture. A cost model must be calibrated per device class or favor a robust profile.

### H2: More regular, independently decodable streams

Independent blocks or substreams could allow multiple cores to decode in parallel, bound memory, and begin parsing completed prefixes. Costs include repeated headers/tables, loss of cross-block history, dictionary references, and scheduling/startup. The best boundary might follow HTTP resource chunks, syntax boundaries, or browser-critical regions rather than fixed byte count.

### H3: Improve the output-copy kernel without changing the model

Measure scalar and ARM SIMD paths, overlapping copies, literals, short-distance copies, and store coalescing separately. For LZ77's overlapping references, naive wide-copy code can violate semantics or require a slow fallback. A format can make some cases easier by imposing match constraints or emitting a repeat-offset/run form.

### H4: Decouple byte parsing from coding

Compare literal-run coding and match/length/distance coding independently. Huffman offers table-driven decode and robust local context; ANS/FSE can reduce code size but state is sequential and bitstream direction/state setup matter. A simple LZ parser plus a cheaper entropy code may beat a more complex integrated codec; a direct fixed-code representation may win for decode speed.

## Experiment design that can distinguish these hypotheses

Use an identical set of literal/match sequences to compare entropy coders; then compare alternative parses while holding token coding fixed; then optimize the copy kernel independently. Include warm caches and real streaming. Record cycles/output byte, instructions, branch misses, memory bandwidth/cache misses, size, peak decoder memory, time to first output, and page milestone effects. Test at least one recent high-end ARM phone and one constrained phone; desktop benchmark numbers are insufficient.

## Main risks / falsifiers

- Brotli decoding may not be a meaningful share of page time after network and JavaScript execution are separated.
- The compressed-size penalty needed for faster parsing may lengthen transfer more than it saves in decode time on common connections.
- A profile tuned to one phone may regress on another core or compiler.
- Independent blocks may pay more in lost redundancy and metadata than parallelism recovers for typical asset sizes.
- A stream optimized for an idealized cost model may be no faster through real browser decoder implementations; measure deployed libraries, not only a research decoder.
- Large per-resource decode is uncommon; optimizing peak throughput could miss small-resource startup/latency as the actual bottleneck.

## Initial assessment

This is a high-value research avenue because it targets the stated client-side objective and static asset encoders can spend time. The novel opportunity may be better bitstream generation under a decode-cost objective rather than a fundamentally new family. Now that ordinary Zstandard has broad current-browser support, test standard-format encoder choices first. Then profile Brotli and LZ4/Zstandard controls and measure encoder-side parsing as a separate Pareto-frontier experiment. A newly reported Safari HTTP/1.1 + TLS + chunked interaction also reinforces that wire-protocol combinations belong in compatibility checks. [WebKit bug 311087](https://bugs.webkit.org/show_bug.cgi?id=311087).
