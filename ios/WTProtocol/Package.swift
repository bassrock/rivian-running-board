// swift-tools-version: 6.0
import PackageDescription

let package = Package(
    name: "WTProtocol",
    platforms: [.iOS(.v17), .macOS(.v14)],
    products: [
        .library(name: "WTProtocol", targets: ["WTProtocol"]),
        .library(name: "WTClient", targets: ["WTClient"]),
    ],
    targets: [
        // Pure codec: framing, CRCs, COBS, HMAC session, messages, config blob, DFU helpers, release bundle.
        .target(name: "WTProtocol"),
        // Transport-agnostic client (request/response, retries, resync, OTA flow) and an in-memory demo device.
        .target(name: "WTClient", dependencies: ["WTProtocol"]),
        .testTarget(name: "WTProtocolTests", dependencies: ["WTProtocol"]),
        .testTarget(name: "WTClientTests", dependencies: ["WTClient", "WTProtocol"]),
    ]
)
