"""Zero-dependency ctypes bindings to native libvelo, libbrotli, libzstd, and gzip."""

import ctypes
import gzip
import os
import subprocess
import zlib
from pathlib import Path

ROOT_DIR = Path(__file__).resolve().parent.parent
VELO_LIB_PATH = ROOT_DIR / "velo" / "build" / ("libvelo.dylib" if os.uname().sysname == "Darwin" else "libvelo.so")


def _pkg_lib_dir(pkg: str) -> Path:
    out = subprocess.check_output(["pkg-config", "--libs-only-L", pkg]).decode().strip()
    for tok in out.split():
        if tok.startswith("-L"):
            return Path(tok[2:])
    raise RuntimeError(f"Could not locate library dir for {pkg}")


def _load_shlib(lib_dir: Path, base: str) -> ctypes.CDLL:
    ext = ".dylib" if os.uname().sysname == "Darwin" else ".so"
    cand = lib_dir / f"lib{base}{ext}"
    if cand.exists():
        return ctypes.CDLL(str(cand))
    for p in sorted(lib_dir.glob(f"lib{base}*{ext}*")):
        return ctypes.CDLL(str(p))
    raise FileNotFoundError(f"lib{base}{ext} not found in {lib_dir}")


class VeloOptions(ctypes.Structure):
    _fields_ = [
        ("level", ctypes.c_int),
        ("dict_id", ctypes.c_int),
        ("with_checksum", ctypes.c_int),
        ("independent_chunks", ctypes.c_int),
    ]


class VeloNative:
    STREAM_OK = 0
    STREAM_DONE = 1
    STREAM_NEED_INPUT = 2
    STREAM_ERROR = -1

    def __init__(self, path: Path = VELO_LIB_PATH):
        if not path.exists():
            raise FileNotFoundError(f"Missing {path}; run `make` in velo/ first")
        lib = ctypes.CDLL(str(path))
        self.lib = lib

        lib.velo_version_string.restype = ctypes.c_char_p
        lib.velo_compress_bound.argtypes = [ctypes.c_size_t]
        lib.velo_compress_bound.restype = ctypes.c_size_t
        lib.velo_compress.argtypes = [
            ctypes.c_char_p, ctypes.c_size_t,
            ctypes.c_char_p, ctypes.c_size_t,
            ctypes.POINTER(VeloOptions),
        ]
        lib.velo_compress.restype = ctypes.c_size_t
        lib.velo_get_decompressed_size.argtypes = [
            ctypes.c_char_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)
        ]
        lib.velo_get_decompressed_size.restype = ctypes.c_int
        lib.velo_decompress.argtypes = [
            ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t
        ]
        lib.velo_decompress.restype = ctypes.c_size_t
        lib.velo_decompress_mt.argtypes = [
            ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_int
        ]
        lib.velo_decompress_mt.restype = ctypes.c_size_t
        lib.velo_decompress_prefix.argtypes = [
            ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_size_t
        ]
        lib.velo_decompress_prefix.restype = ctypes.c_size_t

        lib.velo_stream_create.restype = ctypes.c_void_p
        lib.velo_stream_reset.argtypes = [ctypes.c_void_p]
        lib.velo_stream_feed.argtypes = [
            ctypes.c_void_p,
            ctypes.c_char_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t),
            ctypes.c_char_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t),
        ]
        lib.velo_stream_feed.restype = ctypes.c_int
        lib.velo_stream_destroy.argtypes = [ctypes.c_void_p]

    @property
    def version(self) -> str:
        return self.lib.velo_version_string().decode()

    def compress(self, data: bytes, level: int = 5, dict_id: int = 0,
                 with_checksum: bool = False, independent_chunks: bool = False) -> bytes:
        opts = VeloOptions(level, dict_id, int(with_checksum), int(independent_chunks))
        bound = self.lib.velo_compress_bound(len(data))
        out = ctypes.create_string_buffer(bound)
        sz = self.lib.velo_compress(data, len(data), out, bound, ctypes.byref(opts))
        if sz == ctypes.c_size_t(-1).value:
            raise RuntimeError("velo_compress failed")
        return out.raw[:sz]

    def decompress(self, data: bytes, num_threads: int = 1) -> bytes:
        orig = ctypes.c_size_t(0)
        if not self.lib.velo_get_decompressed_size(data, len(data), ctypes.byref(orig)):
            raise RuntimeError("Invalid Velo header")
        out = ctypes.create_string_buffer(orig.value)
        if num_threads > 1:
            got = self.lib.velo_decompress_mt(data, len(data), out, orig.value, num_threads)
        else:
            got = self.lib.velo_decompress(data, len(data), out, orig.value)
        if got != orig.value:
            raise RuntimeError(f"velo_decompress failed (got={got}, expected={orig.value})")
        return out.raw[:got]

    def decompress_prefix(self, data: bytes, target_bytes: int = 4096) -> bytes:
        out = ctypes.create_string_buffer(target_bytes)
        got = self.lib.velo_decompress_prefix(data, len(data), out, target_bytes, target_bytes)
        if got == ctypes.c_size_t(-1).value:
            raise RuntimeError("velo_decompress_prefix failed")
        return out.raw[:got]

    def new_stream_decoder(self):
        return _VeloStream(self.lib)


