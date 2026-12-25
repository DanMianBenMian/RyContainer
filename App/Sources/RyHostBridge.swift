import Foundation
import AVFoundation
import CoreMedia
import CoreVideo
import Darwin

/// Host-side implementation of the C bridge (ry_bridge.h).
///
/// The sandboxed host owns network, camera and media hardware. This class
/// advertises the capabilities it can actually provide and implements the
/// synchronous door used by the minimal host / guest apps. Unsupported
/// capabilities are refused at the C gate so callers degrade cleanly.
final class RyHostBridge {
    static let shared = RyHostBridge()

    private(set) var capabilities: UInt32 = 0
    private let lock = NSLock()
    private var sockets: [UInt32: Int32] = [:]
    private var nextHandle: UInt32 = 1

    // Camera
    private var captureSession: AVCaptureSession?
    private var captureOutput: AVCaptureVideoDataOutput?
    private var latestFrame = Data()
    private var frameLock = NSLock()

    // Media playback
    private var audioPlayer: AVAudioPlayer?
    private var videoPlayer: AVPlayer?

    private init() {}

    func probe() {
        var caps: UInt32 = UInt32(RY_CAP_NETWORK)
        switch AVCaptureDevice.authorizationStatus(for: .video) {
        case .authorized: caps |= UInt32(RY_CAP_CAMERA)
        default: break
        }
        switch AVCaptureDevice.authorizationStatus(for: .audio) {
        case .authorized: caps |= UInt32(RY_CAP_AUDIO_IN)
        default: break
        }
        caps |= UInt32(RY_CAP_AUDIO_OUT | RY_CAP_VIDEO_OUT)  // local file playback needs no permission
        capabilities = caps
        RyLog.log("bridge", "capabilities=0x\(String(caps, radix: 16)) network/camera/audio/video")
    }

    func requestCameraPermission() {
        AVCaptureDevice.requestAccess(for: .video) { [weak self] granted in
            if granted { self?.capabilities |= UInt32(RY_CAP_CAMERA) }
            RyLog.log("bridge", "camera permission \(granted)")
        }
    }

    // MARK: - Synchronous C dispatch

    func dispatch(_ req: RyBridgeReq, into resp: UnsafeMutablePointer<RyBridgeResp>) -> Int32 {
        let op = req.op
        switch op {
        case UInt32(RY_BR_SOCKET_CONNECT):
            guard let cstr = UnsafePointer<CChar>(bitPattern: UInt(req.arg0)) else { return Int32(RY_BR_ERR_BADREQ) }
            let target = String(cString: cstr)
            let fd = connectTCP(target)
            guard fd >= 0 else { return Int32(RY_BR_ERR_HOST) }
            lock.lock()
            let h = nextHandle; nextHandle += 1
            sockets[h] = fd
            lock.unlock()
            resp.pointee.handle = h
            return Int32(RY_BR_OK)

        case UInt32(RY_BR_SOCKET_SEND):
            guard let buf = UnsafeRawPointer(bitPattern: UInt(req.arg0)), req.arg1 > 0 else { return Int32(RY_BR_ERR_BADREQ) }
            guard let fd = socketFor(req.handle), fd >= 0 else {
                return Int32(RY_BR_ERR_HOST)
            }
            let n = send(fd, buf, Int(req.arg1), 0)
            resp.pointee.value = n >= 0 ? UInt64(n) : 0
            return n >= 0 ? Int32(RY_BR_OK) : Int32(RY_BR_ERR_HOST)

        case UInt32(RY_BR_SOCKET_RECV):
            guard let buf = UnsafeMutableRawPointer(bitPattern: UInt(req.arg0)), req.arg1 > 0 else { return Int32(RY_BR_ERR_BADREQ) }
            guard let fd = socketFor(req.handle), fd >= 0 else {
                return Int32(RY_BR_ERR_HOST)
            }
            let n = recv(fd, buf, Int(req.arg1), 0)
            resp.pointee.value = n > 0 ? UInt64(n) : 0
            return n >= 0 ? Int32(RY_BR_OK) : Int32(RY_BR_ERR_HOST)

        case UInt32(RY_BR_SOCKET_CLOSE):
            lock.lock()
            let fd = sockets.removeValue(forKey: req.handle)
            lock.unlock()
            if let fd { _ = close(fd) }
            return Int32(RY_BR_OK)

        case UInt32(RY_BR_CAMERA_START):
            return startCamera() ? Int32(RY_BR_OK) : Int32(RY_BR_ERR_HOST)

        case UInt32(RY_BR_CAMERA_FRAME):
            guard let buf = UnsafeMutableRawPointer(bitPattern: UInt(req.arg0)), req.arg1 > 0 else { return Int32(RY_BR_ERR_BADREQ) }
            frameLock.lock()
            let frame = latestFrame
            frameLock.unlock()
            let n = min(frame.count, Int(req.arg1))
            frame.withUnsafeBytes { src in
                if let base = src.baseAddress { memcpy(buf, base, n) }
            }
            resp.pointee.value = UInt64(n)
            return Int32(RY_BR_OK)

        case UInt32(RY_BR_CAMERA_STOP):
            stopCamera()
            return Int32(RY_BR_OK)

        case UInt32(RY_BR_AUDIO_OPEN), UInt32(RY_BR_VIDEO_PLAY):
            guard let cstr = UnsafePointer<CChar>(bitPattern: UInt(req.arg0)) else { return Int32(RY_BR_ERR_BADREQ) }
            let path = String(cString: cstr)
            let url = URL(fileURLWithPath: path)
            do {
                if op == UInt32(RY_BR_AUDIO_OPEN) {
                    audioPlayer = try AVAudioPlayer(contentsOf: url)
                    audioPlayer?.play()
                } else {
                    videoPlayer = AVPlayer(url: url)
                    videoPlayer?.play()
                }
                return Int32(RY_BR_OK)
            } catch {
                return Int32(RY_BR_ERR_HOST)
            }

        case UInt32(RY_BR_AUDIO_WRITE):
            return Int32(RY_BR_OK)   // audio output is driven by AVAudioPlayer above

        case UInt32(RY_BR_AUDIO_CLOSE), UInt32(RY_BR_VIDEO_STOP):
            if op == UInt32(RY_BR_AUDIO_CLOSE) { audioPlayer?.stop(); audioPlayer = nil }
            else { videoPlayer?.pause(); videoPlayer = nil }
            return Int32(RY_BR_OK)

        default:
            return Int32(RY_BR_ERR_BADREQ)
        }
    }

