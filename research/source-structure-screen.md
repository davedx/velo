# Source-structure screen: first public-web sample

This is the first measurement report for the theory-first phase in [next-phase-theory.md](next-phase-theory.md). It tests whether a small sample exposes enough structure to guide a mathematical model. It is a screening result only; it is not representative of the web and does not establish achievable algorithm performance.

## What was collected

The reproducible collector is [collect_public_sample.py](tools/collect_public_sample.py); the analysis is [analyze_public_sample.py](tools/analyze_public_sample.py). The collector stores raw bodies outside the repository by default (`/tmp/web-source-corpus-2026-10`) and the checked-in files contain no site body data.

The collector requested the roots of Wikipedia, Python.org, GOV.UK, Mozilla.org, MDN, Web.dev, and W3C over HTTPS on 2026-10-02. It followed same-host script and stylesheet references only, with at most six of each per page and a 2 MiB per-response cap. Six root pages and 38 linked resources succeeded; W3C returned 403. This yielded 44 unique successful bodies: 6 HTML roots, 16 CSS files, and 22 scripts, totaling 2,235,604 normalized representation bytes. One host returned gzip despite an identity request; the collector decoded it before analysis and recorded the wire size separately.

This sample misses third-party resources, runtime-created requests, deeper asset dependencies, and secondary pages. Root URLs were chosen manually, not randomly. Several high-traffic sites block the collector, and the first-party-only rule favors informational sites with same-host assets. It is useful for a first structural screen, not a population estimate.

HTTP Archive's request table is a better source for page-linked response bodies: it records page, URL, resource type, order, headers, and text response body. However, a query against its enormous public table was not safe to execute: a `TABLESAMPLE` dry run estimated 476 MB, while the submitted query was rejected by a 1 GB maximum-billing cap and reported at least 62 TB required. No query completed and no query scan was billed. [HTTP Archive Requests schema](https://httparchive.org/docs/reference/tables/requests) · [BigQuery sampling behavior](https://docs.cloud.google.com/bigquery/docs/table-sampling).

## Initial measurements

Each body was compressed independently with the installed Brotli CLI 1.2.0 at quality 5. The table reports compressed output bytes before HTTP headers or framing; it measures size, not encoder or decoder time.

| Resource type | Bodies | Original bytes | Brotli output bytes | Output/original |
|---|---:|---:|---:|---:|
| HTML roots | 6 | 601,135 | 90,583 | 15.1% |
| CSS | 16 | 1,041,823 | 201,126 | 19.3% |
| JavaScript | 22 | 592,646 | 175,010 | 29.5% |
| **Total** | **44** | **2,235,604** | **466,719** | **20.9%** |

The browser-facing content in this small sample is already highly compressible. The HTML, CSS, and JavaScript ratios differ, which supports a typed or syntax-aware source model more than assuming one byte distribution for all resources. It does not show that a new model can beat Brotli.

### Cross-resource context

I also concatenated all sampled bodies from each origin and compressed one stream per origin, then compared that output with independently compressed resources. The joined streams use the same Brotli setting and exploit history across resource boundaries. Their aggregate output was 452,595 bytes versus 466,719 bytes independently compressed, a 3.03% reduction. Adding a simple 4-byte uncompressed-length field per resource would leave about a 2.99% reduction. The best sampled origins gained about 5%; several gained under 2%.

This is an optimistic comparison: it omits delivery/framing and cache metadata, and it gives up independently addressable decode, caching, updates, and scheduling unless extra format machinery restores them. Cross-resource reuse alone is unlikely to meet the project's substantial-gain bar for a cold visit in this sample. This does not rule out larger savings for repeated visits, version deltas, or other page classes.

### Semantic tokens across HTML and CSS

A simple lexical scan compared class values in each captured HTML root with class-like CSS selectors in the same origin's captured stylesheets and inline `<style>` blocks.

| Origin | HTML class tokens | CSS selector tokens | Shared | HTML tokens found in CSS |
|---|---:|---:|---:|---:|
| Wikipedia | 84 | 102 | 78 | 92.9% |
| Python.org | 135 | 1,280 | 116 | 85.9% |
| GOV.UK | 203 | 1,058 | 162 | 79.8% |
| Mozilla.org | 183 | 352 | 160 | 87.4% |
| MDN | 85 | 73 | 37 | 43.5% |
| Web.dev | 143 | 11 | 5 | 3.5% |

This is only a naming-overlap signal. The scanner does not fully parse HTML/CSS, CSS modules, generated selectors, JavaScript-created DOM, or classes from uncaptured assets. Even so, the overlap on several sites gives a concrete model hypothesis: a component's HTML, CSS, and JavaScript often refer to the same named units. A codec that treats these as linked syntax symbols could represent them once and reconstruct the exact byte strings by deterministic expansion.

## Malformed source and JSON coverage

