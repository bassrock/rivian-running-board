import Foundation
import Testing
@testable import WTProtocol

@Suite struct PairingTests {
    @Test func qrFormat() {
        let c = PairingCode("wt1:WTTB01234567890:00112233445566778899aabbccddeeff")
        #expect(c?.serial == "WTTB01234567890")
        #expect(c?.key.hex == "00112233445566778899aabbccddeeff")
        #expect(c?.qrString == "wt1:WTTB01234567890:00112233445566778899aabbccddeeff")
    }

    @Test func bareHex() {
        let c = PairingCode("  00112233445566778899AABBCCDDEEFF\n")
        #expect(c?.serial == nil)
        #expect(c?.key.bytes.last == 0xFF)
    }

    @Test func rejectsBadInput() {
        #expect(PairingCode("wt1:WTTB:0011") == nil)
        #expect(PairingCode("wt1::00112233445566778899aabbccddeeff") == nil)
        #expect(PairingCode("wt2:X:00112233445566778899aabbccddeeff") == nil)
        #expect(PairingCode("hello") == nil)
    }

    @Test func keyStore() throws {
        let json = """
        {"WTTB01234567890": {"key": "00112233445566778899aabbccddeeff", "address": "00:10:80:12:34:56", "hw_id": 3445,
                             "provisioned": "2026-12-19T10:00:00Z", "extra": 1},
         "WTTB00000000001": {"key": "ffeeddccbbaa99887766554433221100", "address": null}}
        """
        let e = try KeyStoreFile.parse(Data(json.utf8))
        #expect(e.map(\.serial) == ["WTTB00000000001", "WTTB01234567890"])
        #expect(e[1].address == "00:10:80:12:34:56")
        #expect(e[0].address == nil)
        #expect(throws: KeyStoreFile.Error.badKey(serial: "X")) { try KeyStoreFile.parse(Data(#"{"X": {"key": "12"}}"#.utf8)) }
    }
}
