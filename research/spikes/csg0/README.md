# CSG-0 reference implementation

This is the clean-room reference implementation proposed in [the spike plan](../component-grammar-spike.md). It is deliberately restricted to bounded template expansion:

- The decoder accepts a raw stream or an in-band table of templates with zero through four slots.
- `CALL` emits fixed source-byte fragments and exact slot bytes. It does not parse input, follow output references, recurse, or retain cross-response state.
- The encoder discovers repeated complete HTML tags and CSS declarations. It creates exact-byte templates and templates whose attribute/declaration values are slots.
- Anything outside those conservative spans remains literal bytes.

Build with `make`, then use:

```sh
build/csg0 encode --kind html --mode csg --templates both page.html page.csg
build/csg0 decode page.csg reconstructed.html
build/csg0 inspect page.csg
build/csg0 bench page.html page.csg 50
```

`--templates exact`, `skeleton`, `both`, and `none` support the planned ablation. `--mode auto` selects the smaller of the raw and CSG containers. `--mode csg` forces the structural stream for measurement. The container has a magic number, version, original length, template limits, a block-local canonical Huffman command stream when it is smaller than raw commands, and FNV-1a output checksum. Its format is intended only for the spike.

`bench` encodes the input with in-process Brotli quality 5, then measures repeated CSG-0 and Brotli decode loops. It is a decoder microbenchmark; it is not a browser page-load measurement.

The first completed experiment and its stop decision are in [results-public-sample.md](results-public-sample.md).
