import AppKit
import CryptoKit
import Darwin
import Foundation
import WebKit

// MARK: - Minimal POSIX HTTP/1.1 Keep-Alive TCP Client (Zero Foundation overhead)

final class RawHTTPClient {
    private var fd: Int32 = -1
    private var buf = [UInt8]()
    private var bufPos: Int = 0

    func connect(host: String, port: UInt16) throws {
        fd = Darwin.socket(AF_INET, SOCK_STREAM, 0)
        guard fd >= 0 else { throw NSError(domain: "VeloBrowser", code: 1, userInfo: [NSLocalizedDescriptionKey: "socket() failed"]) }
        var one: Int32 = 1
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, socklen_t(MemoryLayout<Int32>.size))

        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = port.bigEndian
        inet_pton(AF_INET, host, &addr.sin_addr)

        let rc = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.connect(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        guard rc == 0 else {
            Darwin.close(fd); fd = -1
            throw NSError(domain: "VeloBrowser", code: 2, userInfo: [NSLocalizedDescriptionKey: "connect() failed"])
        }
    }

    func close() {
        if fd >= 0 { Darwin.close(fd); fd = -1 }
    }

    deinit { close() }

    private func sendAll(_ str: String) throws {
        let bytes = Array(str.utf8)
        var sent = 0
        while sent < bytes.count {
            let n = bytes.withUnsafeBytes { ptr -> Int in
                Darwin.send(fd, ptr.baseAddress!.advanced(by: sent), bytes.count - sent, 0)
            }
            if n <= 0 { throw NSError(domain: "VeloBrowser", code: 3, userInfo: [NSLocalizedDescriptionKey: "send() failed"]) }
            sent += n
        }
    }

    private func fillBuffer() throws -> Bool {
        if bufPos > 0 {
            if bufPos >= buf.count {
                buf.removeAll(keepingCapacity: true)
            } else {
                buf.removeFirst(bufPos)
            }
            bufPos = 0
        }
        var tmp = [UInt8](repeating: 0, count: 65536)
        let n = Darwin.recv(fd, &tmp, tmp.count, 0)
        if n <= 0 { return false }
        buf.append(contentsOf: tmp[0..<n])
        return true
    }

    func request(host: String, path: String, acceptEncoding: String) throws -> (headers: [String: String], contentLength: Int) {
        let req = "GET \(path) HTTP/1.1\r\nHost: \(host)\r\nAccept-Encoding: \(acceptEncoding)\r\nConnection: keep-alive\r\n\r\n"
        try sendAll(req)

        // Read until \r\n\r\n
        var headerEnd: Int? = nil
        while headerEnd == nil {
            if buf.count - bufPos >= 4 {
                for i in bufPos...(buf.count - 4) {
                    if buf[i] == 13 && buf[i+1] == 10 && buf[i+2] == 13 && buf[i+3] == 10 {
                        headerEnd = i
                        break
                    }
                }
            }
            if headerEnd == nil {
                if !(try fillBuffer()) {
                    throw NSError(domain: "VeloBrowser", code: 4, userInfo: [NSLocalizedDescriptionKey: "EOF reading HTTP headers"])
                }
            }
        }

        let hdrData = Data(buf[bufPos..<headerEnd!])
        bufPos = headerEnd! + 4
        let hdrStr = String(decoding: hdrData, as: UTF8.self)
        var headers = [String: String]()
        for line in hdrStr.split(separator: "\r\n").dropFirst() {
            if let colon = line.firstIndex(of: ":") {
                let k = line[..<colon].trimmingCharacters(in: .whitespaces).lowercased()
                let v = line[line.index(after: colon)...].trimmingCharacters(in: .whitespaces)
                headers[k] = v
            }
        }
        let cl = Int(headers["content-length"] ?? "0") ?? 0
        return (headers, cl)
    }

