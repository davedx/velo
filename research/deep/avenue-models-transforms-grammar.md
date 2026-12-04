# Avenue 2: statistical models, transforms, and grammars

Back to [deep research index](README.md) · Related: [LZ parse avenue](avenue-lz-parse.md), [web-aware representations](avenue-web-structured.md).

## Why this avenue matters

“LZ versus everything else” is too coarse. Effective codecs combine a source model, transforms, and an entropy coder. A method can have excellent compression ratio yet be too serial, stateful, or memory-heavy for a phone. Conversely, a transform can make a very simple decoder effective. We should use older families as distinct controls and as idea sources, not assume their archival purpose means they're irrelevant.

## Entropy coder choices

- **Fixed/canonical Huffman:** relatively straightforward table decoding and parallelizable symbol lookups, but integer code lengths and code-tree description can leave coding redundancy. Brotli and DEFLATE use Huffman in different forms. Decode cost is still affected by branch/table layout and context switching.
- **Arithmetic / range coding:** can code closer to model probabilities and is naturally paired with adaptive prediction. It needs interval/state updates per symbol, often a dependency chain. Witten, Neal and Cleary's classic paper discusses its fit with adaptive models and separation between model and channel coder. [ACM paper](https://doi.org/10.1145/214762.214771)
- **ANS / FSE:** table-based finite-state entropy coding can produce dense codes and fast decoders; each sequence still updates state and reverse-order processing or interleaving affects parallelism. Zstandard's FSE sections and implementation are useful primary design material. [RFC 8878](https://www.rfc-editor.org/rfc/rfc8878.html) · [FSE source/documentation](https://github.com/Cyan4973/FiniteStateEntropy)
- **Simple integer codes (Golomb/Rice, unary, variable-byte):** may be attractive for skewed lengths/distances or compact metadata, but bit-at-a-time paths may decode poorly unless structured for lookup/SIMD.
- **Stored/raw fallback:** essential for incompressible/tiny assets; can prevent expansion and coding overhead. The decision threshold must include framing and dictionary costs.

The promising question is not “which entropy coder is fastest in isolation?” but which code gives the best mix of model fit, table setup, decode dependency, code size, and block independence for web literal streams, sequence lengths, offsets, and syntax tokens.

## Prediction families

### PPM / finite-context prediction

Prediction by partial matching uses a variable-order context model and often arithmetic coding. Cleary and Witten report strong English text coding without prior source knowledge, while later work addresses context-tree memory. [Cleary & Witten (1984)](https://par.cse.nsysu.edu.tw/resource/paper/2024/241217/Data_Compression_Using_Adaptive_Coding_and_Partial_String_Matching.pdf) · [Compressed Context Modeling for PPM](https://arxiv.org/abs/1211.2636)

Potential value: web source is highly structured text with punctuation, names, keywords, tags and repeated local syntax. PPM could model syntax transitions without finding explicit long copies. Costs: per-symbol serial decoding, model updates, cold-start inefficiency on tiny resources, and potentially large context state. Screen bounded orders and pre-trained/static context tables. Compare against Brotli's local context modeling; do not benchmark only PPMd's highest compression profile.

### BWT / block sorting

The Burrows–Wheeler transform reorders a block so equal-symbol contexts cluster, then MTF/run-length/entropy coding exploits this. The original Burrows–Wheeler report describes block sorting, requires blocks of several kilobytes for useful effect, and reports speed/ratio competitive with LZ/statistical coding for its test corpus. Fenwick analyzes the BWT+MTF mechanism. [Original report](https://www.mit.edu/~6.454/www_fall_2002/bwt/burrowswheeler94.pdf) · [Fenwick 1996](https://doi.org/10.1093/comjnl/39.9.731) · [Manzini 2001](https://people.unipmn.it/manzini/papers/jacm01.html)

Potential value: transforms local language regularity into a stream amenable to cheap entropy coding; potentially useful for large static bundles. Costs: whole-block transform/inverse, buffering, block boundary overhead and less natural progressive decode. Modern suffix-array implementations may make encoding reasonable, but decoder memory traffic and latency need measurement. Include bzip2 as a baseline and test standalone transform/coder ablations.

### Grammar / offline phrase coding

Re-Pair repeatedly replaces frequent adjacent pairs with grammar symbols. Larsson and Moffat describe an offline dictionary-inference approach whose decoder stores a compact dictionary and streams phrase expansion. Its interesting property is expensive global encoder analysis combined with simple sequential decode; its main costs are dictionary transmission, rule expansion work, and encoder memory. [Larsson & Moffat](https://citeseerx.ist.psu.edu/document?doi=2a4a9c30038ab6eec1b93f85700df2e7ac3f1613&repid=rep1&type=pdf)

Grammars may capture repeated framework code, generated markup and templates. For one independent response, rule-table overhead can overwhelm gains; across versions or pages, amortization becomes possible. Test a static grammar trained across the target corpus and count the dictionary once per realistic visit sequence. Check depth/stack bounds, random access, and expansion bomb limits.

### Context mixing and very high ratio methods

PAQ-style mixtures combine many predictors. These are useful ratio-oriented upper bounds and may produce features to distill, but full models are likely to incur unacceptable decoder CPU and memory. The research question worth retaining is whether one small specialized predictor for byte classes, syntax state or literal-vs-copy decisions gives most of the benefit at a fraction of model cost.

## Candidate combinations

- LZ parse + static PPM probability tables for literals.
- LZ parse + ANS/FSE lengths and distances, Huffman or raw literals.
- BWT or token transform + simple Huffman/FSE with independent blocks.
- Offline Re-Pair dictionary + directly encoded phrase IDs and raw literal escapes.
- One model per token class (e.g., HTML markup vs text, code punctuation vs identifiers) with fast context switching.
- Encoder searches multiple model/transform pipelines and picks the smallest or fastest-decode output; tiny raw/fallback block is always available.

## Status after elimination review

Reject exact shortest-grammar optimization as a general encoder strategy: the problem is NP-complete even for fixed alphabets of size 24 or greater. This is not a reason to reject approximate/offline grammar inference. Keep approximate component grammars, bounded PPM, and BWT as scoped ratio controls; BWT is currently a large-object comparison rather than the presumed default for small web responses. The evidence and decision boundaries are in [elimination review](elimination-review.md).

## Initial assessment

Keep all four non-LZ families—PPM, BWT, grammar and context mixing—in the research ledger. PPM/context mixing are chiefly model/ratio screens; BWT is a large-block comparison; grammar is attractive when patterns repeat across resources and when encoding is offline. The most plausible ideas for a new browser decoder are hybrid components or model distillation, rather than a full archival compressor port. No reported archive-corpus result establishes web suitability.
