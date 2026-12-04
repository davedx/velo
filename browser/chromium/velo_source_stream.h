// Copyright 2026 Velo Project.
// Drop-in Chromium net::FilterSourceStream adapter for Content-Encoding: velo.
// Place in: net/filter/velo_source_stream.h

#ifndef NET_FILTER_VELO_SOURCE_STREAM_H_
#define NET_FILTER_VELO_SOURCE_STREAM_H_

#include <memory>
#include <string>

#include "net/base/net_export.h"
#include "net/filter/filter_source_stream.h"
#include "net/filter/source_stream.h"

namespace net {

class IOBuffer;

// Decodes an HTTP response body encoded with `Content-Encoding: velo`
// (Velo VL08 framed bitstream) incrementally as HTTP/1.1, HTTP/2, or HTTP/3
// network chunks arrive.
//
// Because Velo starts large assets with an 8 KiB first block, Chromium's HTML
// preload scanner and streaming JS parser receive the first 8 KiB of plaintext
// within ~8 us of the first network packet arriving.
class NET_EXPORT_PRIVATE VeloSourceStream : public FilterSourceStream {
 public:
  VeloSourceStream(const VeloSourceStream&) = delete;
  VeloSourceStream& operator=(const VeloSourceStream&) = delete;

  ~VeloSourceStream() override;

  // Creates a VeloSourceStream wrapping |upstream|. Returns nullptr on OOM.
  static std::unique_ptr<FilterSourceStream> Create(
      std::unique_ptr<SourceStream> upstream);

 private:
  struct Impl;

  explicit VeloSourceStream(std::unique_ptr<SourceStream> upstream,
                            std::unique_ptr<Impl> impl);

  // FilterSourceStream implementation:
  base::expected<size_t, Error> FilterData(IOBuffer* output_buffer,
                                           size_t output_buffer_size,
                                           IOBuffer* input_buffer,
                                           size_t input_buffer_size,
                                           size_t* consumed_bytes,
                                           bool upstream_eof_reached) override;

  std::string GetTypeAsString() const override;

  std::unique_ptr<Impl> impl_;
  bool reached_done_ = false;
};

}  // namespace net

#endif  // NET_FILTER_VELO_SOURCE_STREAM_H_