    func readBodyChunks(contentLength: Int, handler: (UnsafePointer<UInt8>, Int) throws -> Void) throws {
        var remaining = contentLength
        var scratch = [UInt8](repeating: 0, count: 65536)
        while remaining > 0 {
            let avail = buf.count - bufPos
            if avail > 0 {
                let take = min(avail, remaining)
                try buf.withUnsafeBufferPointer { ptr in
                    try handler(ptr.baseAddress!.advanced(by: bufPos), take)
                }
                bufPos += take
                remaining -= take
                if bufPos == buf.count {
                    buf.removeAll(keepingCapacity: true)
                    bufPos = 0
                }
            } else {
                let want = min(scratch.count, remaining)
                let n = Darwin.recv(fd, &scratch, want, 0)
                if n <= 0 {
                    throw NSError(domain: "VeloBrowser", code: 5, userInfo: [NSLocalizedDescriptionKey: "Unexpected EOF in body"])
                }
                try scratch.withUnsafeBufferPointer { ptr in
                    try handler(ptr.baseAddress!, n)
                }
                remaining -= n
            }
        }
    }
}

// MARK: - Native WKURLSchemeHandler for `velo-http://` (True In-Browser Content-Encoding: velo)

final class VeloSchemeHandler: NSObject, WKURLSchemeHandler {
    func webView(_ webView: WKWebView, start urlSchemeTask: WKURLSchemeTask) {
        guard let reqURL = urlSchemeTask.request.url,
              let host = reqURL.host else {
            urlSchemeTask.didFailWithError(NSError(domain: "VeloBrowser", code: 10))
            return
        }
        let port = UInt16(reqURL.port ?? 8080)
        let path = reqURL.path.isEmpty ? "/" : reqURL.path + (reqURL.query.map { "?\($0)" } ?? "")

        DispatchQueue.global(qos: .userInitiated).async {
            let client = RawHTTPClient()
            do {
                try client.connect(host: host, port: port)
                let (headers, cl) = try client.request(host: "\(host):\(port)", path: path, acceptEncoding: "velo, br")
                let ce = headers["content-encoding"] ?? ""
                let mime = headers["content-type"]?.split(separator: ";").first.map(String.init) ?? "application/octet-stream"

                var decoded = Data()
                if ce == "velo" {
                    let dec = velo_stream_create()!
                    defer { velo_stream_destroy(dec) }
                    var outBuf = [UInt8](repeating: 0, count: 131072)
                    try client.readBodyChunks(contentLength: cl) { ptr, len in
                        var consumed: Int = 0
                        var written: Int = 0
                        var st = velo_stream_feed(dec, ptr, len, &consumed, &outBuf, outBuf.count, &written)
                        if written > 0 { decoded.append(outBuf, count: written) }
                        while st == VELO_STREAM_OK {
                            written = 0
                            st = velo_stream_feed(dec, nil, 0, &consumed, &outBuf, outBuf.count, &written)
                            if written > 0 { decoded.append(outBuf, count: written) }
                        }
                    }
                } else {
                    try client.readBodyChunks(contentLength: cl) { ptr, len in
                        decoded.append(ptr, count: len)
                    }
                }
                client.close()

                let resp = HTTPURLResponse(
                    url: reqURL,
                    statusCode: 200,
                    httpVersion: "HTTP/1.1",
                    headerFields: ["Content-Type": mime, "Content-Length": "\(decoded.count)", "X-Decoded-By": "VeloBrowser-Native"]
                )!
                urlSchemeTask.didReceive(resp)
                urlSchemeTask.didReceive(decoded)
                urlSchemeTask.didFinish()
            } catch {
                urlSchemeTask.didFailWithError(error)
            }
        }
    }

    func webView(_ webView: WKWebView, stop urlSchemeTask: WKURLSchemeTask) {}
}

// MARK: - Native In-Browser Race Runner (Swift + libvelo.dylib + libbrotlidec.dylib)

final class NativeRaceRunner: NSObject, WKScriptMessageHandler {
    weak var webView: WKWebView?
    let host: String
    let port: UInt16

