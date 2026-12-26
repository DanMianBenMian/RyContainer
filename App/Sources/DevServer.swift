import Foundation
import Network
import Darwin

/// Optional LAN developer console. Disabled by default; when the user flips
/// the switch in Setting, the iPad listens on TCP 8089 and exposes a small
/// native HTML dashboard plus a JSON API for kernel control, raw logs,
/// runtime engine parameters and an editable engine-source workspace.
@MainActor
final class DevServer: ObservableObject {
    static let shared = DevServer()

    private static let port: UInt16 = 8089
    private static let enabledKey = "ry.devserver.enabled"

    @Published private(set) var enabled = false
    @Published private(set) var addressText = "未启动"
    @Published private(set) var lastError = ""
    @Published private(set) var requestCount = 0

    private var listener: NWListener?
    private let fm = FileManager.default

    var engineDir: URL {
        RyLog.documentsURL.appendingPathComponent("DevServer/engine", isDirectory: true)
    }

    init() {
        enabled = UserDefaults.standard.bool(forKey: Self.enabledKey)
        try? fm.createDirectory(at: engineDir, withIntermediateDirectories: true)
        if enabled { start() }
    }

    func setEnabled(_ on: Bool) {
        UserDefaults.standard.set(on, forKey: Self.enabledKey)
        if on { start() } else { stop() }
    }

    func start() {
        guard listener == nil else { return }
        lastError = ""
        do {
            let params = NWParameters.tcp
            params.allowLocalEndpointReuse = true
            guard let endpoint = NWEndpoint.Port(rawValue: Self.port) else { return }
            let l = try NWListener(using: params, on: endpoint)
            l.stateUpdateHandler = { [weak self] state in
                Task { @MainActor in self?.handleState(state) }
            }
            l.newConnectionHandler = { [weak self] conn in
                conn.start(queue: .global(qos: .userInitiated))
                Task { @MainActor in self?.serve(conn) }
            }
            l.start(queue: .global(qos: .userInitiated))
            listener = l
            enabled = true
            addressText = "正在监听 :\(Self.port)…"
            RyLog.log("devserver", "LAN listener starting on port \(Self.port)")
        } catch {
            enabled = false
            lastError = "监听失败：\(error.localizedDescription)"
            addressText = lastError
            RyLog.log("devserver", lastError, level: .error)
        }
    }

    func stop() {
        listener?.cancel()
        listener = nil
        enabled = false
        addressText = "未启动"
        RyLog.log("devserver", "LAN listener stopped")
    }

    private func handleState(_ state: NWListener.State) {
        switch state {
        case .ready:
            let ip = Self.localIPv4() ?? "127.0.0.1"
            addressText = "http://\(ip):\(Self.port)"
            RyLog.log("devserver", "LAN ready at \(addressText)")
        case .failed(let err):
            lastError = "监听失败：\(err.localizedDescription)"
            addressText = lastError
            enabled = false
            listener = nil
            RyLog.log("devserver", lastError, level: .error)
        case .cancelled:
            break
        default:
            break
        }
    }

