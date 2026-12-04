# Avenue 6: mobile runtime, energy and workload strategy

Back to [deep research index](README.md) · Related: [LZ decode design](avenue-lz-parse.md), [framing](avenue-framing-parallel.md).

## The objective is system time and energy, not decode MB/s

For a resource, approximate completion time as transfer wait plus decoding plus queueing and downstream parsing/rendering; reducing one term can expose another bottleneck. A larger file decoded faster could help on a slow network, lose on a fast network, and increase radio energy. A smaller but slower file could improve weak-network loads and regress CPU-limited loads. For the project, report the Pareto frontier of wire bytes, decode, user-visible milestones, memory and energy, stratified by network and device.

The 2025 Web Almanac reports a median mobile home page around 2.6 MB, but images and video dominate many pages; the addressable lossless text share is much smaller. JavaScript is sizable and also incurs parse/execute work after decoding. The target corpus must therefore distinguish resources the codec can change from the rest of the page. [HTTP Archive Page Weight](https://almanac.httparchive.org/en/2025/page-weight)

## What the mobile literature already tells us

- Cao et al. (2017) decompose mobile page energy and examine compression levels. Their study reports that higher compression level can increase decompression CPU cost; for one example page the less aggressive level had a better page-load/energy outcome despite producing less compression. This old, specific setup is not current-codec evidence, but directly refutes “more compression always saves energy.” [Paper](https://www3.cs.stonybrook.edu/~anshul/sigm17_recon.pdf) · [publication record](https://doi.org/10.1145/3078505.3078587)
- A related analysis explores compressing all objects versus text/CSS/JavaScript separately and finds different page-time/energy trade-offs. This supports per-resource/type choice as a research direction, while the specific modeled pages/devices need updating. [Paper](https://www3.cs.stonybrook.edu/~arunab/papers/energy_browser.pdf)
- GPU decompression research reports energy gains for its parallelized workload, but accelerator energy, dispatch and contention are not equivalent to smartphone browsing. [Sitaridi et al.](https://arxiv.org/abs/1606.00519)
- WOFF2 was explicitly designed for fast decompression on mobile devices, and combines content-aware preprocessing with entropy coding; fonts can offer a separate specialized-asset benchmark. [W3C WOFF2](https://www.w3.org/TR/WOFF2/)

## Workload and device matrix

Test at least: low-end/constrained and current high-end phones; ARM big and little cores; cool and thermally throttled; Wi-Fi and cellular-like network profiles; fast CPU/slow network, slow CPU/fast network, and balanced conditions. Capture page sequences under cold cache, warm cache, repeat version, and dictionary-miss scenarios. Record battery saver/power state where possible, since scheduling and frequency shift results.

Separate these layers:

1. Codec-only decode time, CPU cycles, instructions, branch misses, allocation and memory.
2. HTTP/network time and bytes.
3. Browser processing (HTML parser, CSS, JS parse/execute, font/image decode, layout/render).
4. Full page milestones (first contentful/useful, largest content, interactive/usable as appropriate).
5. Energy at CPU, radio, and full-device/page level.

Measure first output and completion, not only total throughput. Include dictionary fetch cost and cache storage/memory in the same accounting. Run enough repetitions to show uncertainty and randomize codec order to reduce thermal bias. Publish device/model, OS, browser revision, build flags and network setup.

## Per-resource and adaptive decisions

One codec/setting need not serve every input. A server or build tool could choose between identity, Brotli, Zstd, fast LZ, a specialized transform, or dictionary coding based on resource type, size, cache state, accepted encoding, estimated CPU/network balance and startup cost. Strategies could include:

- Leave tiny/incompressible/already-compressed resources unchanged.
- Send a fast mode on dynamic content, dense precompressed mode for static assets, with both using one decoder format family.
- Prefer fewer bytes when radio is the bottleneck, faster decode when CPU is critical, with a robust default if client state is unknown.
- Order/deprioritize low-value resource bytes rather than only optimizing codec ratio.

This may improve system performance more than a universally superior codec. It also adds signaling, caches and testing complexity; compare within a fixed deployment contract.

## Initial assessment

Energy is a first-class empirical measure even though DESIGN.md calls it bonus credit. More work per byte is not automatically worse: fewer transmitted bytes can save radio time. But the relative power of radio, CPU, memory, and display depends on device/network and concurrency. The literature is old enough that we should use it to design measurement, then replace its quantitative conclusions with current phones and browsers.