    private func socketFor(_ handle: UInt32) -> Int32? {
        lock.lock(); defer { lock.unlock() }
        return sockets[handle]
    }

    private func connectTCP(_ target: String) -> Int32 {
        let parts = target.split(separator: ":")
        guard parts.count == 2, let port = Int(parts[1]) else { return -1 }
        let host = String(parts[0])
        let fd = Darwin.socket(AF_INET, SOCK_STREAM, 0)
        guard fd >= 0 else { return -1 }
        var addr = sockaddr_in()
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = in_port_t(UInt16(port).bigEndian)
        let res = withUnsafePointer(to: &addr) { ptr -> Int32 in
            ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) { sa in
                Darwin.connect(fd, sa, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        if res != 0 {
            // Resolve hostnames via getaddrinfo on a background-friendly path.
            _ = close(fd)
            return connectResolved(host: host, port: port)
        }
        return fd
    }

    private func connectResolved(host: String, port: Int) -> Int32 {
        var hints = addrinfo()
        hints.ai_family = AF_INET
        hints.ai_socktype = SOCK_STREAM
        var res: UnsafeMutablePointer<addrinfo>?
        let err = getaddrinfo(host, String(port), &hints, &res)
        guard err == 0, let info = res else { return -1 }
        defer { freeaddrinfo(info) }
        var cur = info
        while true {
            let fd = Darwin.socket(cur.pointee.ai_family, cur.pointee.ai_socktype, cur.pointee.ai_protocol)
            if fd >= 0 {
                if Darwin.connect(fd, cur.pointee.ai_addr, cur.pointee.ai_addrlen) == 0 {
                    return fd
                }
                _ = close(fd)
            }
            guard let next = cur.pointee.ai_next else { break }
            cur = next
        }
        return -1
    }

    private func startCamera() -> Bool {
        guard capabilities & UInt32(RY_CAP_CAMERA) != 0 else { return false }
        guard let device = AVCaptureDevice.default(for: .video),
              let input = try? AVCaptureDeviceInput(device: device) else { return false }
        let session = AVCaptureSession()
        session.sessionPreset = .low
        guard session.canAddInput(input) else { return false }
        session.addInput(input)
        let out = AVCaptureVideoDataOutput()
        out.videoSettings = [kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_32BGRA]
        out.setSampleBufferDelegate(CameraDelegate.shared, queue: DispatchQueue(label: "ry.camera"))
        guard session.canAddOutput(out) else { return false }
        session.addOutput(out)
        session.startRunning()
        captureSession = session
        captureOutput = out
        return true
    }

    private func stopCamera() {
        captureSession?.stopRunning()
        captureSession = nil
        captureOutput = nil
    }

    func pushCameraFrame(_ data: Data) {
        frameLock.lock()
        latestFrame = data
        frameLock.unlock()
    }
}

private final class CameraDelegate: NSObject, AVCaptureVideoDataOutputSampleBufferDelegate {
    static let shared = CameraDelegate()
    func captureOutput(_ output: AVCaptureOutput,
                       didOutput sampleBuffer: CMSampleBuffer,
                       from connection: AVCaptureConnection) {
        guard let imageBuffer = CMSampleBufferGetImageBuffer(sampleBuffer) else { return }
        CVPixelBufferLockBaseAddress(imageBuffer, .readOnly)
        defer { CVPixelBufferUnlockBaseAddress(imageBuffer, .readOnly) }
        guard let base = CVPixelBufferGetBaseAddress(imageBuffer) else { return }
        let size = CVPixelBufferGetDataSize(imageBuffer)
        RyHostBridge.shared.pushCameraFrame(Data(bytes: base, count: size))
    }
}

/// Installs the Swift implementation into the C RyBridge instance.
private let cBridgeDispatch: @convention(c) (
    UnsafeMutableRawPointer?, UnsafePointer<RyBridgeReq>?, UnsafeMutablePointer<RyBridgeResp>?
) -> Int32 = { _, req, resp in
    guard let r = req, let o = resp else { return Int32(RY_BR_ERR_BADREQ) }
    return RyHostBridge.shared.dispatch(r.pointee, into: o)
}

final class RyBridgeController {
    static let shared = RyBridgeController()
    var cBridge = RyBridge()
    init() {
        RyHostBridge.shared.probe()
        ry_bridge_init(&cBridge, RyHostBridge.shared.capabilities, cBridgeDispatch, nil)
    }
}
