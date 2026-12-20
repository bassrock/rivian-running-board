import Foundation
import WTProtocol

public struct OTAProgress: Sendable, Equatable {
    public enum Phase: String, Sendable {
        case checking = "Checking device"
        case enteringDFU = "Entering bootloader"
        case comparing = "Comparing pages"
        case transferring = "Transferring"
        case finishing = "Verifying image"
        case booting = "Booting new image"
        case verifying = "Checking new image"
        case confirming = "Confirming"
        case recovering = "Reconnecting"
        case done = "Done"
    }

    public var phase: Phase
    public var targetSlot: Slot?
    public var pagesTotal = 0
    public var pagesDone = 0
    public var pagesSkipped = 0
    public var message = ""

    public var fraction: Double { pagesTotal == 0 ? 0 : Double(pagesDone) / Double(pagesTotal) }

    public init(phase: Phase, targetSlot: Slot? = nil, pagesTotal: Int = 0, pagesDone: Int = 0, pagesSkipped: Int = 0,
                message: String = "") {
        self.phase = phase; self.targetSlot = targetSlot; self.pagesTotal = pagesTotal
        self.pagesDone = pagesDone; self.pagesSkipped = pagesSkipped; self.message = message
    }
}

public enum OTAError: Error, Sendable, Equatable, CustomStringConvertible {
    case noImageForSlot(Slot)
    case imageTooBig(Int, max: Int)
    case pageFailed(page: Int, reason: String)
    case finishFailed(FinishResponse.Status?)
    case rolledBack(running: String)
    case notConfirmed
    case tooManyRecoveries(String)

    public var description: String {
        switch self {
        case let .noImageForSlot(s): "The bundle has no image for target slot \(s). Import the release .zip."
        case let .imageTooBig(n, m): "Image is \(n) B, device accepts \(m) B"
        case let .pageFailed(p, r): "Page \(p) failed: \(r)"
        case let .finishFailed(s): "Device rejected the image: \(s.map { "\($0)" } ?? "unknown status")"
        case let .rolledBack(r): "The new image did not start (running: \(r)). Not confirmed."
        case .notConfirmed: "CONFIRM did not stick (FW_INFO still unconfirmed)"
        case let .tooManyRecoveries(e): "Gave up after repeated link failures: \(e)"
        }
    }
}

/// Drives the client OTA flow of spec section 8, including resume after any interruption.
public struct OTAUpdater: Sendable {
    public let client: DeviceClient
    public let bundle: ReleaseBundle
    public var maxRecoveries = 6
    public var confirmBusyRetries = 15
    public var confirmBusyDelay: Duration = .seconds(2)

    public init(client: DeviceClient, bundle: ReleaseBundle) {
        self.client = client
        self.bundle = bundle
    }

    /// Runs to completion and returns the final FW_INFO (new image confirmed).
    public func run(progress: @escaping @Sendable (OTAProgress) -> Void) async throws -> FwInfo {
        var recoveries = 0
        var lastTarget: Slot?
        while true {
            do {
                return try await attempt(progress: progress, lastTarget: &lastTarget)
            } catch let e as OTAError {
                throw e
            } catch ClientError.locked {
                throw ClientError.locked
            } catch ClientError.authFailed {
                throw ClientError.authFailed
            } catch is CancellationError {
                throw ClientError.cancelled
            } catch {
                if Task.isCancelled { throw ClientError.cancelled }
                recoveries += 1
                if recoveries > maxRecoveries { throw OTAError.tooManyRecoveries(String(describing: error)) }
                progress(OTAProgress(phase: .recovering, targetSlot: lastTarget, message: String(describing: error)))
                try await Task.sleep(for: .seconds(1))
            }
        }
    }

    private func isNewImage(_ info: SlotInfo, slot: Slot) -> Bool {
        guard let img = bundle.images[slot], info.valid else { return false }
        return info.version == img.descriptor.version && info.git == img.descriptor.git && info.size == UInt32(img.size)
    }

