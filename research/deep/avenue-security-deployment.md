# Avenue 7: security, HTTP and deployment constraints

Back to [deep research index](README.md) · Related: [shared-context methods](avenue-shared-contexts.md), [web-aware encodings](avenue-web-structured.md).

## A new codec is a protocol and ecosystem proposition

HTTP content codings are negotiated with `Accept-Encoding`, described in `Content-Encoding`, and must be interoperable across origin servers, CDNs, proxies, browsers, service workers and caches. RFC 9110 says content coding preserves the underlying media type and information. A new coding needs a registration/specification, test vectors, fallback semantics, cache variation, and decoder availability. A modified browser makes initial evaluation possible but does not by itself solve deployment.

There are at least four rollout paths:

1. New HTTP `Content-Encoding`, eventually standardized and browser-advertised.
2. Experimental/controlled browser feature or enterprise build.
3. Application-level decoder (for downloaded objects the page controls), with WASM/JS startup and CPU costs.
4. New file/media representation for a narrow class (fonts, JSON, Wasm, bundles), rather than universal body coding.

An important update to the deployment baseline: ordinary `Content-Encoding: zstd` is no longer only an experimental-browser path. Chrome added it in version 123, Firefox in 126, and Safari in 26.3; Safari's feature is available on the corresponding new OS releases, not earlier macOS versions. This creates a useful test of whether the opportunity lies in a novel decoder or in choosing/building a better stream within an already deployable family. It does not mean all clients or intermediaries support it, so negotiate from `Accept-Encoding` and keep a fallback. [Chrome 123 announcement](https://developer.chrome.com/blog/chrome-123-beta) · [Firefox 126 release notes](https://www.mozilla.org/en/firefox/126.0/releasenotes/) · [Safari 26.3 announcement](https://webkit.org/blog/17798/webkit-features-for-safari-26-3/).

The Safari announcement also makes an empirical caution visible: a newly supported coding path can still have transport-combination bugs. A report against Safari 26.3.1 describes a hang for Zstd over TLS with HTTP/1.1 chunked keep-alive responses, while HTTP/2 and HTTP/3 were unaffected in the report. Treat this as a targeted compatibility case to reproduce, not evidence that Zstd is broadly unreliable. [WebKit bug 311087](https://bugs.webkit.org/show_bug.cgi?id=311087).

The design should choose which path it targets before optimize-only format decisions such as exotic framing or cross-resource state.

## Protocol layers are distinct

- Media formats may already compress their payloads (images, video, fonts, archives). Recompressing can add bytes and CPU.
- HTTP body content coding compresses a representation end-to-end and is negotiated between user agent and server.
- HTTP/2 HPACK and HTTP/3 QPACK compress header fields, with state/ordering rules separate from bodies. QPACK was designed for QUIC's out-of-order transport and offers control over blocked streams. [RFC 9204](https://www.rfc-editor.org/info/rfc9204/)
- Hop-by-hop link compression applies between intermediaries and may save radio/backhaul but consumes intermediate CPU and changes trust boundaries.

Keep measurements scoped to the body codec, then separately include header, framing, TLS/QUIC record and request overhead in page-level results.

## Security constraints

RFC 9110 §17.6 describes attacks where attacker-controlled and confidential content share compression context; response length differences can leak secrets. RFC 9114 gives parallel warnings for HTTP/3. The best general mitigation is disabling compression on sensitive mixed content or isolating the sources. [RFC 9110](https://www.rfc-editor.org/rfc/rfc9110.html#section-17.6)

For Compression Dictionary Transport, RFC 9842 adds requirements: HTTPS-only for compatibility; same-origin dictionary matching; CORS/readability checks; SHA-256 dictionary validation; request/cross-origin precautions; and server responsibility not to vary dictionary or injected content in ways that expose secrets. Dictionaries must be managed as trusted content and can themselves reveal content. [RFC 9842 security section](https://www.rfc-editor.org/rfc/rfc9842.html#section-9)

Any decoder also needs resource limits for output size, window/dictionary size, nesting/grammar expansion, checksum behavior, CPU time, malformed input, and allocation. A compressed-input-to-output ratio limit can bound memory but must not reject valid high-ratio content. Provide clear corruption errors and fuzzing coverage before production.

## Deployment lessons from historical systems

The Chromium SDCH notes document practical failures beyond compression ratio: middleboxes damaged the nonstandard encoding; server fallback inconsistencies could fail requests; error recovery/blacklisting became complex; cache entries could store encodings that did not suit a later request. [Chromium SDCH source notes](https://chromium.googlesource.com/chromium/src/%2B/719a425c/net/sdch/)

Modern RFC 9842 negotiates dictionary availability explicitly and requires `Vary` behavior for cacheable responses. Still test intermediary behavior, CDN cache keys, `Vary` cardinality, dictionary rotation, multi-origin pages, privacy partitioning, CSP, CORS, offline behavior, and rollback.

Keep the browser support questions for `dcb`/`dcz` separate from support for ordinary Brotli/Zstd. The latter is documented by all three major browser engines; the dictionary encodings have a standards track and a Chrome deployment account, but that alone does not establish universal browser, CDN, or proxy support. Record browser version, OS, `Accept-Encoding`, dictionary availability, and CDN behavior in the test matrix.

## Feasibility and migration questions

- Does the codec's benefit justify a browser change, or can it compose with an existing format and decoder?
- Can a CDN compress assets in advance, or does the encoder need to run per response? How does that change cost and response latency?
- Can users get the decoder through a stable browser release and avoid duplicate fallback bytes?
- How long must old encodings remain supported? Is version negotiation robust through caches?
- Is there an incremental deployment path that lets one origin test without poisoning shared caches or breaking unsupported clients?
- What does dictionary or decoder distribution do to privacy partitioning and tracking surfaces?

## Initial assessment

Interoperability may dominate the product's achievable impact. The safe path for the research program is to prototype in the lightly modified browser and server as DESIGN.md proposes, but score deployability explicitly. Favor designs that can first reuse Brotli/Zstd framing, dictionary transport or an existing content coding when possible. For fundamentally new syntax, include standardization and migration work in the definition of “winning,” not as afterthought.
