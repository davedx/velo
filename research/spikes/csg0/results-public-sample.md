# CSG-0 initial spike result

Related: [implementation proposal](../component-grammar-spike.md) · [candidate rationale](../../deep/component-grammar-candidate.md) · [source sample](../../source-structure-screen.md) · [reference implementation](README.md).

## Decision

**Stop CSG-0 as a cold, per-resource content-coding candidate.** It misses both declared gates by a wide margin on the first available sample. Keep the code and measurements as controls. Do not add recursive grammar rules, browser integration, or a static cross-resource table in an attempt to rescue this result.

This does not reject every possible grammar idea. It rejects the tested formulation: an in-band, shallow table of repeated HTML-tag/CSS-declaration templates with up to four literal value slots and a block-local Huffman command stream.

## Implementation completed

- Clean-room C++20 encoder and decoder, with `RAW` and bounded `CALL` commands.
- Exact repeated-byte templates and concrete-syntax value-slot templates, separately selectable.
- Raw fallback for every unsupported or malformed span; the decoder only writes bytes and never parses HTML or CSS.
- Container bounds for template count, arity, output length, slot length, command coding, and checksum validation.
- Block-local canonical Huffman coding of the command stream when smaller than raw command bytes.
- In-process quality-5 Brotli decode microbenchmark using the installed Brotli C library.
- Byte-exact test vectors for empty input, all byte values, malformed HTML, HTML slots, CSS slots, and checksum corruption.

Build and reproduce with:

```sh
cd research/spikes/csg0
make test
python3 analyze_corpus.py /tmp/web-source-corpus-2026-10 \
  --binary build/csg0 --force-csg --templates both \
  --benchmark-iterations 50 --output results-public-sample-both-bench.json
```

The machine used here was Apple Silicon running the Homebrew GCC 16 build and Brotli 1.2.0. These are decoder microbenchmarks, not phone or browser measurements.

## Correctness result

`make test` completed the five byte-exact cases. The corpus harness decoded every generated stream and compared output bytes with the corresponding original body before recording it.

## Size ablation

The corpus is the existing exploratory public sample, restricted to the six HTML roots and sixteen CSS resources: 22 independent bodies and 1,642,958 original bytes. It is manually selected, first-party-heavy, and contains neither JavaScript nor runtime JSON. Brotli is CLI quality 5. All CSG runs below force the structural container, so they expose its actual cost rather than selecting raw input.

| CSG-0 template mode | CSG bytes | Brotli bytes | CSG/Brotli | Templates | Calls | Raw output bytes |
|---|---:|---:|---:|---:|---:|---:|
| none | 1,057,159 | 291,709 | 3.624× | 0 | 0 | 1,642,958 |
| exact byte repeats | 960,763 | 291,709 | 3.294× | 1,332 | 10,452 | 1,359,443 |
| syntax skeletons only | 988,807 | 291,709 | 3.390× | 1,086 | 16,150 | 1,039,479 |
| both | 929,676 | 291,709 | **3.187×** | 1,864 | 16,536 | 1,044,669 |

Exact repeats beat skeletons in this sample. Combining them helps, which says the scanner recognizes some true reuse, but the stream still transmits roughly 64% of original output through raw commands. More importantly, the fixed template table and lightweight entropy coding do not approach Brotli's compression of the residual byte stream. The required “under 10% measured headroom against Brotli” stop condition is therefore met decisively in the negative.

## Decode microbenchmark

With the `both` stream, 50 repeated decodes per resource produced output-byte-weighted throughputs of **59.6 MiB/s for CSG-0** and **371.3 MiB/s for in-process Brotli q5**, a CSG/Brotli speed ratio of **0.16×**.

The first CSG decoder used a hash-map Huffman decoder and reached 44.6 MiB/s. Replacing it with a compact prefix tree improved CSG-0 to 59.6 MiB/s, but it remains far behind Brotli. This protects the conclusion from the most obvious reference-decoder artifact. A production table decoder could improve the absolute number; it cannot address the 3.187× wire-size deficit, so that optimization is not justified in this spike.

## Interpretation and next direction

The failure is informative: locally inferred, shallow in-band templates are too expensive and leave too much literal payload. The source sample's HTML/CSS naming overlap does not translate into a competitive independent-response code.

The next grammar-related experiment, if pursued, must state a materially different source of side information and evaluate cold and warm costs separately—for example a stable build-time component model shared across a release family. That is no longer a test of the original cold-response premise, and the existing 3% same-origin history result makes it low priority. The more productive next focus is the separate decoder-cost-aware LZ parse avenue, where the format can retain Brotli/Zstandard-class residual coding while testing a directly measurable phone-side work reduction.
