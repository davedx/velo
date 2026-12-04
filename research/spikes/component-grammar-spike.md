# Implementation spike proposal: CSG-0

Related research: [Candidate A](../deep/component-grammar-candidate.md) · [source-structure screen](../source-structure-screen.md) · [evaluation protocol](../phase-1-evaluation.md) · [next-phase theory](../next-phase-theory.md).

## Decision sought

Determine whether shallow, byte-exact concrete-syntax templates create enough new compression or decode-cost headroom to justify a browser-integrated prototype. This is a falsification spike, not a production codec and not a fork of an existing compressor.

The output is a small clean-room encoder/decoder, a reproducible corpus report, and one of three decisions: continue with CSG-1, narrow to a resource class, or stop this avenue.

## Scope

Build a standalone C++ reference program with an encoder and a decoder. Use an ordinary command-line harness and no browser modification in this spike. C++ matches the likely browser integration path while keeping the prototype independent of browser internals.

Implement only HTML-like and CSS-like conservative scanners initially. Treat JavaScript, JSON, SVG, fonts, Wasm, and any scanner uncertainty as raw blocks. This isolates the first claim—whether repeated concrete syntax pays—before expanding the parser surface.

Do not implement a DOM, an AST, semantic normalization, recursive grammar rules, cross-resource state, adaptive model learning, GPU work, or a full HTTP integration.

## CSG-0 wire experiment

Use a self-delimiting block format:

```text
magic | version | original_length | mode
mode = RAW | CSG
CSG  = template_table | command_stream | checksum
```

The template table contains literal fragments and an arity from zero through four. The command stream contains `RAW(length, bytes)` and `CALL(template_id, slots...)`. A command must declare enough lengths that the decoder can validate output size before copying. Template IDs use a bounded canonical Huffman code or fixed-width IDs selected by the encoder; the first implementation should support both so their metadata and speed are visible. All literals and slot bytes use a simple, explicit byte code chosen per block, with raw-storage fallback.

No command may refer to prior output or another template. Thus, CSG-0 has no expansion recursion and no LZ copy kernel. If that restriction makes the code noncompetitive, the result tells us the shallow-component premise lacks enough leverage; it should not be hidden by immediately adding general grammar machinery.

## Work packages

### 1. Corpus and invariants

Create a manifest of the existing public sample plus a held-out split by origin. Add manually curated malformed examples for each supported scanner and arbitrary binary inputs. Keep bodies outside version control, as the existing collector does.

Every corpus run must record input hash, content type, size, origin group, scanner mode, encoder version, compressed size, table bytes, command bytes, raw bytes, template counts, template arities, and decode-output hash.

**Exit condition:** all decoder outputs byte-match their inputs. A mismatch is a correctness failure, not a compression result.

### 2. Conservative concrete-syntax scanners

Implement lexical scanners that emit source-byte ranges and labels. The scanner must choose raw at any ambiguity and must have a bounded linear pass. It may not call a general HTML/CSS parser or reserialize any data.

Record coverage: bytes inside accepted scan regions, bytes represented through template calls, bytes sent raw because unsupported, and time spent scanning. The critical metric is template coverage, not merely token coverage.

**Stop condition:** scanner complexity grows into a browser-equivalent parser, or accepted/template-covered bytes are too low to plausibly affect total response cost.

### 3. Candidate discovery and MDL selection

Implement exact-substring, token-run, and up-to-four-slot skeleton discovery. Score every candidate using a fully charged estimate: definition bytes, invocation bytes, slot lengths, literal/residual bytes, and entropy metadata. Select non-overlapping invocations with a deterministic greedy method first; add a dynamic-programming selector only if the greedy selection leaves measured headroom.

Use generic Re-Pair only as an offline comparison. Do not reuse its format or decoder.

Report the marginal gain of every template family. A result in which skeletons do not outperform exact-string candidates ends the web-aware part of this spike.

### 4. Direct bounded decoder and size controls

Implement raw storage, fixed-width IDs, then canonical Huffman IDs. Keep the decoder allocation-free after the output buffer and validated metadata have been established. Enforce original-length, table-size, template-count, arity, slot-length, and command-count limits.

Compare:

1. raw input;
2. Brotli at the current source-screen setting (`-q 5`);
3. CSG-0 with exact-byte templates only;
4. CSG-0 with concrete-syntax skeletons;
5. CSG-0 with templates disabled, to expose framing/entropy overhead.

The first comparison is diagnostic. CSG-0 does not have to beat Brotli in this iteration, but it must demonstrate a credible path to the project threshold rather than a tiny local saving.

### 5. Measurement and decision

Measure compressed bytes, encode time, decode throughput, time to first 4 KiB of output, peak memory, command count/output byte, fixed-fragment writes/output byte, raw-byte fraction, and branch/memory counters where available. Benchmark warm and cold input buffers; keep compiler, CPU, and corpus split fixed in every report.

Initially use local hardware only. A promising result triggers a matched ARM-phone measurement before any browser integration. The browser spike is authorized only by evidence from this stage; it is not part of CSG-0.

## Go / narrow / stop criteria

| Result on held-out resources | Decision |
|---|---|
| CSG-0 achieves at least 20% fewer bytes than Brotli at comparable direct decode cost, or at least 2× standalone decoder throughput with no more than 10% more bytes, on a meaningful resource class | **Go:** specify CSG-1 and run ARM measurements. |
| It misses the aggregate bar but clears it for a clearly bounded class such as large generated HTML or CSS | **Narrow:** pursue that class and test a static per-release table only with cold/warm accounting. |
| Concrete-syntax skeletons do not improve on exact byte templates after charged table cost, or the fully coded format has under 10% measured headroom against Brotli | **Stop:** the primary structural claim is not strong enough. Preserve the tools and revisit LZ parsing or another avenue. |
| The decoder is not materially faster than Brotli despite fewer commands/copies, or scanner/template handling dominates | **Stop or redesign decoder primitive:** do not pursue grammar depth or browser work first. |

These are decision gates, not expected outcomes. A strong result on a hand-picked page is insufficient: the held-out split must be by origin or release family so the encoder cannot merely memorize a site.

## Deliverables

1. `csg0_encode` and `csg0_decode` command-line tools, a format note, and byte-exact test vectors including malformed input.
2. A corpus manifest and results table with per-resource-class and held-out summaries.
3. An ablation report separating exact repeats, concrete-syntax templates, template-table cost, slot coding, and entropy coding.
4. A one-page continuation decision that names the best case, the worst case, and whether the mechanism meets a substantial-gain threshold.

## Follow-on only if the spike passes

CSG-1 may explore a tiny, bounded template DAG; a preinstalled/per-release template table; JSON structure with lexical residuals; and a decoder-cost-aware encoder objective. Each addition must be compared against CSG-0, include its model distribution bytes, and preserve the same byte-exact contract.