    init(host: String, port: UInt16) {
        self.host = host
        self.port = port
    }

    private func emit(_ payload: [String: Any]) {
        guard let data = try? JSONSerialization.data(withJSONObject: payload),
              let json = String(data: data, encoding: .utf8) else { return }
        DispatchQueue.main.async { [weak self] in
            self?.webView?.evaluateJavaScript("window.__veloEvent && window.__veloEvent(\(json));", completionHandler: nil)
        }
    }

    func userContentController(_ userContentController: WKUserContentController, didReceive message: WKScriptMessage) {
        guard let dict = message.body as? [String: Any] else { return }
        let rounds = max(1, min(40, (dict["rounds"] as? Int) ?? 20))
        let veloMode = (dict["velo_mode"] as? String) ?? "velo"
        let brMode = (dict["br_mode"] as? String) ?? "br"
        let bwMbps = (dict["bw_mbps"] as? Double) ?? 0.0

        let startGate = DispatchSemaphore(value: 0)
        let readyCount = DispatchGroup()
        let finishGroup = DispatchGroup()

        readyCount.enter(); readyCount.enter()
        finishGroup.enter(); finishGroup.enter()

        DispatchQueue.global(qos: .userInteractive).async {
            self.runSide(side: "brotli", enc: brMode, rounds: rounds, bwMbps: bwMbps, ready: readyCount, gate: startGate)
            finishGroup.leave()
        }
        DispatchQueue.global(qos: .userInteractive).async {
            self.runSide(side: "velo", enc: veloMode, rounds: rounds, bwMbps: bwMbps, ready: readyCount, gate: startGate)
            finishGroup.leave()
        }
        DispatchQueue.global(qos: .userInteractive).async {
            readyCount.wait()
            startGate.signal()
            startGate.signal()
            finishGroup.wait()
            self.emit(["type": "complete"])
        }
    }

