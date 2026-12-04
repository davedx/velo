# Velo Integration Kit for Chromium (Desktop & Android ARM64)

This directory contains a production-structured `net::FilterSourceStream` adapter for serving and decoding `Content-Encoding: velo` directly inside Chromium's network stack.

## 1. Files Included

- `velo_source_stream.h` — `net::VeloSourceStream` declaration (matches modern Chromium `base::expected<size_t, Error> FilterData(...)` API).
- `velo_source_stream.cc` — Incremental streaming implementation calling the C ABI in `third_party/velo/libvelo.h`.

## 2. Copying Velo Into a Chromium Checkout

```bash
# From your Chromium src/ root:
mkdir -p third_party/velo
cp /path/to/velo/velo/libvelo.h           third_party/velo/
cp /path/to/velo/velo/libvelo.cpp         third_party/velo/
cp /path/to/velo/velo/velo.hpp            third_party/velo/
cp /path/to/velo/velo/velo.cpp            third_party/velo/
cp /path/to/velo/velo/velo_huff.hpp       third_party/velo/
cp /path/to/velo/velo/velo_web_dicts.hpp  third_party/velo/

cp /path/to/velo/browser/chromium/velo_source_stream.h  net/filter/
cp /path/to/velo/browser/chromium/velo_source_stream.cc net/filter/
```

Create `third_party/velo/BUILD.gn`:

```gn
source_set("velo") {
  sources = [
    "libvelo.cpp",
    "libvelo.h",
    "velo.cpp",
    "velo.hpp",
    "velo_huff.hpp",
    "velo_web_dicts.hpp",
  ]
  cflags_cc = [ "-O3" ]
  if (current_cpu == "arm64") {
    # Enables ARMv8 NEON + hardware CRC32C instructions used by Velo
    cflags_cc += [ "-march=armv8-a+crc" ]
  }
}
```

## 3. Exact Chromium Wiring Points (5 Minimal Edits)

1. **`net/filter/source_stream_type.h`** (or `source_stream.h` in older branches):
   Add `kVelo` / `TYPE_VELO` to `SourceStreamType`.

2. **`net/filter/filter_source_stream.cc`**:
   In `FilterSourceStream::ParseEncodingType(std::string_view encoding)`:
   ```cpp
   if (base::EqualsCaseInsensitiveASCII(encoding, "velo")) {
     return SourceStreamType::kVelo;
   }
   ```

3. **`net/url_request/url_request_http_job.cc`**:
   In `URLRequestHttpJob::SetUpSourceStream()` switch statement:
   ```cpp
   case SourceStreamType::kVelo:
     upstream = VeloSourceStream::Create(std::move(upstream));
     break;
   ```

4. **`net/http/http_network_transaction.cc`** (Advertise `velo` over HTTPS / localhost):
   In `BuildRequestHeaders()`:
   ```cpp
   // Advertise alongside gzip, deflate, br, zstd on secure origins / local bench:
   advertised_encodings += ", velo";
   ```
   *(Match Chromium's `zstd` rollout pattern: gate behind a `base::Feature` such as `features::kVeloContentEncoding` so you can A/B test `br` vs `velo` with `--enable-features=VeloContentEncoding` vs `--disable-features=VeloContentEncoding`.)*

5. **`net/BUILD.gn`**:
   Add `"filter/velo_source_stream.cc"` and `"filter/velo_source_stream.h"` to `component("net")` sources, and add `"//third_party/velo"` to `deps`.

## 4. Building for Android ARM64 Smartphone Testing

```bash
gn gen out/AndroidArm64 --args='
  target_os = "android"
  target_cpu = "arm64"
  is_debug = false
  is_official_build = true
  symbol_level = 1
  use_thin_lto = true
'
autoninja -C out/AndroidArm64 chrome_public_apk
adb install -r out/AndroidArm64/apks/ChromePublic.apk
```

## 5. End-to-End Smartphone A/B Measurement Protocol

1. Start the Velo reference HTTP server on your host machine:
   ```bash
   python3 server/velo_server.py --corpus /tmp/velo-web-corpus --port 8080
   adb reverse tcp:8080 tcp:8080
   ```
2. Run paired A/B page-load traces on the phone:
   - **Baseline (`br`)**: launch with `--disable-features=VeloContentEncoding`
   - **Treatment (`velo`)**: launch with `--enable-features=VeloContentEncoding`
3. Capture hardware metrics:
   - **CPU cycles & instructions**: `simpleperf stat -p $(pidof org.chromium.chrome)`
   - **Decode latency & main-thread paint**: Perfetto system trace (`net`, `blink`, `v8`, `loading` categories) measuring `NavigationStart -> FirstContentfulPaint (FCP)` and `VeloSourceStream::FilterData` vs `BrotliSourceStream::FilterData` cumulative CPU time.
   - **Battery / energy**: Monsoon Power Monitor or Android `dumpsys batterystats` over 500 repeated page reloads.