    private static func localIPv4() -> String? {
        var ifaddr: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&ifaddr) == 0, let first = ifaddr else { return nil }
        defer { freeifaddrs(first) }
        var ptr: UnsafeMutablePointer<ifaddrs>? = first
        var fallback: String?
        while let cur = ptr {
            let flags = Int32(cur.pointee.ifa_flags)
            if (flags & IFF_UP) != 0, let addr = cur.pointee.ifa_addr,
               addr.pointee.sa_family == AF_INET {
                let name = String(cString: cur.pointee.ifa_name)
                let ip: String = addr.withMemoryRebound(to: sockaddr_in.self, capacity: 1) { s in
                    var sinAddr = s.pointee.sin_addr
                    var host = [CChar](repeating: 0, count: Int(INET_ADDRSTRLEN))
                    inet_ntop(AF_INET, &sinAddr, &host, socklen_t(host.count))
                    return String(cString: host)
                }
                if name == "en0" { fallback = ip }
                else if fallback == nil { fallback = ip }
            }
            ptr = cur.pointee.ifa_next
        }
        return fallback
    }

    // MARK: - HTTP

    private func serve(_ conn: NWConnection) {
        var buffer = Data()
        func pump() {
            conn.receive(minimumIncompleteLength: 1, maximumLength: 65536) { [weak self] data, _, isComplete, error in
                Task { @MainActor in
                    guard let self else { conn.cancel(); return }
                    if let data { buffer.append(data) }
                    if let headerEnd = buffer.range(of: Data("\r\n\r\n".utf8)) {
                        let head = String(decoding: buffer[..<headerEnd.lowerBound], as: UTF8.self)
                        let bodyStart = headerEnd.upperBound
                        var contentLength = 0
                        for line in head.split(separator: "\r\n") {
                            if line.lowercased().hasPrefix("content-length:") {
                                contentLength = Int(line.split(separator: ":", maxSplits: 1).last?
                                    .trimmingCharacters(in: .whitespaces) ?? "") ?? 0
                            }
                        }
                        if buffer.count >= bodyStart + contentLength {
                            let body = Data(buffer[bodyStart..<(bodyStart + contentLength)])
                            let response = self.route(head: head, body: body)
                            let payload = self.httpResponse(response)
                            conn.send(content: payload, completion: .contentProcessed { _ in conn.cancel() })
                            return
                        }
                    }
                    if isComplete || error != nil {
                        if !buffer.isEmpty {
                            let response = self.route(head: String(decoding: buffer, as: UTF8.self), body: Data())
                            conn.send(content: self.httpResponse(response), completion: .contentProcessed { _ in conn.cancel() })
                        } else {
                            conn.cancel()
                        }
                        return
                    }
                    pump()
                }
            }
        }
        pump()
    }

    private struct Reply {
        let code: Int
        let contentType: String
        let body: Data
        static func json(_ obj: Any, code: Int = 200) -> Reply {
            let data = (try? JSONSerialization.data(withJSONObject: obj, options: [.prettyPrinted])) ?? Data("{}".utf8)
            return Reply(code: code, contentType: "application/json; charset=utf-8", body: data)
        }
        static func text(_ s: String, code: Int = 200) -> Reply {
            Reply(code: code, contentType: "text/plain; charset=utf-8", body: Data(s.utf8))
        }
        static func error(_ s: String, code: Int = 400) -> Reply {
            json(["error": s], code: code)
        }
    }

    private func httpResponse(_ r: Reply) -> Data {
        let phrase = r.code == 200 ? "OK" : (r.code == 404 ? "Not Found" : "Bad Request")
        let header = "HTTP/1.1 \(r.code) \(phrase)\r\n" +
                     "Content-Type: \(r.contentType)\r\n" +
                     "Content-Length: \(r.body.count)\r\n" +
                     "Cache-Control: no-store\r\n" +
                     "Connection: close\r\n\r\n"
        return Data(header.utf8) + r.body
    }

    private func route(head: String, body: Data) -> Reply {
        requestCount += 1
        let lines = head.split(separator: "\r\n")
        let first = lines.first.map(String.init) ?? ""
        let parts = first.split(separator: " ")
        let method = parts.count > 0 ? String(parts[0]) : "GET"
        let rawPath = parts.count > 1 ? String(parts[1]) : "/"
        let url = URLComponents(string: rawPath)
        let path = url?.path ?? "/"
        var query: [String: String] = [:]
        for item in url?.queryItems ?? [] {
            if let value = item.value { query[item.name] = value }
        }
        let jsonBody = (try? JSONSerialization.jsonObject(with: body)) as? [String: Any] ?? [:]

        RyLog.log("devserver", "\(method) \(rawPath)")

        switch (method, path) {
        case ("GET", "/"):
            return Reply(code: 200, contentType: "text/html; charset=utf-8",
                         body: Data(Self.dashboardHTML.utf8))
        case ("GET", "/api/status"):
            let e = RyContainerEngine.shared
            var live = RyEngineLive()
            ry_engine_live(&live)
            let apps = GuestData.shared.apps.map { app in
                ["id": app.id, "name": app.name, "size": app.size,
                 "hasIcon": (GuestData.shared.iconURL(for: app) != nil)] as [String: Any]
            }
            return .json([
                "running": e.running,
                "stageText": e.stageText,
                "lastStatus": e.lastStatus,
                "lastRC": e.lastRC,
                "lastAppDiag": e.lastAppDiag,
                "insns": live.insns,
                "pc": String(format: "0x%llx", live.pc),
                "liveStage": live.stage,
                "mips": e.mips,
                "desktopActive": e.desktopActive,
                "kernelReady": KernelAssetManager.shared.ready,
                "bootGate": ry_engine_get_boot_gate(),
                "bootReady": ry_engine_boot_ready(),
                "requests": requestCount,
                "apps": apps
            ])
        case ("GET", "/api/logs"):
            let n = Int(query["n"] ?? "") ?? 400
            let entries = RyLog.recent(max(1, min(n, 4000)))
            let text = entries.map { "[\($0.time)] \($0.level.uppercased()) \($0.tag): \($0.message)" }
                .joined(separator: "\n") + "\n"
            return .text(text)
        case ("POST", "/api/kernel/start"):
            let e = RyContainerEngine.shared
            if e.running { return .error("内核已在运行", code: 409) }
            if !KernelAssetManager.shared.check() { return .error("bootkc 未就绪") }
            e.start()
            return .json(["ok": true, "action": "kernel.start"])
        case ("POST", "/api/kernel/stop"):
            RyContainerEngine.shared.stop()
            return .json(["ok": true, "action": "kernel.stop"])
        case ("POST", "/api/app/launch"):
            guard let id = jsonBody["id"] as? String,
                  let app = GuestData.shared.apps.first(where: { $0.id == id }) else {
                return .error("未找到 app id")
            }
            let e = RyContainerEngine.shared
            if e.running { return .error("引擎忙，请先停止当前任务", code: 409) }
            e.startApp(app)
            return .json(["ok": true, "action": "app.launch", "id": id])
        case ("POST", "/api/config"):
            if let gate = jsonBody["bootGate"] as? NSNumber {
                let v = gate.uint64Value
                ry_engine_set_boot_gate(v)
                RyLog.log("devserver", "boot gate set to \(v)")
            }
            return .json(["ok": true, "bootGate": ry_engine_get_boot_gate()])
        case ("GET", "/api/files"):
            guard let entries = try? fm.contentsOfDirectory(at: engineDir,
                    includingPropertiesForKeys: [.isDirectoryKey, .fileSizeKey]) else {
                return .json(["files": []])
            }
            let list = entries.compactMap { u -> [String: Any]? in
                let vals = try? u.resourceValues(forKeys: [.isDirectoryKey, .fileSizeKey])
                if vals?.isDirectory ?? false { return nil }
                return ["name": u.lastPathComponent, "size": vals?.fileSize ?? 0]
            }.sorted { ($0["name"] as? String ?? "") < ($1["name"] as? String ?? "") }
            return .json(["dir": engineDir.path, "files": list])
        case ("GET", "/api/file"):
            guard let name = query["name"], let safe = safeFileURL(name) else { return .error("非法文件名") }
            guard let data = try? Data(contentsOf: safe) else { return .error("文件不存在", code: 404) }
            return .text(String(decoding: data, as: UTF8.self))
        case ("POST", "/api/file"):
            guard let name = jsonBody["name"] as? String,
                  let content = jsonBody["content"] as? String,
                  let safe = safeFileURL(name) else { return .error("非法文件名或内容") }
            do {
                try content.write(to: safe, atomically: true, encoding: .utf8)
                RyLog.log("devserver", "saved engine workspace file \(name)")
                return .json(["ok": true, "name": name, "bytes": content.utf8.count])
            } catch {
                return .error(error.localizedDescription)
            }
        default:
            return .error("未知接口", code: 404)
        }
    }

    private func safeFileURL(_ name: String) -> URL? {
        guard !name.isEmpty, !name.contains("/"), !name.contains("\\"),
              !name.contains(".."), name.count < 128 else { return nil }
        return engineDir.appendingPathComponent(name)
    }

    // MARK: - Built-in dashboard

    private static let dashboardHTML = """
    <!doctype html><html lang="zh-CN"><head><meta charset="utf-8">
    <meta name="viewport" content="width=device-width,initial-scale=1">
    <title>RyContainer 调试台</title><style>
    :root{color-scheme:light dark}body{font:14px/1.5 -apple-system,BlinkMacSystemFont,sans-serif;margin:0;padding:18px;max-width:960px}
    h1{font-size:20px;margin:0 0 12px}h2{font-size:15px;margin:18px 0 8px}
    .card{background:rgba(127,127,127,.09);border:1px solid rgba(127,127,127,.2);border-radius:12px;padding:12px 14px;margin:10px 0}
    .row{display:flex;gap:8px;flex-wrap:wrap;align-items:center}
    button{font:inherit;padding:7px 12px;border-radius:8px;border:1px solid rgba(127,127,127,.35);background:transparent;cursor:pointer}
    button:hover{background:rgba(127,127,127,.15)}button.primary{background:#007aff;color:#fff;border-color:#007aff}
    code,pre,textarea{font:12px/1.45 ui-monospace,SFMono-Regular,Menlo,monospace}
    pre{white-space:pre-wrap;word-break:break-word;overflow:auto;max-height:340px;margin:0}
    textarea{width:100%;height:240px;box-sizing:border-box;padding:8px;border-radius:8px;border:1px solid rgba(127,127,127,.3)}
    input{font:inherit;padding:6px 8px;border-radius:8px;border:1px solid rgba(127,127,127,.3)}
    .muted{opacity:.65}.note{font-size:12px;opacity:.7}
    </style></head><body>
    <h1>RyContainer · 局域网调试台</h1>
    <div class="card"><div class="row">
      <button class="primary" onclick="post('/api/kernel/start')">启动内核</button>
      <button onclick="post('/api/kernel/stop')">停止</button>
      <button onclick="refresh()">刷新</button>
      <span class="muted" id="status">连接中…</span>
    </div></div>
    <div class="card"><h2>实时状态</h2><pre id="state">—</pre>
      <div class="row" style="margin-top:8px"><label>boot gate（条）：<input id="gate" type="number" style="width:140px"></label>
      <button onclick="saveGate()">应用门槛</button></div>
    </div>
    <div class="card"><h2>已安装 App</h2><div id="apps" class="row"></div>
      <div class="row" style="margin-top:8px"><input id="appid" placeholder="app id" style="width:240px">
      <button onclick="post('/api/app/launch',{id:document.getElementById('appid').value})">启动 App</button></div>
    </div>
    <div class="card"><h2>底层原始日志</h2><div class="row"><button onclick="logs()">加载日志</button>
      <span class="note">自动每 2 秒刷新</span></div><pre id="log" style="margin-top:8px">—</pre></div>
    <div class="card"><h2>引擎源码工作区</h2>
      <p class="note">文件保存在 iPad 的 Documents/DevServer/engine/。iOS 无法本机编译 C/Swift：修改后请把文件同步回 RyContainer/App/Sources 并跑一次云构建才会生效。运行时参数（如 boot gate）可立即生效。</p>
      <div class="row"><select id="files"></select><button onclick="loadFile()">打开</button>
      <button onclick="saveFile()">保存</button></div>
      <textarea id="editor" spellcheck="false" placeholder="选择文件或输入新文件名"></textarea>
      <div class="row"><input id="filename" placeholder="新文件名，例如 ry_interp.c" style="width:240px">
      <button onclick="newFile()">新建/另存</button></div>
    </div>
    <script>
    const $=id=>document.getElementById(id);
    async function api(p,opt){const r=await fetch(p,opt);return r.json().catch(()=>({}));}
    async function post(p,obj){const r=await fetch(p,{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(obj||{})});
      $('status').textContent=JSON.stringify(await r.json().catch(()=>({})));refresh();}
    async function refresh(){const s=await api('/api/status');
      $('state').textContent=JSON.stringify(s,null,2);$('gate').value=s.bootGate??50000000;
      $('status').textContent=`${s.running?'运行中':'待机'} · ${s.insns??0} 条 · ${s.mips??0} MIPS · ${s.stageText??''}`;
      $('apps').innerHTML=(s.apps||[]).map(a=>`<button onclick="document.getElementById('appid').value='${a.id.replace(/'/g,"\\'")}'">${a.name} (${a.id})</button>`).join('')||'<span class="muted">暂无 App</span>';}
    async function logs(){const r=await fetch('/api/logs?n=500');$('log').textContent=await r.text();}
    async function saveGate(){await post('/api/config',{bootGate:Number($('gate').value)||0});}
    async function listFiles(){const r=await api('/api/files');$('files').innerHTML=(r.files||[]).map(f=>`<option>${f.name}</option>`).join('');}
    async function loadFile(){const n=$('files').value;if(!n)return;const r=await fetch('/api/file?name='+encodeURIComponent(n));$('editor').textContent=await r.text();$('filename').value=n;}
    async function saveFile(){const n=$('filename').value||$('files').value;if(!n){alert('请输入文件名');return;}
      await post('/api/file',{name:n,content:$('editor').textContent});listFiles();}
    function newFile(){$('filename').value=$('filename').value||'engine_patch.c';saveFile();}
    refresh();logs();listFiles();setInterval(()=>{refresh();logs();},2000);
    </script></body></html>
    """
}