    private func runSide(side: String, enc: String, rounds: Int, bwMbps: Double,
                         ready: DispatchGroup, gate: DispatchSemaphore) {
        let client = RawHTTPClient()
        do {
            try client.connect(host: host, port: port)
        } catch {
            ready.leave()
            emit(["type": "error", "side": side, "message": error.localizedDescription])
            return
        }
        defer { client.close() }

        ready.leave()
        gate.wait()

        let path = bwMbps > 0 ? String(format: "/bundle?bw_mbps=%.2f", bwMbps) : "/bundle"
        let tStart = CFAbsoluteTimeGetCurrent()
        var lastEmit = tStart
        var wireTotal = 0
        var decodedTotal = 0
        var totalExpected = 0
        var decodeSecTotal = 0.0
        var first4kUs: Double = 0.0
        var gotFirst4k = false
        var verifiedRounds = 0

        let isVelo = enc.hasPrefix("velo")
        let useMT = (enc == "velo-mt")
        var outBuf = [UInt8](repeating: 0, count: 131072)

        do {
            for _ in 0..<rounds {
                let (headers, cl) = try client.request(host: "\(host):\(port)", path: path, acceptEncoding: enc)
                let rawPerRound = Int(headers["x-uncompressed-length"] ?? "0") ?? 0
                let expectedSha = headers["x-content-sha256"] ?? ""
                if totalExpected == 0 { totalExpected = rawPerRound * rounds }

                var hasher = SHA256()

                if isVelo && useMT {
                    var comp = [UInt8]()
                    comp.reserveCapacity(cl)
                    try client.readBodyChunks(contentLength: cl) { ptr, len in
                        comp.append(contentsOf: UnsafeBufferPointer(start: ptr, count: len))
                        wireTotal += len
                        let now = CFAbsoluteTimeGetCurrent()
                        if now - lastEmit >= 0.016 {
                            self.emit([
                                "type": "progress", "side": side,
                                "decoded": decodedTotal, "total": totalExpected,
                                "wire": wireTotal,
                                "elapsed_ms": (now - tStart) * 1e3,
                                "decode_ms": decodeSecTotal * 1e3,
                                "first4k_us": first4kUs,
                            ])
                            lastEmit = now
                        }
                    }
                    var plain = [UInt8](repeating: 0, count: rawPerRound)
                    let td0 = CFAbsoluteTimeGetCurrent()
                    let got = comp.withUnsafeBufferPointer { cptr -> Int in
                        plain.withUnsafeMutableBufferPointer { pptr -> Int in
                            velo_decompress_mt(cptr.baseAddress, cptr.count, pptr.baseAddress, pptr.count, 4)
                        }
                    }
                    let dt = CFAbsoluteTimeGetCurrent() - td0
                    decodeSecTotal += dt
                    decodedTotal += got
                    if !gotFirst4k {
                        var pfx = [UInt8](repeating: 0, count: 4096)
                        let pf0 = CFAbsoluteTimeGetCurrent()
                        _ = comp.withUnsafeBufferPointer { cptr in
                            velo_decompress_prefix(cptr.baseAddress, cptr.count, &pfx, 4096, 4096)
                        }
                        first4kUs = (CFAbsoluteTimeGetCurrent() - pf0) * 1e6
                        gotFirst4k = true
                    }
                    plain.withUnsafeBytes { hasher.update(bufferPointer: $0) }
                    let digest = hasher.finalize().map { String(format: "%02x", $0) }.joined()
                    if got == rawPerRound && digest == expectedSha { verifiedRounds += 1 }
                } else if isVelo {
                    let dec = velo_stream_create()!
                    defer { velo_stream_destroy(dec) }
                    var roundProd = 0
                    var roundDecSec = 0.0
                    try client.readBodyChunks(contentLength: cl) { ptr, len in
                        wireTotal += len
                        var consumed = 0
                        var written = 0
                        let td0 = CFAbsoluteTimeGetCurrent()
                        var st = velo_stream_feed(dec, ptr, len, &consumed, &outBuf, outBuf.count, &written)
                        var dt = CFAbsoluteTimeGetCurrent() - td0
                        decodeSecTotal += dt
                        roundDecSec += dt
                        if written > 0 {
                            roundProd += written
                            decodedTotal += written
                            outBuf.withUnsafeBytes { raw in
                                hasher.update(bufferPointer: UnsafeRawBufferPointer(start: raw.baseAddress, count: written))
                            }
                            if !gotFirst4k && roundProd >= 4096 {
                                first4kUs = roundDecSec * 1e6
                                gotFirst4k = true
                            }
                        }
                        while st == VELO_STREAM_OK {
                            written = 0
                            let td1 = CFAbsoluteTimeGetCurrent()
                            st = velo_stream_feed(dec, nil, 0, &consumed, &outBuf, outBuf.count, &written)
                            dt = CFAbsoluteTimeGetCurrent() - td1
                            decodeSecTotal += dt
                            roundDecSec += dt
                            if written > 0 {
                                roundProd += written
                                decodedTotal += written
                                outBuf.withUnsafeBytes { raw in
                                    hasher.update(bufferPointer: UnsafeRawBufferPointer(start: raw.baseAddress, count: written))
                                }
                                if !gotFirst4k && roundProd >= 4096 {
                                    first4kUs = roundDecSec * 1e6
                                    gotFirst4k = true
                                }
                            }
                        }
                        let now = CFAbsoluteTimeGetCurrent()
                        if now - lastEmit >= 0.016 {
                            self.emit([
                                "type": "progress", "side": side,
                                "decoded": decodedTotal, "total": totalExpected,
                                "wire": wireTotal,
                                "elapsed_ms": (now - tStart) * 1e3,
                                "decode_ms": decodeSecTotal * 1e3,
                                "first4k_us": first4kUs,
                            ])
                            lastEmit = now
                        }
                    }
                    let digest = hasher.finalize().map { String(format: "%02x", $0) }.joined()
                    if roundProd == rawPerRound && digest == expectedSha { verifiedRounds += 1 }
                } else {
                    // Native libbrotlidec streaming decoder
                    let bdec = BrotliDecoderCreateInstance(nil, nil, nil)!
                    defer { BrotliDecoderDestroyInstance(bdec) }
                    var roundProd = 0
                    var roundDecSec = 0.0
                    try client.readBodyChunks(contentLength: cl) { ptr, len in
                        wireTotal += len
                        var availIn = len
                        var nextIn: UnsafePointer<UInt8>? = ptr
                        while true {
                            var availOut = outBuf.count
                            let td0 = CFAbsoluteTimeGetCurrent()
                            let res: BrotliDecoderResult = outBuf.withUnsafeMutableBufferPointer { op in
                                var nextOut = op.baseAddress
                                return BrotliDecoderDecompressStream(bdec, &availIn, &nextIn, &availOut, &nextOut, nil)
                            }
                            let dt = CFAbsoluteTimeGetCurrent() - td0
                            decodeSecTotal += dt
                            roundDecSec += dt
                            let produced = outBuf.count - availOut
                            if produced > 0 {
                                roundProd += produced
                                decodedTotal += produced
                                outBuf.withUnsafeBytes { raw in
                                    hasher.update(bufferPointer: UnsafeRawBufferPointer(start: raw.baseAddress, count: produced))
                                }
                                if !gotFirst4k && roundProd >= 4096 {
                                    first4kUs = roundDecSec * 1e6
                                    gotFirst4k = true
                                }
                            }
                            if res == BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT { continue }
                            break
                        }
                        let now = CFAbsoluteTimeGetCurrent()
                        if now - lastEmit >= 0.016 {
                            self.emit([
                                "type": "progress", "side": side,
                                "decoded": decodedTotal, "total": totalExpected,
                                "wire": wireTotal,
                                "elapsed_ms": (now - tStart) * 1e3,
                                "decode_ms": decodeSecTotal * 1e3,
                                "first4k_us": first4kUs,
                            ])
                            lastEmit = now
                        }
                    }
                    let digest = hasher.finalize().map { String(format: "%02x", $0) }.joined()
                    if roundProd == rawPerRound && digest == expectedSha { verifiedRounds += 1 }
                }

                let now = CFAbsoluteTimeGetCurrent()
                if now - lastEmit >= 0.012 {
                    emit([
                        "type": "progress", "side": side,
                        "decoded": decodedTotal, "total": totalExpected,
                        "wire": wireTotal,
                        "elapsed_ms": (now - tStart) * 1e3,
                        "decode_ms": decodeSecTotal * 1e3,
                        "first4k_us": first4kUs,
                    ])
                    lastEmit = now
                }
            }

            let elapsedSec = CFAbsoluteTimeGetCurrent() - tStart
            let mib = Double(decodedTotal) / 1048576.0
            emit([
                "type": "done",
                "side": side,
                "encoding": enc,
                "decoded": decodedTotal,
                "total": totalExpected,
                "wire": wireTotal,
                "ratio_pct": decodedTotal > 0 ? (100.0 * Double(wireTotal) / Double(decodedTotal)) : 0.0,
                "elapsed_ms": elapsedSec * 1e3,
                "decode_ms": decodeSecTotal * 1e3,
                "effective_mib_s": elapsedSec > 0 ? (mib / elapsedSec) : 0.0,
                "decode_mib_s": decodeSecTotal > 0 ? (mib / decodeSecTotal) : 0.0,
                "first4k_us": first4kUs,
                "sha256_ok": (verifiedRounds == rounds),
                "rounds": rounds,
            ])
        } catch {
            emit(["type": "error", "side": side, "message": error.localizedDescription])
        }
    }
}

