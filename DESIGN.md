# Compression algorithm for the modern web

We are designing a new compression algorithm for the modern web. This will be a fun and exciting journey! No research avenue is off limits. The only goal is to beat the existing algorithms like Brotli (what a silly name) soundly over the head.

The goal is primarily performance: even if our compressed size is a little larger, if a browser (especially on a modern smartphone) can decompress the files faster overall, then that's a win. Bonus points for energy efficiency.

## Quantitative goals

To be decided. We will first do a broad research sweep of all state of the art papers, technical blogs, conference presentations and so on in the exciting field of data compression. We will leave no stone unturned here, and then write up a report summarizing the most promising avenues, and how elements of those avenues could perhaps be combined.

## Implementation

We will build a reference implementation that runs on a web applicaton server and on a lightly modified smartphone browser, so we can give real-world benchmarks of our compression algorithm.

## What winning looks like

Not 2.3% better compression than Brotli or 3.1% faster than gzip on AVX-512 chips. We want to blow them out of the water, on regular consumer hardware. We want to give them a spanking and make them wonder why they never thought of this first.

## Subject matter

This will be a compression algorithm for the _modern web_. We must consider the most common kinds of files sent over the modern web, and the transport protocols used to send them; we are not building a general purpose compression algorithm.
