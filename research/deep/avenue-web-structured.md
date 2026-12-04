# Avenue 3: web-aware transforms and structured representations

Back to [deep research index](README.md) · Related: [statistical / grammar methods](avenue-models-transforms-grammar.md), [shared contexts](avenue-shared-contexts.md).

## Central question

Should the server send the original byte sequence under a generic content coding, or a reversible structured representation that removes syntax redundancy before compression? The modified browser in the project makes alternative representations researchable, but deployment has a high compatibility bar. Distinguish three goals:

1. **Lossless content coding:** reconstruct exactly the same bytes before normal parsing; this fits HTTP `Content-Encoding` semantics.
2. **Reversible semantic encoding:** reconstruct the same document information set or program behavior, but not necessarily original bytes; requires a different layer/contract and can break signatures, source maps, diagnostics or content digests.
3. **Lossy/selective delivery:** omit or alter content. This is a separate product problem and should not be called lossless compression.

## Strong precedent: WOFF2

WOFF2 is a web-native proof that a specialized representation can combine content-aware preprocessing with a generic byte compressor while still decoding fast on mobile devices. The W3C Recommendation says WOFF2 gains over WOFF1 come from improved entropy coding plus preprocessing/optimization that reduces redundancy in font tables; the format uses one Brotli stream for compressed tables, and its decoder can combine or stream stages. It is widely implemented in browsers. [W3C WOFF2 Recommendation](https://www.w3.org/TR/WOFF2/)

This is an important idea source, but fonts are structured binary assets with stable table schemas. HTML/JS are more open-ended, dynamically generated, and exposed to frequent browser parser features. The experiment is whether simple deterministic transforms on known resource classes can mirror the WOFF2 pattern without duplicating a full grammar/parser stack.

## XML and structured-data precedents

- **EXI:** a W3C binary representation of XML information sets using built-in or schema-informed grammars and compact event/value coding. It aims at compactness, performance, battery, code size and memory, and may optionally apply DEFLATE after structural encoding. This implies structure-aware encoding can be fast and interoperable when both endpoints share semantics, but it is not byte-transparent and adoption is limited by XML/schema ecosystem assumptions. [W3C EXI](https://www.w3.org/TR/exi/)
- **XMill:** an XML-specific compressor groups values by path/context and applies datatype-specific compressors. Its SIGMOD report describes roughly twice gzip compression on its studied XML corpus at similar speed, a workload-specific older result. This offers a useful “structure split then specialized coding” pattern, but HTML is not arbitrary XML and JSON/JavaScript have different grammars. [Original paper](https://sigmodrecord.org/publications/sigmodRecord/0006/pdfs/XMILL_%20An%20Efficient%20Compressor%20for%20XML%20Data..pdf)
- **CBOR / binary API formats:** changing JSON into a binary data model can remove repeated keys, quotes and decimal text. This is representation design, not compression. It may matter for API responses if the application/browser stack can negotiate and consume it directly; conversion and compatibility costs belong in the end-to-end accounting. [CBOR RFC 8949](https://www.rfc-editor.org/rfc/rfc8949.html)

## Candidate reversible transforms for web payloads

- **HTML:** compact tag/attribute IDs; dictionary of common attribute sequences; separate markup, attribute values and text runs; encode numeric entities, whitespace and case only if exactly reconstructible; tokenize URL/doctype patterns. Must preserve raw-text elements, comments, malformed-but-accepted HTML, encoding, and byte sequences.
- **JSON:** dictionary/string-table for property names and common values; structure-aware encoding of arrays/objects/numbers; static schema hints for stable APIs. Measure dictionary/table cost on small messages and dynamic values.
- **JavaScript / CSS:** tokenize lexical grammar, assign IDs to repeated identifiers/keywords/operators, and entropy-code token categories. Exact source preservation is possible if whitespace/comments are represented, but minified bundles already have fewer spaces; source maps and signed assets may require original bytes.
- **Wasm / binary assets:** exploit section structure, repeated types/imports/instructions or use code-aware transforms. Existing Wasm compression work may be distinct from text codecs; characterize sizes and decoder integration before inclusion.
- **Unicode text:** UTF-8 byte coding versus codepoint/word/token coding, language and script-aware dictionaries, and normalization. Avoid normalization unless byte/semantic contract allows it; web text is multilingual and may contain arbitrary binary bytes.

## How to screen without overcommitting

Take representative corpus slices, then compute a transform's *total* cost: transformed output, side tables and framing, dictionary/train data, decoder code, CPU for transform+generic decode, and output reconstruction. Compare: Brotli directly; transform+Brotli; transform+simple coder; and transform identity. Separate tiny objects from large bundles. Parse/serialize stages must be streamed and measured on mobile; otherwise byte savings may be erased by an extra parse pass.

Do not start with a complete JavaScript parser or schema requirement. First test inexpensive byte-level or lightweight lexical transforms, using exact round-trip checks and real-world files. A large win that requires content-type certainty, exact same parser version, or origin-specific schemas may be a niche mode rather than universal web compression.

## Status after elimination review

Reject parsing HTML into a DOM and serializing it as the codec representation: it does not preserve the original byte sequence and can erase distinctions in malformed source even though browser error recovery is defined by the HTML standard. Keep byte-preserving tokenization with raw residuals, and add standalone plus interaction-driven JSON to the corpus. The Web Almanac's 0 KB median JSON alongside a 117.6 MB mobile outlier argues for a tail/API track, not making JSON the dominant median workload by assumption. See [elimination review](elimination-review.md).

## Initial assessment

This is a live, underexplored direction. WOFF2 suggests that preprocessing can beat generic compression on a structured asset while keeping a fast decoder. XMill/EXI demonstrate richer structural coding but expose substantial contract and implementation costs. The next screen should prioritize HTML/JSON and fonts/Wasm profiling, followed by small token transforms on JS/CSS. Keep any semantic re-encoding separate from the proposed transparent content-coding codec until the product explicitly allows it.
