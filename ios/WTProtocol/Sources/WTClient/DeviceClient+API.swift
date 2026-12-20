import Foundation
import WTProtocol

/// Typed wrappers for every request.
public extension DeviceClient {
    // MARK: Both images

    func fwInfo() async throws -> FwInfo { try FwInfo(payload: try await send(.fwInfo)) }

    func reboot() async throws -> HelloResponse { try await sendExpectingReset(.reboot) }

    // MARK: App

    func status() async throws -> DeviceStatus { try DeviceStatus(payload: try await send(.status)) }

    func move(_ sides: SideMask, _ direction: MoveDirection, force: Bool = false) async throws {
        _ = try OkResponse(payload: try await send(.move(sides: sides, direction: direction, force: force)))
    }

    func stop(_ sides: SideMask = .both) async throws {
        _ = try OkResponse(payload: try await send(.stop(sides: sides)))
    }

    func setMode(_ mode: OperatingMode) async throws {
        _ = try OkResponse(payload: try await send(.setMode(mode)))
    }

    /// Reads the active 256-byte config with two CFG_GET requests and decodes it.
    func readConfigBytes() async throws -> [UInt8] {
        var out: [UInt8] = []
        for off in stride(from: 0, to: ConfigBlob.size, by: 128) {
            let r = try CfgGetResponse(payload: try await send(.cfgGet(offset: UInt16(off), length: 128)))
            guard r.offset == UInt16(off), r.bytes.count == 128 else { throw ClientError.badResponse("CFG_GET \(off)") }
            out += r.bytes
        }
        return out
    }

    func readConfig() async throws -> ConfigBlob { try ConfigBlob(bytes: try await readConfigBytes()) }

    /// Validates, stages (2 × CFG_SET) and commits. If the session restarts between steps (which resets the
    /// staging copy) the whole sequence is repeated once.
    func writeConfig(_ blob: ConfigBlob) async throws {
        let issues = blob.validate()
        guard issues.isEmpty else { throw ClientError.invalidConfig(issues) }
        let bytes = blob.encode()
        for attempt in 0..<2 {
            let gen = sessionGeneration
            for off in stride(from: 0, to: ConfigBlob.size, by: 128) {
                _ = try OkResponse(payload: try await send(.cfgSet(offset: UInt16(off), bytes: Array(bytes[off..<(off + 128)]))))
            }
            let r = try CfgCommitResponse(payload: try await send(.cfgCommit(.validateAndWrite)))
            if gen != sessionGeneration && attempt == 0 { continue }
            guard r.reason == .ok else { throw ClientError.configRejected(r.reason) }
            return
        }
        throw ClientError.disconnected
    }

    func discardStagedConfig() async throws {
        _ = try CfgCommitResponse(payload: try await send(.cfgCommit(.discard)))
    }

    func restoreFactoryConfig() async throws {
        let r = try CfgCommitResponse(payload: try await send(.cfgCommit(.factoryDefaults)))
        guard r.reason == .ok else { throw ClientError.configRejected(r.reason) }
    }

    func readLog(from: UInt32, max: UInt8 = 7) async throws -> LogReadResponse {
        try LogReadResponse(payload: try await send(.logRead(from: from, max: max)))
    }

    /// Reads records from `from` (or the oldest) up to the head.
    func readLog(since from: UInt32, limit: Int = 500) async throws -> [LogRecord] {
        var out: [LogRecord] = []
        var next = from
        while out.count < limit {
            let r = try await readLog(from: next)
            out += r.records
            guard let last = r.records.last, last.seq &+ 1 < r.head else { break }
            next = last.seq &+ 1
        }
        return out
    }

    func busHealth() async throws -> BusHealth { try BusHealth(payload: try await send(.busHealth)) }

    /// Reads the whole CAN census, 7 entries per request.
    func canCensus() async throws -> [CensusEntry] {
        var out: [CensusEntry] = []
        var start: UInt8 = 0
        while true {
            let r = try CanCensusResponse(payload: try await send(.canCensus(start: start)))
            out += r.entries
            let next = Int(r.start) + r.entries.count
            if r.entries.isEmpty || next >= Int(r.total) || next > 255 { break }
            start = UInt8(next)
        }
        return out
    }

    func armSnapshot(triggerID: UInt16 = 0xFFFF, pre: UInt8 = 0) async throws -> SnapshotStateResponse {
        try SnapshotStateResponse(payload: try await send(.canSnapshotArm(triggerID: triggerID, pre: pre)))
    }

    /// Op 3: drop the frozen/manual capture and restart the rolling black box.
    func clearSnapshot() async throws -> SnapshotStateResponse {
        try SnapshotStateResponse(payload: try await send(.canSnapshotClear))
    }

    func snapshotStatus() async throws -> SnapshotStateResponse {
        try SnapshotStateResponse(payload: try await send(.canSnapshotStatus))
    }

    func readSnapshot(count: Int) async throws -> [SnapshotFrame] {
        var out: [SnapshotFrame] = []
        while out.count < count {
            let r = try SnapshotReadResponse(payload: try await send(.canSnapshotRead(index: UInt16(out.count), max: UInt8(min(8, count - out.count)))))
            if r.frames.isEmpty { break }
            out += r.frames
        }
        return out
    }

    func confirm() async throws { _ = try OkResponse(payload: try await send(.confirm)) }

    func enterDFU() async throws -> HelloResponse { try await sendExpectingReset(.enterDFU) }

    // MARK: Bootloader

    func dfuInfo() async throws -> DfuInfoResponse { try DfuInfoResponse(payload: try await send(.dfuInfo)) }

    func pageCRCs(first: UInt16, count: UInt8) async throws -> PageCRCsResponse {
        try PageCRCsResponse(payload: try await send(.pageCRCs(first: first, count: count)))
    }

    func pageEnd(page: UInt16, crc32: UInt32) async throws -> PageEndResponse {
        try PageEndResponse(payload: try await send(.pageEnd(page: page, crc32: crc32)))
    }

    func finish(size: UInt32, tag: [UInt8]) async throws -> FinishResponse {
        try FinishResponse(payload: try await send(.finish(size: size, tag: tag)))
    }

    func bootNewImage() async throws -> HelloResponse { try await sendExpectingReset(.boot) }
}
