// Copyright 2026 Velo Project.
// Drop-in Chromium net::FilterSourceStream adapter for Content-Encoding: velo.
// Place in: net/filter/velo_source_stream.cc

#include "net/filter/velo_source_stream.h"

#include <cstdint>
#include <memory>
#include <utility>

#include "base/check_op.h"
#include "base/memory/ptr_util.h"
#include "net/base/io_buffer.h"
#include "net/base/net_errors.h"
#include "third_party/velo/libvelo.h"

namespace net {

struct VeloSourceStream::Impl {
  velo_stream_decoder_t* decoder = nullptr;

  Impl() : decoder(velo_stream_create()) {}
  ~Impl() {
    if (decoder) {
      velo_stream_destroy(decoder);
      decoder = nullptr;
    }
  }
};

VeloSourceStream::VeloSourceStream(std::unique_ptr<SourceStream> upstream,
                                   std::unique_ptr<Impl> impl)
    : FilterSourceStream(SourceStream::TYPE_VELO, std::move(upstream)),
      impl_(std::move(impl)) {}

VeloSourceStream::~VeloSourceStream() = default;

// static
std::unique_ptr<FilterSourceStream> VeloSourceStream::Create(
    std::unique_ptr<SourceStream> upstream) {
  auto impl = std::make_unique<Impl>();
  if (!impl->decoder) {
    return nullptr;
  }
  return base::WrapUnique(
      new VeloSourceStream(std::move(upstream), std::move(impl)));
}

base::expected<size_t, Error> VeloSourceStream::FilterData(
    IOBuffer* output_buffer,
    size_t output_buffer_size,
    IOBuffer* input_buffer,
    size_t input_buffer_size,
    size_t* consumed_bytes,
    bool upstream_eof_reached) {
  *consumed_bytes = 0;

  if (reached_done_) {
    // Reject trailing garbage after a complete Velo frame unless EOF.
    if (input_buffer_size > 0) {
      return base::unexpected(ERR_CONTENT_DECODING_FAILED);
    }
    return 0;
  }

  const uint8_t* in_ptr =
      input_buffer ? reinterpret_cast<const uint8_t*>(input_buffer->data())
                   : nullptr;
  uint8_t* out_ptr =
      output_buffer ? reinterpret_cast<uint8_t*>(output_buffer->data())
                    : nullptr;

  size_t consumed = 0;
  size_t written = 0;
  velo_stream_status_t status = velo_stream_feed(
      impl_->decoder, in_ptr, input_buffer_size, &consumed, out_ptr,
      output_buffer_size, &written);

  *consumed_bytes = consumed;

  switch (status) {
    case VELO_STREAM_DONE:
      reached_done_ = true;
      return written;

    case VELO_STREAM_OK:
      return written;

    case VELO_STREAM_NEED_INPUT:
      // If upstream reached EOF before Velo frame completed, the stream is
      // truncated (unless zero bytes were ever sent, which is an empty body).
      if (upstream_eof_reached && written == 0) {
        if (velo_stream_total_written(impl_->decoder) == 0 &&
            input_buffer_size == 0) {
          return 0;
        }
        return base::unexpected(ERR_CONTENT_DECODING_FAILED);
      }
      return written;

    case VELO_STREAM_ERROR:
    default:
      return base::unexpected(ERR_CONTENT_DECODING_FAILED);
  }
}

std::string VeloSourceStream::GetTypeAsString() const {
  return "VELO";
}

}  // namespace net