    private func attempt(progress: @escaping @Sendable (OTAProgress) -> Void, lastTarget: inout Slot?) async throws -> FwInfo {
        progress(OTAProgress(phase: .checking, targetSlot: lastTarget))
        try await client.connect()
        var fw = try await client.fwInfo() // authenticated source for the running image
        if let running = fw.runningSlot {
            if isNewImage(fw[running], slot: running) {
                return try await confirm(running, progress: progress)
            }
            progress(OTAProgress(phase: .enteringDFU, targetSlot: lastTarget))
            let h = try await client.enterDFU()
            guard h.mode == .bootloader else { throw ClientError.wrongMode(expected: .bootloader) }
            fw = try await client.fwInfo()
            guard fw.inBootloader else { throw ClientError.wrongMode(expected: .bootloader) }
        }

        // Bootloader.
        let info = try await client.dfuInfo()
        guard let target = info.targetSlot else { throw ClientError.badResponse("target slot \(info.rawTargetSlot)") }
        lastTarget = target
        guard let image = bundle.images[target] else { throw OTAError.noImageForSlot(target) }
        guard image.size <= Int(info.maxImage) else { throw OTAError.imageTooBig(image.size, max: Int(info.maxImage)) }

        progress(OTAProgress(phase: .comparing, targetSlot: target, pagesTotal: image.pageCount))
        var deviceCRCs: [UInt32] = []
        for case let .pageCRCs(first, count) in image.pageCRCRequests {
            let r = try await client.pageCRCs(first: first, count: count)
            guard r.first == first, r.crcs.count == Int(count) else { throw ClientError.badResponse("PAGE_CRCS") }
            deviceCRCs += r.crcs
        }
        let todo = image.pagesToSend(deviceCRCs: deviceCRCs)
        let skipped = image.pageCount - todo.count
        var p = OTAProgress(phase: .transferring, targetSlot: target, pagesTotal: image.pageCount,
                            pagesDone: skipped, pagesSkipped: skipped)
        progress(p)

        for page in todo {
            try Task.checkCancellation()
            try await sendPage(image, page)
            p.pagesDone += 1
            progress(p)
        }

        progress(OTAProgress(phase: .finishing, targetSlot: target, pagesTotal: image.pageCount, pagesDone: image.pageCount))
        let fin = try await client.finish(size: UInt32(image.size), tag: image.tag(key: client.key))
        guard fin.status == .ok else { throw OTAError.finishFailed(fin.status) }

        progress(OTAProgress(phase: .booting, targetSlot: target, pagesTotal: image.pageCount, pagesDone: image.pageCount))
        let h = try await client.bootNewImage()
        progress(OTAProgress(phase: .verifying, targetSlot: target))
        guard h.mode == .app else { throw OTAError.rolledBack(running: "bootloader") }
        let after = try await client.fwInfo()
        guard after.runningSlot == target, isNewImage(after[target], slot: target) else {
            let running = after.runningSlot.map { "slot \($0) v\(after[$0].version)" } ?? "bootloader"
            throw OTAError.rolledBack(running: running)
        }
        return try await confirm(target, progress: progress)
    }

    private func sendPage(_ image: FirmwareImage, _ page: Int) async throws {
        let frags = image.fragments(page: page)
        let crc = image.pageCRC(page)
        var toSend = frags
        var failures = 0
        while true {
            try await client.sendUnanswered(toSend)
            let r: PageEndResponse
            do {
                r = try await client.pageEnd(page: UInt16(page), crc32: crc)
            } catch let e as ClientError where e.errorCode == .busy || e.errorCode == .state {
                failures += 1
                if failures >= 5 { throw OTAError.pageFailed(page: page, reason: "\(e)") }
                toSend = frags
                continue
            }
            switch r.status {
            case .ok:
                return
            case .missingFrags:
                failures += 1
                let missing = r.missing == 0xFF || r.missing == 0 ? 0xFF : r.missing
                toSend = frags.enumerated().filter { missing & (1 << UInt8($0.offset)) != 0 }.map(\.element)
            case .crc:
                failures += 1
                toSend = frags
            case .flash:
                throw OTAError.pageFailed(page: page, reason: "flash write failed")
            case nil:
                throw OTAError.pageFailed(page: page, reason: "status \(r.rawStatus)")
            }
            if failures >= 5 { throw OTAError.pageFailed(page: page, reason: "5 failed attempts") }
        }
    }

    private func confirm(_ slot: Slot, progress: @escaping @Sendable (OTAProgress) -> Void) async throws -> FwInfo {
        progress(OTAProgress(phase: .confirming, targetSlot: slot))
        var fw = try await client.fwInfo()
        if !fw[slot].confirmed {
            var tries = 0
            while true {
                do {
                    try await client.confirm()
                    break
                } catch let e as ClientError where e.errorCode == .busy && tries < confirmBusyRetries {
                    tries += 1
                    try await Task.sleep(for: confirmBusyDelay)
                }
            }
            fw = try await client.fwInfo()
        }
        guard fw.runningSlot == slot, fw[slot].confirmed else { throw OTAError.notConfirmed }
        progress(OTAProgress(phase: .done, targetSlot: slot, message: "v\(fw[slot].version) confirmed in slot \(slot)"))
        return fw
    }
}
