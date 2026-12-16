import Foundation
import Network

/// TCP server inside the broadcast extension. The Windows receiver reaches it
/// over USB through usbmuxd (Apple Mobile Device Service), which tunnels a TCP
/// connection to this port on the phone.
final class MirrorServer {
    var onClientConnected: (() -> Void)?
    var onFrameDropped: (() -> Void)?

    private let port: NWEndpoint.Port
    private let queue = DispatchQueue(label: "mirror.net", qos: .userInteractive)
    private var listener: NWListener?
    private var connection: NWConnection?   // touched on `queue` only
    private var pendingBytes = 0            // touched on `queue` only
    private var waitingForKey = false       // touched on `queue` only
    private let maxPendingBytes = 1_500_000 // ~0.5 s at 20 Mbit/s; more = latency

    private let lock = NSLock()
    private var clientReady = false

    var hasClient: Bool {
        lock.lock(); defer { lock.unlock() }
        return clientReady
    }

    init(port: UInt16) {
        self.port = NWEndpoint.Port(rawValue: port)!
    }

    func start() throws {
        let tcp = NWProtocolTCP.Options()
        tcp.noDelay = true
        let params = NWParameters(tls: nil, tcp: tcp)
        params.allowLocalEndpointReuse = true
        let l = try NWListener(using: params, on: port)
        l.newConnectionHandler = { [weak self] conn in self?.accept(conn) }
        l.start(queue: queue)
        listener = l
    }

    func stop() {
        queue.async {
            self.connection?.cancel()
            self.connection = nil
            self.listener?.cancel()
            self.listener = nil
            self.setReady(false)
        }
    }

    /// Queue one encoded frame. Frames are dropped (never buffered) when the
    /// link is behind; after a drop only a keyframe may restart the stream.
    func send(_ packet: Data, isKey: Bool) {
        queue.async {
            guard let conn = self.connection, self.hasClient else { return }
            if self.waitingForKey && !isKey { return }
            if self.pendingBytes > self.maxPendingBytes {
                self.waitingForKey = true
                self.onFrameDropped?()
                return
            }
            self.waitingForKey = false
            self.pendingBytes += packet.count
            let size = packet.count
            conn.send(content: packet, completion: .contentProcessed { [weak self] _ in
                self?.pendingBytes -= size      // runs on `queue`
            })
        }
    }

    // MARK: - Private (on `queue`)

    private func accept(_ conn: NWConnection) {
        // One viewer at a time: the newest wins.
        connection?.cancel()
        connection = conn
        pendingBytes = 0
        waitingForKey = false

        conn.stateUpdateHandler = { [weak self, weak conn] state in
            guard let self, let conn else { return }
            switch state {
            case .ready:
                if self.connection === conn {
                    self.setReady(true)
                    self.onClientConnected?()
                }
            case .failed, .cancelled:
                if self.connection === conn {
                    self.connection = nil
                    self.setReady(false)
                }
            default:
                break
            }
        }
        conn.start(queue: queue)
        receiveLoop(conn)
    }

    /// The receiver sends nothing yet; reading only detects a closed socket.
    private func receiveLoop(_ conn: NWConnection) {
        conn.receive(minimumIncompleteLength: 1, maximumLength: 4096) { [weak self] _, _, isComplete, error in
            if isComplete || error != nil {
                conn.cancel()
                return
            }
            self?.receiveLoop(conn)
        }
    }

    private func setReady(_ ready: Bool) {
        lock.lock(); clientReady = ready; lock.unlock()
    }
}
