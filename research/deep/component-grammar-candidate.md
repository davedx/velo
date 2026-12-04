# Candidate A: byte-exact component grammar with bounded expansion

Back to [deep research index](README.md) · Decision context: [elimination review](elimination-review.md) · Theory plan: [next-phase theory](../next-phase-theory.md) · Evidence so far: [source-structure screen](../source-structure-screen.md) · Proposed experiment: [implementation spike](../spikes/component-grammar-spike.md).

## Claim to test

Production web resources may have a low-description-length representation as **concrete-syntax templates plus values**. A template is a sequence of fixed original byte fragments with a small number of byte slots. The decoder selects a template, writes its fragments and slot bytes in order, and otherwise writes a raw literal block. This preserves every input byte while potentially replacing repeated structural boilerplate with one inexpensive, predictable expansion.

The claim is deliberately narrower than “a grammar compresses the web.” It must show a sizeable *actual* size or decode-work advantage over Brotli after paying for templates, identifiers, literals, framing, and escapes. Existing evidence only shows token overlap and high byte-level structure; it does not show this code beats any baseline.

## Why this is a distinct algorithmic hypothesis

General byte compressors see recurring byte strings. A web generator frequently produces related strings whose fixed scaffolding repeats while identifiers, values, whitespace, quote styles, and order vary. For example, one source may contain multiple exact shapes of:

```html
<section class="SLOT" data-id="SLOT">
```

The fixed bytes and the two value spans can be represented by one template invocation. A CSS resource can similarly use a selector/declaration shape. A component-level model may recognize the same name in related roles without requiring a DOM or normalized syntax.

This differs from a semantic re-encoding: the chosen template stores its exact punctuation, spelling, whitespace, quoting, and order. It differs from a generic recursive grammar because slot content is inserted as original bytes and no template calls another template in the first design. It differs from a page-wide shared dictionary because the first spike works independently per response; a static per-release table is a later experiment with its distribution cost charged separately.

## Prior art and the usable lessons

