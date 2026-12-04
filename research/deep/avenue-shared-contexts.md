# Avenue 4: shared contexts, dictionaries, and deltas

Back to [deep research index](README.md) · Historical case study: [SDCH and HTTP history](../compression-history.md).

## What can be shared?

Redundancy scope grows beyond ordinary within-file matching:

1. A codec's built-in static dictionary (available to all users without transfer).
2. A trained dictionary distributed alongside or ahead of a resource.
3. Another response from the same page or origin (HTML template, CSS, library bundle).
4. A previous version of the requested resource, already stored in a cache.
5. A user's previously visited content or state-specific resources.
6. Repeated strings/data across API responses, page navigations, and service-worker/offline caches.

Each scope adds potential ratio gain but also state acquisition, stale versions, privacy partitioning, cache-key complexity, synchronization and side-channel risk. The whole visit sequence must be benchmarked, not only the dictionary-compressed response.

## Modern HTTP precedent and evidence

The September 2025 Standards Track [RFC 9842](https://www.rfc-editor.org/rfc/rfc9842.html) defines Compression Dictionary Transport and the `dcb` (dictionary-compressed Brotli) and `dcz` (dictionary-compressed Zstandard) content codings. The client advertises dictionary-aware encodings and a matching dictionary; cacheable responses vary on `Accept-Encoding` and `Available-Dictionary`; dictionaries are identified/validated by SHA-256; use is restricted to secure HTTPS contexts. Same-origin/CORS readability protections and server-side cross-origin precautions are part of the specification.

This is more than a speculative idea: Chrome's 2025 Search deployment account reports a 23% average reduction in HTML payload size versus standard Brotli on that specific result-page workload, using a separate representative dictionary with browser cache handling. The denominator, repeat-visit behavior, and site structure matter; it is not a global web average. [Chrome Search deployment](https://developer.chrome.com/blog/search-compression-dictionaries)

The HTTP Archive/Almanac 2025 describes sizable repeated JavaScript/CSS workloads and increasing web page weight; this supports testing cross-version bundles and templated pages but does not quantify the cache-hit opportunity directly. Use our own sequence corpus to measure it. [Page Weight chapter](https://almanac.httparchive.org/en/2025/page-weight)

## Methods to compare

- Shared Brotli / Zstd dictionaries under RFC 9842.
- Previous-version delta coding (new JS/CSS/wasm against a cached prior asset).
- Site/template dictionary, framework/library dictionary, and resource-family-trained dictionary.
- Static dictionary embedded in format versus on-demand fetched dictionary.
- Select a dictionary and codec jointly; no-dictionary fallback when it is absent or not useful.
- Client cache reuse with explicit version/hash, secure origin scoping, and bounded dictionary size.
- A local service-worker/cache path for assets where ordinary HTTP content negotiation is unavailable.

Dictionary training needs a clear objective: maximize expected bytes saved across the client population, not compression on a single page. Possible training sources include representative content samples, previous asset versions, and same-origin templates. Do not put secrets or user-specific private response content into broadly reusable dictionaries.

## Cold/warm accounting

For each origin/page family, model (N) visits and (V) resource versions. Count: initial dictionary bytes, normal compressed bytes on first visit, dictionary-compressed bytes later, dictionary refresh/expiration, cache evictions, failed hits, added request latency, and dictionary fetch concurrency. Also measure if the dictionary can be downloaded opportunistically during idle time or piggybacked as a response already needed by the page. A large ratio for a warm 2nd visit may still lose over 1–2 visits or short sessions.

Segment by browser version, origin, cache partition, cookie/privacy settings, CORS, CSP, CDN behavior, and `Vary` correctness. Cost of dictionary memory and decompression setup belongs in phone results.

## Older warning: SDCH

Chromium implemented Shared Dictionary Compression over HTTP (SDCH). Its own historical source describes dictionary advertisement, fetching, and response encoding, but also records middlebox corruption, complicated fallback/error blacklisting and cache interactions. Chrome's historical explanation notes SDCH's security risks, including oracle side channels. [Chromium SDCH implementation notes](https://chromium.googlesource.com/chromium/src/%2B/719a425c/net/sdch/) · [Chrome explanation of modern transport](https://developer.chrome.com/blog/search-compression-dictionaries)

RFC 9842 materially standardizes matching and protections, but does not make information leakage impossible. HTTP compression side channels can arise between attacker-controlled input and secrets; dictionary bytes themselves can be implicated. Treat dictionary and content with the same trust boundary, limit mixed contexts, and model observability (length and timing). [RFC 9110 §17.6](https://www.rfc-editor.org/rfc/rfc9110.html#section-17.6) · [RFC 9842 §9](https://www.rfc-editor.org/rfc/rfc9842.html#section-9)

## Initial assessment

This remains a practical repeat-visit and highly templated-workload avenue because standards and browser implementations exist. The current small source sample found only about 3% extra same-origin compression for a cold visit, so shared contexts are no longer the presumed cold-page breakthrough. The differentiating research is dictionary generation/selection, amortization and scheduling. Pursue with a measured cache-state matrix and security model.
