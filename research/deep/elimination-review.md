# Research iteration: evidence-based cuts and live paths

Back to [deep research index](README.md) · Related: [source-structure screen](../source-structure-screen.md), [next-phase theory](../next-phase-theory.md), [models and grammar](avenue-models-transforms-grammar.md), [web-aware representations](avenue-web-structured.md), [learned and hardware](avenue-learned-and-hardware.md), [shared contexts](avenue-shared-contexts.md).

**Review date:** 2026-10-02  
**Purpose:** turn the broad map into explicit keep, narrow, and reject decisions. These decisions apply to the stated target—byte-exact web content with cheap smartphone decoding—not to compression in every setting.

## Decisions from this pass

| Direction | Decision | Reason and scope |
|---|---|---|
| Parse HTML into a DOM and serialize it as the compressed representation | **Reject for the core content coding** | The codec must reconstruct the original bytes. HTML parsing intentionally accepts malformed input and applies specified error recovery; a DOM round trip can change spellings, ordering, omitted syntax, and malformed source. A byte-preserving tokenizer with literal escapes remains viable. [WHATWG HTML parsing](https://html.spec.whatwg.org/multipage/parsing.html) |
| Search for the exact smallest grammar of every response | **Reject as the general encoder strategy** | The shortest-grammar problem is NP-complete even over fixed alphabets of size at least 24. This rules out exact optimization as a scalable general recipe; it does not rule out offline approximate grammar inference on bounded corpora. [Casel et al., ICALP 2016](https://drops.dagstuhl.de/entities/document/10.4230/LIPIcs.ICALP.2016.122) |
| Run a full LLM as the ordinary phone-side decoder | **Reject for the core format** | LLMZip requires the identical model at both endpoints and autoregressively invokes it for successive tokens; its experiments found inference time growing with context length and could not run the 7B model over the full 100 MB test corpus. FineZip reports 9.5 days to compress 10 MB in the LLMZip comparison, and even its 54× faster variant still took roughly four hours on the evaluated corpus using a 48 GB GPU. These are encoder measurements, not direct phone decode measurements, but they show the compute scale and model assumptions. Keep small distilled/static predictors and encode-only model search open. [LLMZip](https://arxiv.org/abs/2306.04050) · [FineZip](https://arxiv.org/abs/2409.17141) |
| Treat cross-resource history as the likely cold-page breakthrough | **Reject as lead hypothesis; keep for repeat visits/versioning** | In the current 44-body, seven-origin screen, concatenating same-origin bodies reduced Brotli output by 3.03% (2.99% after a minimal length field), before accounting for loss of independent scheduling, caching, and update behavior. This is a small, biased sample, so it is a local negative result, not a universal bound. [Source-structure screen](../source-structure-screen.md) |
| Require JSON to be a dominant median-page target | **Reject; keep a tail/API track** | HTTP Archive's 2025 Web Almanac reports 0 KB JSON on the median page, versus 22 KB HTML, 77 KB CSS, and 632 KB JavaScript on median mobile home pages; however, it also reports at least one mobile page with 117.6 MB JSON. Therefore JSON is not the median byte-volume priority, but large and interaction-driven API payloads could still be high-value targets. The standard crawl does not settle post-interaction API traffic. [Web Almanac 2025, Page Weight](https://almanac.httparchive.org/en/2025/page-weight) |

## Directions narrowed, not eliminated

### BWT / block sorting

Do not lead with a BWT codec for ordinary independently delivered web resources. BWT-based compression is block-oriented and requires transform/inverse-transform work around the coding stage; that extra whole-block path is a poor first match for small, latency-sensitive objects. The 2025 median mobile page has 22 KB HTML and 77 KB CSS, though its 632 KB JavaScript creates a larger-object case. Practical BWT work also explicitly studies time/space tradeoffs in suffix sorting, so memory and latency depend on the implementation rather than a universal impossibility. Keep bzip2/BWT as a ratio control for large static text bundles; eliminate it only if measured phone decode and page milestones lose to simpler choices. [Fenwick 1996](https://doi.org/10.1093/comjnl/39.9.731) · [BWT small-space algorithm](https://www.sciencedirect.com/science/article/pii/S0304397507005245) · [Web Almanac 2025](https://almanac.httparchive.org/en/2025/page-weight)

### GPU and fixed-function offload

Do not make GPU decompression a default path for web text. Current evidence and designs center on many independent streams, large batches, or output that is consumed by a GPU; ordinary page resources must generally land in browser-visible CPU memory, and phone pages contain many small or medium objects. This is a workload mismatch, not a claim that GPUs cannot decode text quickly. Keep a low-cost experiment for unusually large/batched JSON, scripts, or cache decompression if a target device exposes an appropriate accelerator. See [NVIDIA GDeflate](https://docs.nvidia.com/cuda/nvcomp/gdeflate.html) and the mobile-resource distribution in [Web Almanac 2025](https://almanac.httparchive.org/en/2025/page-weight).

### Learned models

The rejected path is shipping/running a large autoregressive model on every decode. A useful research branch remains: use expensive training or model search offline, then distill useful predictions into a compact fixed table, finite-state model, grammar, or encoder-selected stream. FineZip's appendix reports PPM as its strongest traditional text baseline in its enwik8 comparison; that is enough to keep bounded/static PPM as a serious baseline, not enough to infer it will win on web sources.

## JSON: separate its potential from its prevalence

JSON needs two workload questions, which should not be conflated:

1. **How many page loads and bytes does it contribute?** The 2025 median is effectively zero in the Web Almanac's rounded statistics; outliers can be enormous.
2. **How much of an application's important traffic is fetched after load or interaction?** Public crawl page-weight summaries do not represent all such API sessions, and the first local sample did not capture `fetch`/XHR.

A novel direction worth testing is an **exact-byte, structure-aware data code** rather than a parse-and-reserialize codec. Parse valid JSON into a reversible stream of structural events, field-name references, type tags, and value bytes; use compact integers/deltas for number runs where beneficial; preserve original lexical forms (whitespace, number spellings, escape choices, key order) as explicit residuals if exact body bytes are required. For malformed JSON or a parser limit, send a raw block. This is a hypothesis, not a format proposal.

SJSON demonstrates a distinct objective: succinct tree structure plus reorganized names/values can reduce RAM/disk footprint and permit queries. It does not by itself establish lower HTTP wire bytes under a byte-exact response contract, but it gives useful structures to examine. [Lee, Anjos & Satti, SJSON (2021)](https://www.sciencedirect.com/science/article/pii/S0306437920301356)

The next JSON corpus must capture `Content-Type`, initiator, URL class with privacy-safe redaction, response size, encoding, page association, request timing, cache state, and whether the request followed an interaction. Keep inline JSON embedded in HTML/JS separate from standalone JSON responses. HTTP Archive page-summary fields `bytesJson` and `reqJson` provide useful public aggregate checks, while browser traces are needed for initiator and interaction context. [HTTP Archive page-summary schema](https://httparchive.org/docs/reference/blobs/page-summary)

## Research directions still worth pursuing

1. **Approximate component grammar across HTML/CSS/JS.** The initial sample found substantial overlap between HTML class tokens and same-origin CSS selectors on several sites. Test whether one grammar can share component names and repeated snippets across representations, with model cost charged and held-out pages used for rejection. Don't rely on globally exact grammar optimization.
2. **Bounded structured tokenization with byte escapes.** Model tags, attributes, CSS selectors/declarations, JS lexical tokens, and JSON structure, but preserve every original byte. The potential gain must cover token IDs, tables, exceptions, and reconstruction work.
3. **Decode-cost-aware phrase selection.** Give the encoder global freedom to choose phrases or a grammar while constraining the decoder to bounded table lookups, copies, and literals. This matches asymmetric static-asset delivery better than minimizing encoded bits alone.
4. **Fast model families as controls.** Compare static/low-order PPM, Huffman/FSE/ANS, bounded context tables, and simple phrase grammars on held-out real resources. Do not drop PPM based on archival reputation; FineZip's own comparison suggests it can remain a strong ratio baseline.
5. **JSON tail and interaction workloads.** Capture a stratified set of API-heavy pages and selected interactions before judging JSON-specific coding. Report median and tail results and separate initial view from later usage.
6. **Large-object BWT and batch GPU boundary.** Keep only targeted screens for larger bundles and batched data; avoid spending the main effort on a general phone-page path unless traces show enough bytes or decode time there.
7. **Repeat visits and version deltas.** Cold-page shared history is weak in this screen. A cache-aware method that amortizes learned context or exploits stable template versions is a different experiment and remains open.

## Gates for the next iteration

- Expand beyond six successful roots and preserve page/resource relationships, especially JSON initiators and interactions.
- Use held-out sites and page classes; report model/table bytes and full reconstruction costs, not only predicted entropy.
- For each candidate, compare total bytes, startup and full decode time on ARM phones, peak memory, output latency, and page-level milestones.
- Move a direction from “narrow” to “reject” only with a stated workload-specific criterion and either a theoretical incompatibility or measurement that covers its intended niche.

## Evidence limits

The complexity result rejects exact optimum seeking but does not reject useful approximate grammars. LLM studies report mostly encoder cost and do not provide the matched ARM-phone decoder measurements this project ultimately needs. The current source sample is manually chosen and small. Web Almanac medians round small categories to zero and omit some post-load interaction traffic. The review therefore eliminates only the clearly mismatched formulations; it does not claim that the wider research space is exhausted.