| Work | What it establishes | Why it is insufficient directly | What Candidate A borrows |
|---|---|---|---|
| [Kieffer & Yang, grammar-based codes](https://doi.org/10.1109/18.841160) | A straight-line grammar that generates one string can form a universal lossless code under stated conditions. | Universality and eventual rate say nothing about small web objects, decoder cost, byte-exact web syntax, or a practical grammar inference rule. | Charge the grammar/model as part of the description, using an MDL objective. |
| [Larsson & Moffat, Re-Pair](https://doi.org/10.1109/5.892708) | Offline pair substitution can infer a dictionary/straight-line grammar for a single sequence. | Exact smallest grammar is intractable; unrestricted rules can create deep expansion paths and do not identify parameterized web scaffolds. | Offline encoder freedom and dictionary inference; use it as a control, not the wire design. |
| [TreeRePair](https://arxiv.org/abs/1007.5406) | Re-Pair can generalize to repeated tree structure, and its reported grammars can be competitive with XML compressors. | It assumes a tree representation. HTML can be malformed and an XML/DOM tree loses lexical detail needed for byte reconstruction. | Repeated structure can be more useful than repeated characters; maintain only a lossless concrete-syntax scan. |
| [EXI](https://www.w3.org/TR/exi/) | Grammar-selected event codes and small datatype representations can be decoded with a simple repeated procedure; schema-less and schema-informed grammars are both possible. | EXI represents an XML information set. It may omit lexical distinctions, and its grammar machinery is not an HTTP byte codec. | Event/choice streams, bounded alternatives, and a separately charged shared grammar. |
| [XMill](https://doi.org/10.1145/342009.335405) | Separating XML structure from values and grouping values by context improved its studied XML compression. | It targets XML and its result is corpus-specific; reordering/grouping values conflicts with a streaming byte-exact reconstruction unless order is explicitly restored. | Keep value streams attached to context but reconstruct in original order. |
| [WOFF2](https://www.w3.org/TR/WOFF2/) | A web format can specify reversible preprocessing before generic compression; transforms are optional and precisely versioned. | Font tables have a stable binary schema, unlike arbitrary web text. | Versioned transform modes, raw/null path, total decoder bounds, and exact inverse transforms. |
| [Brotli](https://www.rfc-editor.org/rfc/rfc7932.html) | Strong web baseline: LZ backreferences, context modeling, and static dictionary references already exploit common web text. | It is the benchmark to exceed; structure-like repetition alone is not evidence of unused redundancy. | Baseline and adversary: prove a benefit after Brotli's existing machinery, not before it. |

The historical lesson is positive but sharp: structure-aware source codes work when their structural model is genuinely shared and cheap. The web-specific constraint is harder because we must preserve lexical source and because modern Brotli already models many local byte contexts.

## Format family under consideration

Call the initial family **CSG-0** (Concrete Syntax Grammar, depth zero). This is a research name, not a proposed HTTP `Content-Encoding`.

### Encoder input and totality

The encoder reads arbitrary bytes and produces either a CSG-0 stream or raw bytes. A resource-class scanner may recognize likely HTML, CSS, JavaScript, or JSON regions, but it never needs to establish semantic validity. Any ambiguous, malformed, unsupported, overlong, or adversarial span becomes a literal. A successful decode must satisfy:

```
decode(encode(x)) = x
```

for every byte string `x` accepted by the encoder. The decoder does not run an HTML, CSS, JavaScript, or JSON parser.

### Template form

Each template `T` is an acyclic record:

```
T = fixed_0, SLOT, fixed_1, SLOT, ..., fixed_k
```

where `0 ≤ k ≤ 4`, each fixed fragment is a literal byte string, and a slot emits a separately encoded original byte span. The encoder may invoke only a template whose concatenation exactly matches a source span. Templates do not call templates in CSG-0. Later versions may permit a bounded DAG, but that is outside the spike.

The stream has only three operations:

| Operation | Payload | Decoder work |
|---|---|---|
| `RAW` | byte length + bytes | one bounded literal copy |
| `CALL` | template ID + `k` slot lengths/bytes | write at most five fixed fragments and four values |
| `END` | final checksum/length metadata | validation only |

The template table can be transmitted in the resource or selected by a versioned static-table ID. The first spike must count both variants separately. Each template records its fixed fragments exactly; there is no normalized tag name, decoded entity, canonical whitespace, or inferred attribute order.

### Decoder cost contract

For a `CALL(T)`, output is a fixed sequence of at most nine writes/copies plus slot-byte copies. It needs no recursive expansion, output back-reference, parsing state, hash lookup, or data-dependent traversal. Decoder metadata limits include:

- at most 4 slots per template;
- explicit maximum template count and fixed-fragment bytes;
- explicit per-slot and total output limits before allocation/copy;
- no recursion and constant decoder call-stack use;
- a block-local table only; no cross-response state in CSG-0;
- raw fallback for any resource whose table/header fails the encoder's net-benefit check.

This is intentionally more constrained than general straight-line grammars. General grammar balancing can bound derivation depth logarithmically—[Ganardi, Jeż & Lohrey](https://arxiv.org/abs/1902.03568) give a linear-time transformation to depth `O(log |w|)`—but a stackless, shallow template machine gives a more direct bound for streaming browser reconstruction.

### Code lengths and MDL accounting

Let `G` be the template table and `P` the sequence of operations. The true accounting is:

```
L_CSG(x) = L(header) + L(G) + L(P | G) + L(slot and raw bytes | context) + L(integrity)
```

An encoder can choose templates by minimizing `L_CSG(x) + λ W(P)`, where `W(P)` is a calibrated estimate of decoder operations, memory traffic, and dependency depth. A template is admitted only if its reuse pays for its exact definition, invocation IDs, slot lengths, and any entropy-table setup. `λ` should be varied to produce a size/work frontier, not treated as a universal constant.

This rule prevents a common error in structure-compression claims: declaring a vocabulary free because it was generated by the encoder or supplied by an uncounted build pipeline.

## Concrete-syntax discovery

The scanner produces exact spans and conservative labels, for example:

- HTML-like: tag delimiter/name, attribute-name separator, exact quoted/unquoted value, text, comment/raw-text candidate;
- CSS-like: selector fragment, property, punctuation, comment/string, declaration value;
- JavaScript-like: identifier, keyword, string/comment, punctuation, template-literal segment;
- JSON-like: delimiter, string lexeme, number lexeme, literal, whitespace.

Labels only guide candidate discovery. The final template is checked against source bytes, so a scanner false positive cannot make output incorrect. It can only fail to find a useful template. At the first ambiguous boundary—particularly HTML raw-text elements, CSS/JS escapes, JavaScript regular-expression ambiguity, or invalid JSON—the scanner must emit raw until it safely resynchronizes.

Candidate templates come from repeated runs of compatible labeled spans and from “skeletons” that replace up to four varying spans with slots. Candidate scoring must use byte representation costs, not token counts. The spike should compare four discoverers:

1. exact repeated byte substrings;
2. repeated token-kind runs;
3. one-to-four-slot skeletons formed from aligned concrete spans;
4. generic Re-Pair on the same input as a non-web-specific control.

If slot skeletons do not materially beat exact substrings after table cost, the semantic labeling adds complexity without information and should be dropped.

## Why not a full AST, general CFG, or schema

- **AST/DOM:** rejects the byte contract and would require mirroring browser error recovery.
- **General recursive CFG:** gains expressiveness but introduces stack depth, indirect reads, expansion-bomb complexity, and a harder cost model. It is only justified if shallow templates leave large measured headroom.
- **Required schema:** could help stable APIs, but it changes deployment and excludes ordinary responses. A static grammar ID is a later conditional-coding experiment, reported separately for cache hits and misses.
- **Cross-resource table in the first spike:** mixes a weak cold-visit hypothesis with the within-resource question. It belongs in a follow-on only if CSG-0 succeeds.

## Primary risks and falsifiers

1. **Brotli already captures the useful redundancy.** Structural templates will fail to pay for table and slot metadata.
2. **Web syntax has too much entropy in values.** Skeletons may identify fixed punctuation while transmitting most bytes unchanged.
3. **Minified JavaScript defeats concrete token templates.** Short identifiers and packed syntax may leave little fixed structure.
4. **Scanner coverage is unsafe or costly.** Too many raw fallbacks remove benefit, while a complicated scanner undermines the decoder-speed premise even if it only runs on the encoder.
5. **Fast expansion does not improve page time.** Browser parsing, JavaScript execution, network delay, or existing Brotli throughput may dominate.
6. **In-band model cost dominates small resources.** The useful regime may be only large static bundles, which must be reported honestly rather than averaged away.

## What would count as promising

Before a browser patch, CSG-0 must show all of the following on held-out resources:

1. Exact round trips, including deliberately malformed/truncated input and arbitrary-byte fallback cases.
2. A material improvement in actual coded size or a material decoder-work advantage after all header/table bytes are counted.
3. Template use that generalizes across unseen resources or releases; per-file memorization alone is not enough.
4. A simple direct decoder that has a credible path to substantially higher throughput than Brotli, measured first in a standalone ARM benchmark.

The proposed [implementation spike](../spikes/component-grammar-spike.md) makes these requirements measurable and gives explicit stop conditions.
