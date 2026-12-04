# Avenue 5: framing, streaming, access and parallelism

Back to [deep research index](README.md) · Related: [LZ parsing](avenue-lz-parse.md), [mobile energy](avenue-mobile-energy.md).

## Why format framing is an algorithm decision

A decoder's real work depends on how symbols are grouped, when it can emit output, how much history it retains, and whether substreams can progress independently. Fixed or adaptive blocks trade local modeling and cross-block references against memory bounds, early output, random access, corruption containment and multicore use. For modern web delivery, time to first usable prefix may matter more than maximum full-resource throughput.

## Established frame designs

- **Zstandard:** RFC 8878 defines a stream suitable for pipes with bounded intermediate storage; a frame is independent, and a frame contains blocks. The spec does not promise random access inside a frame. [RFC 8878](https://www.rfc-editor.org/rfc/rfc8878.html)
- **Zstd seekable format:** the reference contribution concatenates independent frames and a jump table; smaller frames improve partial access but reduce ratio and increase index overhead. This gives a concrete boundary-size trade-off. [Reference format](https://github.com/facebook/zstd/blob/dev/contrib/seekable_format/README.md)
- **Shared Brotli container:** RFC 9841 includes chunks, resources and dictionary references, suggesting multi-resource packaging can be integrated with shared context. This is an archival/container format precedent, not automatically compatible with normal HTTP response semantics. [RFC 9841](https://www.rfc-editor.org/rfc/rfc9841.html)
- **DEFLATE:** variable blocks and linked LZ history can limit independent decode; gzip does not provide arbitrary seek without external indexes or specially constructed blocks.

## Parallelism options

1. **Across resources:** browsers already load/decode multiple resources concurrently. The codec must not over-subscribe CPU or harm the critical chain; scheduling and priority may matter more than inner-resource parallelism.
2. **Across independent frames/blocks:** simple to reason about and potentially useful for large bundles, but headers/tables and lost dictionary history reduce ratio.
3. **Within one block:** redesign match references or decode representation to remove serial output dependencies. This could sacrifice some ratio and increase metadata.
4. **SIMD decode:** vectorize token parsing, literal copy and independent entropy states. Overlap-copy semantics and variable token lengths are difficult; NEON is especially relevant to phones.
5. **GPU decode:** prior work on parallel DEFLATE reported 2x versus multicore libraries and 17% energy saving at comparable ratio in its evaluated data-center/GPU context. These results show dependency removal can help, but say little about phone power, startup or small web assets. [Sitaridi et al.](https://arxiv.org/abs/1606.00519)

An emerging design principle is to resolve references at encode time so chunks/phrases have absolute output positions and can be decoded concurrently. New GPU-focused LZ work uses this approach; its throughput results are for large datasets and accelerator systems. Treat it as a possible format axis for large assets, not presumptively suitable for page resources. [ACEAPEX preprint](https://arxiv.org/abs/2606.04268)

## Progressive decoding and browser consumption

Investigate whether a format can emit bytes before the full response arrives and align output with browser parser needs. For HTML, early bytes can unlock parsing; CSS/JS may block later milestones; JSON often needs the complete object. Ask:

- Can the decoder flush safe output after each block without retaining a large full-resource output buffer?
- Can the server begin sending while dynamically generating/compressing output, or are assets precompressed?
- Do content-length requirements, checksums, or dictionaries delay validation and output?
- Can small independent blocks allow speculative decode as network chunks arrive?
- Does decompression buffer duplication add memory bandwidth versus writing directly into the browser's input buffer?

## Frame-size experiment

Compare 1–4 KiB, 16–64 KiB, and resource-sized blocks (test values chosen for screening, not fixed standards). Report per-resource headers/tables, ratio, time-to-first-output, decode memory, ability to parallelize, CPU utilization, cache locality, and page critical-path effect. Sweep across tiny and large resources. Run linked and independent histories; evaluate checkpoints/restart markers at syntax/HTML boundaries as a non-fixed alternative.

## Initial assessment

Independent blocks, streaming and smaller decoder state are strong general-purpose candidates, but parallelism should be workload-gated. Web assets are frequently independent across requests, so massive GPU work inside one file may add complexity without page benefit. The most promising design might use modest restartable blocks plus cross-block static dictionary support, enabling streaming and bounded memory without full history reset. Test the interaction rather than maximizing each feature in isolation.