class _VeloStream:
    def __init__(self, lib):
        self._lib = lib
        self._dec = lib.velo_stream_create()
        self._out_buf = ctypes.create_string_buffer(131072)

    def reset(self):
        self._lib.velo_stream_reset(self._dec)

    def feed_chunk(self, chunk: bytes, max_first_out: int = 0) -> tuple[list[bytes], bool]:
        """Feed one network chunk; returns (list_of_decoded_slices, is_done)."""
        parts = []
        consumed = ctypes.c_size_t(0)
        written = ctypes.c_size_t(0)
        cap = max_first_out if (0 < max_first_out < len(self._out_buf)) else len(self._out_buf)
        st = self._lib.velo_stream_feed(
            self._dec, chunk, len(chunk), ctypes.byref(consumed),
            self._out_buf, cap, ctypes.byref(written)
        )
        if written.value:
            parts.append(self._out_buf.raw[:written.value])
        if max_first_out > 0 and written.value >= max_first_out:
            return parts, (st == VeloNative.STREAM_DONE)
        while st == VeloNative.STREAM_OK:
            written.value = 0
            st = self._lib.velo_stream_feed(
                self._dec, None, 0, ctypes.byref(consumed),
                self._out_buf, len(self._out_buf), ctypes.byref(written)
            )
            if written.value:
                parts.append(self._out_buf.raw[:written.value])
        if st == VeloNative.STREAM_ERROR:
            raise RuntimeError("velo_stream_feed error")
        return parts, (st == VeloNative.STREAM_DONE)

    def close(self):
        if self._dec:
            self._lib.velo_stream_destroy(self._dec)
            self._dec = None


class BrotliNative:
    RESULT_ERROR = 0
    RESULT_SUCCESS = 1
    RESULT_NEEDS_MORE_INPUT = 2
    RESULT_NEEDS_MORE_OUTPUT = 3

    def __init__(self):
        enc_dir = _pkg_lib_dir("libbrotlienc")
        dec_dir = _pkg_lib_dir("libbrotlidec")
        self.enc = _load_shlib(enc_dir, "brotlienc")
        self.dec = _load_shlib(dec_dir, "brotlidec")

        self.enc.BrotliEncoderMaxCompressedSize.argtypes = [ctypes.c_size_t]
        self.enc.BrotliEncoderMaxCompressedSize.restype = ctypes.c_size_t
        self.enc.BrotliEncoderCompress.argtypes = [
            ctypes.c_int, ctypes.c_int, ctypes.c_int,
            ctypes.c_size_t, ctypes.c_char_p,
            ctypes.POINTER(ctypes.c_size_t), ctypes.c_char_p,
        ]
        self.enc.BrotliEncoderCompress.restype = ctypes.c_int

        self.dec.BrotliDecoderCreateInstance.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p]
        self.dec.BrotliDecoderCreateInstance.restype = ctypes.c_void_p
        self.dec.BrotliDecoderDestroyInstance.argtypes = [ctypes.c_void_p]
        self.dec.BrotliDecoderDecompressStream.argtypes = [
            ctypes.c_void_p,
            ctypes.POINTER(ctypes.c_size_t), ctypes.POINTER(ctypes.c_void_p),
            ctypes.POINTER(ctypes.c_size_t), ctypes.POINTER(ctypes.c_void_p),
            ctypes.POINTER(ctypes.c_size_t),
        ]
        self.dec.BrotliDecoderDecompressStream.restype = ctypes.c_int

    def compress(self, data: bytes, quality: int = 9) -> bytes:
        bound = self.enc.BrotliEncoderMaxCompressedSize(len(data))
        if bound == 0:
            bound = len(data) + 1024
        out = ctypes.create_string_buffer(bound)
        out_sz = ctypes.c_size_t(bound)
        ok = self.enc.BrotliEncoderCompress(quality, 22, 0, len(data), data, ctypes.byref(out_sz), out)
        if not ok:
            raise RuntimeError("BrotliEncoderCompress failed")
        return out.raw[:out_sz.value]

    def new_stream_decoder(self):
        return _BrotliStream(self.dec)


