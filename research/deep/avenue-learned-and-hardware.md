# Avenue 8: learned compressors, co-designed hardware, and residual paths

Back to [deep research index](README.md) · Related: [models and transforms](avenue-models-transforms-grammar.md), [mobile energy](avenue-mobile-energy.md), [framing/parallelism](avenue-framing-parallel.md).

This note covers directions that are easy to miss when focusing on conventional software codecs. It includes high-upside research that may still be a poor fit for browser response decoding.

## Learned and pretrained-model compression

The coding-theory connection is direct: a predictive model supplies symbol probabilities, which can be converted to a lossless code using arithmetic coding or ANS. A better model means fewer bits, provided encoder and decoder have exactly synchronized model states and weights. Modern language models can be strong predictors, especially on code and model-generated prose.

### What recent studies show

- **LLMZip (2023):** uses LLaMA predictions plus a lossless coding method; preliminary experiments on English text report better ratio than traditional text compressors. This establishes possibility, but the model is 7B parameters and the study is not a web/mobile end-to-end benchmark. [Paper](https://arxiv.org/abs/2306.04050)
- **Language Modeling Is Compression (ICLR 2024):** demonstrates the predictive-model-to-compressor construction and broad model compression results, including non-text data. It is a conceptual and experimental connection, not a claim that a large model is an efficient content decoder. [Paper](https://openreview.net/forum?id=jznbgiynus)
- **FineZip (2024):** studies practical limits and reports that an LLMZip setup using Llama3-8B took 9.5 days to compress 10 MB; FineZip reduced that to around four hours while retaining strong ratio improvements, yet its authors still characterize large-scale use as impractical. Encoder time is tolerable for static assets only up to a point; decoder model cost is much more relevant to this project. [Preprint](https://arxiv.org/abs/2409.17141)
- **Lossless compression of model-generated text (2025):** finds very high ratios when the compressor model predicts its own outputs. This is a specialized source with unusually low entropy and shared model assumptions; it cannot be generalized to arbitrary web content. [Preprint](https://arxiv.org/abs/2505.06297)
- **EACL multilingual evaluation (2026):** the evaluated Llama 3.2 1B was outperformed by traditional baselines on some datasets, especially non-English; it also found high compute/time/resource consumption. This is a useful warning about multilingual and unstructured web traffic. [ACL Anthology paper](https://aclanthology.org/2026.eacl-srw.16/)

### Variants worth separating

1. **Full learned entropy model on client:** highest modeled redundancy, highest decoder compute/memory/model shipping burden; appears poorly matched to a lightweight browser decoder.
2. **Model shared out of band:** amortize model bytes across many responses and visits. This is conceptually shared dictionary transport with a much more expensive model; estimate actual reuse and hardware costs.
3. **Distilled/static models:** small finite-state, n-gram, syntax-state or shallow neural predictors trained offline; the server embeds a short model ID, client already has compatible tables. This could preserve part of neural prediction benefit with deterministic low-cost decode.
4. **Hybrid coding:** apply a learned predictor only to literals or narrow token classes, while using LZ for long repeats and simple escape codes for unusual data.
5. **Encode-only model selection:** use expensive ML or exhaustive search at build time to choose a simpler deterministic stream; do not put ML inference on the decode path.

### Research gate

Require a common model already resident on the phone or a realistic amortized model-distribution plan; exact deterministic inference and version pinning; low memory and bounded per-byte cost; multilingual and code results; dictionary/privacy review; then compare with PPM and a trained static dictionary. If the model needs billions of parameters or autoregressive inference per token, reject it for ordinary HTTP body decode while retaining small-model distillation as a screen.

## Hardware and instruction-set co-design

- **SIMD/NEON CPU path:** most plausible near-term hardware avenue because phones already expose SIMD and no additional dispatch/offload pipeline is needed. Design substreams and copies so vectors can process independent work, while preserving scalar fallback.
- **Dedicated accelerators:** server CPUs have QAT/IAA-class accelerators for selected formats; libraries may fall back when jobs are unsuitable. Such components are generally not part of the average smartphone decoder, so they can lower origin/CDN encode/decode cost but do not directly meet the browser-side priority. [Intel zlib-accel](https://github.com/intel/zlib-accel)
- **GPU decompression / GDeflate:** GDeflate rearranges DEFLATE bitstreams to expose 32 independent substreams for GPU decoding. It targets asset loads into GPU memory (games/data), where batches are large and output is graphics assets; a mobile web page usually decodes modest text objects into CPU-accessible browser buffers. GPU transfer/launch/synchronization may dominate. [NVIDIA format documentation](https://docs.nvidia.com/cuda/nvcomp/gdeflate.html)
- **Apple LZFSE:** Apple's Compression framework characterizes LZFSE as similar to zlib level 5 ratio with roughly 2–3x speed and better energy efficiency on Apple platforms. It is useful as an energy-conscious reference and illustrates architecture-specific library paths; it is proprietary to Apple platforms in the API and not an interoperable HTTP content coding. [Apple docs](https://developer.apple.com/documentation/Compression/Algorithm/lzfse?language=objc_3)
- **Data-movement-aware compressed execution:** on some platforms, keeping compressed data in memory and decoding only used ranges can reduce memory traffic. For full HTTP bodies the browser generally needs most bytes, but a format with indexing/partial reads could help source maps, large modules or lazy loaded resources.

## Other residual strategies beyond inventing a codec

- **Avoid bytes through caching/revalidation:** immutable asset caching, ETags, 304 responses and long-lived versioned URLs may save entire payload transfers. This is not compression but is an important page-level baseline; compare visit sequences to avoid overstating compression's addressable share.
- **Bundle/split/order resources:** bundling can expose redundancy but harm cache granularity; splitting can improve critical-path scheduling while increasing overhead. A codec that supports cross-resource contexts might shift this trade-off.
- **Build-time minification and content normalization:** existing minifiers remove whitespace/comments, shorten identifiers, and bundle code. Determine remaining entropy after realistic production pipelines; don't claim savings from raw source files that users never receive.
- **Transport/network-aware adaptation:** choose bytes versus decode work based on delivery conditions, but network hints may be unavailable or stale. A robust codec profile and cache-friendly variant policy could be safer than dynamic per-request optimization.
- **Lossy media modernization:** images/video dominate total web bytes. Specialized lossy formats or responsive media delivery may dwarf text-codec gains but are outside an exact byte-preserving `Content-Encoding` project. Include as an upper boundary on possible total-page impact, not as a codec competitor.

## Status after elimination review

Reject full autoregressive LLM inference as the core phone-side decoder path. The papers establish synchronized model requirements and impractical compute scales, though matched phone decode measurements remain missing. Keep offline model selection, distilled static models and compact predictor tables. Treat GPU decode as a niche screen for unusually large/batched resources, rather than a general web-text path. See [elimination review](elimination-review.md).

## Initial assessment

Learned models should stay in scope as a high-ratio/low-practicality frontier and as a source of distilled dictionary/predictor ideas. Full LLM decoding looks mismatched to the client resource and latency budget. Hardware acceleration is similarly conditional: SIMD is directly relevant; GPU and fixed-function engines deserve a low-cost screen for large batches, but average mobile web decode should not depend on them. Non-codec strategies—cache reuse, minification, content-specific representation and prioritization—must be baselines because they can reduce the same end-to-end objective more cheaply.