// MARK: - Minimal macOS Desktop Browser Window

final class BrowserAppDelegate: NSObject, NSApplicationDelegate, NSTextFieldDelegate {
    let initialURL: URL
    var window: NSWindow!
    var webView: WKWebView!
    var urlField: NSTextField!
    var runner: NativeRaceRunner!

    init(url: URL) {
        self.initialURL = url
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        let host = initialURL.host ?? "127.0.0.1"
        let port = UInt16(initialURL.port ?? 8080)

        let config = WKWebViewConfiguration()
        config.setURLSchemeHandler(VeloSchemeHandler(), forURLScheme: "velo-http")
        runner = NativeRaceRunner(host: host, port: port)
        config.userContentController.add(runner, name: "veloRace")

        let rect = NSRect(x: 0, y: 0, width: 1200, height: 860)
        window = NSWindow(
            contentRect: rect,
            styleMask: [.titled, .closable, .miniaturizable, .resizable],
            backing: .buffered,
            defer: false
        )
        window.title = "VeloBrowser (WebKit + Native libvelo v\(String(cString: velo_version_string())))"
        window.center()

        let root = NSView(frame: rect)
        root.autoresizingMask = [.width, .height]

        // Top toolbar
        let barHeight: CGFloat = 42
        let toolbar = NSView(frame: NSRect(x: 0, y: rect.height - barHeight, width: rect.width, height: barHeight))
        toolbar.autoresizingMask = [.width, .minYMargin]
        toolbar.wantsLayer = true
        toolbar.layer?.backgroundColor = NSColor(red: 0.06, green: 0.09, blue: 0.15, alpha: 1.0).cgColor

        let badge = NSTextField(labelWithString: "VELO ENGINE v\(String(cString: velo_version_string()))")
        badge.frame = NSRect(x: 14, y: 11, width: 145, height: 20)
        badge.font = NSFont.monospacedSystemFont(ofSize: 11, weight: .bold)
        badge.textColor = NSColor(red: 0.0, green: 0.90, blue: 0.66, alpha: 1.0)
        toolbar.addSubview(badge)

        urlField = NSTextField(string: initialURL.absoluteString)
        urlField.frame = NSRect(x: 164, y: 8, width: rect.width - 256, height: 26)
        urlField.autoresizingMask = [.width]
        urlField.font = NSFont.monospacedSystemFont(ofSize: 12, weight: .regular)
        urlField.delegate = self
        toolbar.addSubview(urlField)

        let reloadBtn = NSButton(title: "Reload", target: self, action: #selector(doReload))
        reloadBtn.frame = NSRect(x: rect.width - 82, y: 7, width: 70, height: 28)
        reloadBtn.autoresizingMask = [.minXMargin]
        reloadBtn.bezelStyle = .rounded
        toolbar.addSubview(reloadBtn)

        webView = WKWebView(frame: NSRect(x: 0, y: 0, width: rect.width, height: rect.height - barHeight), configuration: config)
        webView.autoresizingMask = [.width, .height]
        runner.webView = webView

        root.addSubview(toolbar)
        root.addSubview(webView)
        window.contentView = root
        window.makeKeyAndOrderFront(nil)
        NSApp.activate(ignoringOtherApps: true)

        webView.load(URLRequest(url: initialURL))
    }

    @objc func doReload() {
        webView.reload()
    }

    func control(_ control: NSControl, textView: NSTextView, doCommandBy commandSelector: Selector) -> Bool {
        if commandSelector == #selector(NSResponder.insertNewline(_:)) {
            if let u = URL(string: urlField.stringValue) {
                webView.load(URLRequest(url: u))
            }
            return true
        }
        return false
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }
}

// Entrypoint
let urlArg = CommandLine.arguments.dropFirst().first ?? "http://127.0.0.1:8080/demo"
let startURL = URL(string: urlArg) ?? URL(string: "http://127.0.0.1:8080/demo")!

let app = NSApplication.shared
app.setActivationPolicy(.regular)
let delegate = BrowserAppDelegate(url: startURL)
app.delegate = delegate
app.run()