class _BrotliStream:
    def __init__(self, lib):
        self._lib = lib
        self._st = lib.BrotliDecoderCreateInstance(None, None, None)
        self._out_buf = ctypes.create_string_buffer(131072)
        self._out_addr = ctypes.addressof(self._out_buf)

    def feed_chunk(self, chunk: bytes) -> tuple[list[bytes], bool]:
        parts = []
        in_buf = ctypes.create_string_buffer(chunk, len(chunk))
        avail_in = ctypes.c_size_t(len(chunk))
        next_in = ctypes.c_void_p(ctypes.addressof(in_buf))
        while True:
            avail_out = ctypes.c_size_t(len(self._out_buf))
            next_out = ctypes.c_void_p(self._out_addr)
            res = self._lib.BrotliDecoderDecompressStream(
                self._st,
                ctypes.byref(avail_in), ctypes.byref(next_in),
                ctypes.byref(avail_out), ctypes.byref(next_out),
                None,
            )
            produced = len(self._out_buf) - avail_out.value
            if produced:
                parts.append(self._out_buf.raw[:produced])
            if res == BrotliNative.RESULT_SUCCESS:
                return parts, True
            if res == BrotliNative.RESULT_NEEDS_MORE_INPUT:
                return parts, False
            if res == BrotliNative.RESULT_NEEDS_MORE_OUTPUT:
                continue
            raise RuntimeError(f"BrotliDecoderDecompressStream error: {res}")

    def close(self):
        if self._st:
            self._lib.BrotliDecoderDestroyInstance(self._st)
            self._st = None


class _ZstdInBuf(ctypes.Structure):
    _fields_ = [("src", ctypes.c_void_p), ("size", ctypes.c_size_t), ("pos", ctypes.c_size_t)]


class _ZstdOutBuf(ctypes.Structure):
    _fields_ = [("dst", ctypes.c_void_p), ("size", ctypes.c_size_t), ("pos", ctypes.c_size_t)]


class ZstdNative:
    def __init__(self):
        lib_dir = _pkg_lib_dir("libzstd")
        self.lib = _load_shlib(lib_dir, "zstd")

        self.lib.ZSTD_compressBound.argtypes = [ctypes.c_size_t]
        self.lib.ZSTD_compressBound.restype = ctypes.c_size_t
        self.lib.ZSTD_compress.argtypes = [
            ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_int
        ]
        self.lib.ZSTD_compress.restype = ctypes.c_size_t
        self.lib.ZSTD_isError.argtypes = [ctypes.c_size_t]
        self.lib.ZSTD_isError.restype = ctypes.c_uint

        self.lib.ZSTD_createDCtx.restype = ctypes.c_void_p
        self.lib.ZSTD_freeDCtx.argtypes = [ctypes.c_void_p]
        self.lib.ZSTD_DCtx_reset.argtypes = [ctypes.c_void_p, ctypes.c_int]
        self.lib.ZSTD_DCtx_reset.restype = ctypes.c_size_t
        self.lib.ZSTD_decompressStream.argtypes = [
            ctypes.c_void_p, ctypes.POINTER(_ZstdOutBuf), ctypes.POINTER(_ZstdInBuf)
        ]
        self.lib.ZSTD_decompressStream.restype = ctypes.c_size_t

    def compress(self, data: bytes, level: int = 9) -> bytes:
        bound = self.lib.ZSTD_compressBound(len(data))
        out = ctypes.create_string_buffer(bound)
        sz = self.lib.ZSTD_compress(out, bound, data, len(data), level)
        if self.lib.ZSTD_isError(sz):
            raise RuntimeError("ZSTD_compress failed")
        return out.raw[:sz]

    def new_stream_decoder(self):
        return _ZstdStream(self.lib)


class _ZstdStream:
    def __init__(self, lib):
        self._lib = lib
        self._dctx = lib.ZSTD_createDCtx()
        self._out_buf = ctypes.create_string_buffer(131072)
        self._out_addr = ctypes.addressof(self._out_buf)

    def reset(self):
        self._lib.ZSTD_DCtx_reset(self._dctx, 1)  # ZSTD_reset_session_only

    def feed_chunk(self, chunk: bytes) -> tuple[list[bytes], bool]:
        parts = []
        in_buf = ctypes.create_string_buffer(chunk, len(chunk))
        zin = _ZstdInBuf(ctypes.addressof(in_buf), len(chunk), 0)
        done = False
        while zin.pos < zin.size or (len(chunk) == 0):
            zout = _ZstdOutBuf(self._out_addr, len(self._out_buf), 0)
            ret = self._lib.ZSTD_decompressStream(self._dctx, ctypes.byref(zout), ctypes.byref(zin))
            if self._lib.ZSTD_isError(ret):
                raise RuntimeError("ZSTD_decompressStream error")
            if zout.pos:
                parts.append(self._out_buf.raw[:zout.pos])
            if ret == 0:
                done = True
                break
            if zout.pos == 0 and zin.pos == zin.size:
                break
        return parts, done

    def close(self):
        if self._dctx:
            self._lib.ZSTD_freeDCtx(self._dctx)
            self._dctx = None


class GzipNative:
    def compress(self, data: bytes, level: int = 6) -> bytes:
        return gzip.compress(data, compresslevel=level)

    def new_stream_decoder(self):
        return _GzipStream()


class _GzipStream:
    def __init__(self):
        self._d = zlib.decompressobj(16 + zlib.MAX_WBITS)

    def feed_chunk(self, chunk: bytes) -> tuple[list[bytes], bool]:
        out = self._d.decompress(chunk)
        parts = [out] if out else []
        if self._d.eof:
            tail = self._d.flush()
            if tail:
                parts.append(tail)
            return parts, True
        return parts, False

    def close(self):
        pass
