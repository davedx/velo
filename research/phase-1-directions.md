# Phase 1: codec directions

Back to [research index](README.md) · See [workload framing](phase-1-workload.md) and [evaluation protocol](phase-1-evaluation.md).

For a broader audit of omitted families and system-level options, see [Phase 1 breadth audit](phase-1-breadth-audit.md). The shortlist below is not an exhaustive search of the design space.

## Evidence from the initial review

- Brotli's design paper says its Internet use case explicitly balanced decoding resources with compression density. Any replacement needs a strong and fairly measured Brotli baseline. [Alakuijala et al., “Brotli: A General-Purpose Data Compressor”](https://research.google/pubs/brotli-a-general-purpose-data-compressor/) · [RFC 7932](https://www.rfc-editor.org/info/rfc7932/).
- Shared Brotli extends Brotli with shared dictionaries, larger windows, and framing. Its specification says a shared dictionary is especially useful for short inputs. [RFC 9841](https://www.rfc-editor.org/info/rfc9841/).
- HTTP Compression Dictionary Transport is now an IETF Standards Track mechanism (RFC 9842, September 2025), describing dictionary delivery for HTTP. The Chrome team reported shipping this mechanism in Chrome 130 and described a Google Search deployment with average HTML payload reduction of 23% versus standard Brotli. That is a vendor-reported result for a specific workload, useful evidence of feasibility, not a general expected gain. [RFC 9842](https://www.rfc-editor.org/info/rfc9842/) · [Chrome for Developers case study](https://developer.chrome.com/blog/search-compression-dictionaries).
- Zstandard combines LZ-style sequences with Huffman coding for literals and FSE for sequence symbols. It is a useful comparator and source of design options, not automatically a fit for every browser/content-coding deployment. [RFC 8878](https://www.rfc-editor.org/rfc/rfc8878.html).
- LZ4's block format states that it favors simplicity and speed, while its framing specification handles stream framing and checksums. This makes it a useful low-complexity reference point for decode cost, though its ratio must be judged on this web corpus. [LZ4 block format](https://android.1.googlesource.com/platform/external/lz4/%2B/HEAD/doc/lz4_Block_format.md) · [LZ4 frame format](https://github.com/lz4/lz4/blob/dev/doc/lz4_Frame_format.md).
- HTTP compression has security constraints when secrets and attacker-controlled input share a compression context. Dictionary deployment also adds cache, lifecycle, and correctness requirements. [RFC 9114 §10.6](https://www.rfc-editor.org/rfc/rfc9114.html#section-10.6) · [RFC 9842](https://www.rfc-editor.org/info/rfc9842/).

## Direction comparison

| Direction | Initial case for it | Main uncertainty / cost | Initial priority |
|---|---|---|---|
| Shared dictionaries with Brotli / Compression Dictionary Transport | Exploits repeated code and templates across responses; standards and a deployed browser example exist. | First-visit dictionary transfer, cache hit rate, content churn, browser/server coverage, variant/cache complexity, security. | **High: evaluate first on repeated same-origin assets and page sequences.** |
| New decode-oriented per-resource codec/profile | Directly targets the project's primary preference: fast browser-side decode on ordinary consumer phones. | Brotli already targets web decoding; custom format requires browser rollout and must beat optimized baselines across corpus/device diversity. | **High: research and prototype a narrow hypothesis, benchmark-gated.** |
| Tune/reuse existing LZ codecs and decoder techniques | Provides practical controls and may reveal whether simple decode is enough at acceptable size. | Low-complexity formats may transfer more bytes; results can depend heavily on implementation and CPU. | **Medium: baseline and borrow techniques, not assumed final codec.** |
| New entropy coder / SIMD-heavy design | Could reduce serial decode work or exploit vector hardware. | Added format complexity; phone cores differ; gains may vanish in parsing, memory copies, or small inputs. | **Exploratory subtrack only after profiling identifies entropy decode as a bottleneck.** |
| Larger windows / multi-resource container | Could help related large resources and shared data representation. | Typical resources may be much smaller; larger state/framing and streaming semantics need evidence. | **Defer except where corpus shows large related objects.** |
| GPU or massively parallel decode | Parallelism can accelerate specialized large-data workloads. | Web resources are often modest, end-to-end startup and data movement costs may dominate, and smartphone GPU access adds complexity. | **Low priority; no current workload evidence.** |

## Initial recommendation

Pursue **two tracks in sequence**. First, measure dictionary transport with real page sequences: it has the clearest near-term path to materially smaller transfers without inventing an entirely new coding format, but its benefit is conditional on cache state and reuse. In parallel, investigate a **decode-oriented per-resource design** using a disciplined design space: match/copy representation, entropy decode, block independence, and state/memory footprint. Compare candidates against Brotli at useful quality levels, Zstandard, and a fast LZ baseline on the same corpus and phones.

Avoid betting on compression ratio alone or claiming energy savings from wire bytes. The measurements need to decide whether mobile page time is network-bound or decode-bound and whether a given algorithm changes total energy. See [evaluation protocol](phase-1-evaluation.md).