The source grammar idea should not require well-formed documents. HTTP compression has a byte-for-byte inverse; the browser receives the original malformed or partial response and applies its normal parser/error-recovery rules. A syntax-aware encoder can use a lossless tokenizer or concrete-syntax representation, preserving trivia and original spellings, with a literal escape for any span it cannot classify. It must never normalize HTML through a DOM round trip. The HTML standard defines error recovery as part of parsing, including specific behavior for parse errors. [WHATWG HTML parsing rules](https://html.spec.whatwg.org/multipage/parsing.html).

JSON is a real corpus gap: this first collector followed script and stylesheet references but did not observe runtime `fetch`/XHR responses. The 2025 Web Almanac reports JSON at 0 KB on the median page, alongside 0 KB XML and text, yet one mobile page shipped 117.6 MB of JSON. That says JSON is not usually larger than HTML or CSS for its median measured page load, but the tail can be enormous and API-heavy applications could have very different behavior after user interaction. The HTTP Archive page summary schema explicitly records `bytesJson` and `reqJson`; its third-party analysis also classifies JSON by response `Content-Type`. The next corpus must record the request initiator/page and capture both initial-load and selected interaction-triggered JSON, distinguishing separate JSON responses from JSON embedded in HTML or JavaScript. [Web Almanac Page Weight 2025](https://almanac.httparchive.org/en/2025/page-weight) · [HTTP Archive page summary schema](https://httparchive.org/docs/reference/blobs/page-summary) · [Web Almanac Third Parties 2025](https://almanac.httparchive.org/en/2025/third-parties).

### Byte-level predictability

Using in-sample byte frequencies pooled across the 44 resources, resetting contexts at each resource boundary, empirical conditional entropy was approximately 5.56 bits/byte at order 0, 4.32 at order 1, and 2.83 at order 2. The order-3 estimate fell to 1.58 bits/byte, illustrating why high-order in-sample estimates overstate generalizable prediction: they omit model cost and held-out error. These are diagnostics, not entropy-rate claims or achievable compressed sizes.

The result still provides a useful direction: after resource boundaries are respected, much of the byte sequence's regularity depends on multi-byte context. A model based on syntax/component structure can be tested against simple byte contexts and must pay explicitly for its grammar, tables, and residuals.

## What this changes in the theory search

1. **Do not treat cross-file dictionaries as the presumed breakthrough.** The first cold-page screen shows only a few percent extra when streams share same-origin history. Keep the version/repeat-visit case separate, since this sample cannot assess it.
2. **Prioritize within-resource web syntax and component grammar.** HTML/CSS/JS share vocabulary and component names, while their individual byte-level compressibility differs. Explore a typed grammar whose model is sent once per page/site context and whose productions expand through table-driven output operations.
3. **Model decoder effort at the production level.** Charge for production selection, literal escapes, output bytes, and dependent reads. Seek a representation that emits common chunks in bounded operations and keeps exceptions as literals. Optimize for a stated decode-work bound, not only shortest grammar.
4. **Make MDL and held-out pages the rejection test.** Compare `model description + encoded choices + literal residual` on held-out pages and versions. Reject a grammar that merely memorizes the sampled roots or whose dictionary/model distribution consumes its gain.
5. **Expand and rebalance before choosing a format.** The sample is CSS-heavy by bytes because Python.org and GOV.UK each serve large stylesheets. The 2025 Web Almanac reports a very different median mobile-homepage mix: 632 KB JavaScript, 77 KB CSS, and 22 KB HTML, with images accounting for most total page weight. A useful next sample should include JS-heavy commerce, news, application, and media pages, plus third-party resources, while preserving cache/page relationships. [2025 Page Weight](https://almanac.httparchive.org/en/2025/page-weight).

## Recommended next experiments

- Build a 30–50-page stratified sample with at least several pages per site and page class. Capture browser-requested resources (including third parties and JSON fetch/XHR responses) with privacy-safe URL handling, and retain page/order/initiator/cache metadata. Include a small interaction pass for application-like pages. Keep raw response bodies out of the repository.
- Parse HTML, CSS, and JavaScript into byte-preserving token streams. Quantify token frequencies and cross-file/site reuse, then identify repeated component-shaped productions spanning markup, selectors, and script strings.
- Implement only an offline grammar-inference analysis first. Report grammar bytes, encoded choices, residual bytes, held-out size, and predicted decode operations. This is analysis of a new model, not a codec implementation or an existing-codec tuning exercise.
- Advance to a clean-room decoder prototype only if the grammar has substantial held-out headroom and its expansions admit bounded, simple output work.

## Sources and reproducibility

- [HTTP Archive Requests table](https://httparchive.org/docs/reference/tables/requests) describes the public page/resource relation and stored response bodies.
- [2025 Web Almanac methodology](https://almanac.httparchive.org/en/2025/methodology) notes the crawl's page selection and empty-cache lab setup; its population and workload should not be conflated with this sample.
- [2025 Page Weight chapter](https://almanac.httparchive.org/en/2025/page-weight) supplies a broader comparison for resource-class mix.
- Re-run the exploratory collector and analysis with `python3 research/tools/collect_public_sample.py` and `python3 research/tools/analyze_public_sample.py`. The default data location is under `/tmp`; websites change over time, so future samples will not be byte-identical.
- Compression-size settings used here: `brotli` 1.2.0 `-q 5`; cross-resource joined streams use the same executable and setting. No decode-speed, phone, or energy measurements were made.
