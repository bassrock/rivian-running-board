import Foundation

public enum TransportEvent: Sendable, Equatable {
    case connected
    case disconnected
    case bytes([UInt8])
}

public struct TransportError: Error, Sendable, CustomStringConvertible {
    public var description: String
    public init(_ description: String) { self.description = description }
}

/// A byte pipe to one device (BLE FFE1, TCP to the host simulator, or the in-memory demo device).
///
/// Implementations do their own pacing (BLE: ≤ 20 B per write, ≥ 30 ms apart) and deliver received bytes
/// in arbitrary chunks. `events` is consumed by exactly one `DeviceClient`.
public protocol ByteTransport: AnyObject, Sendable {
    var events: AsyncStream<TransportEvent> { get }
    /// Connects (or reconnects) to the device. Returns once bytes can be written.
    func connect() async throws
    func disconnect() async
    var isConnected: Bool { get async }
    /// Queues bytes; returns when they have been handed to the link (after pacing).
    func write(_ bytes: [UInt8]) async throws
    /// Human readable name for UI ("WTTB01234567890", "Simulator localhost:7590", ...).
    var displayName: String { get }
}
