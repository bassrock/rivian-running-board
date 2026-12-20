import Foundation

/// Consistent Overhead Byte Stuffing (Cheshire/Baker). The output never contains 0x00.
/// Encoding does not append a trailing empty block after a full 254-byte run (same as Python `cobs`);
/// decoding accepts both forms.
public enum COBS {
    public static func encode(_ input: [UInt8]) -> [UInt8] {
        var out: [UInt8] = [0]
        out.reserveCapacity(input.count + input.count / 254 + 2)
        var codeIndex = 0
        var code: UInt8 = 1
        for (i, b) in input.enumerated() {
            if b == 0 {
                out[codeIndex] = code
                codeIndex = out.count
                out.append(0)
                code = 1
            } else {
                out.append(b)
                code += 1
                if code == 0xFF {
                    out[codeIndex] = code
                    code = 1
                    if i + 1 < input.count {
                        codeIndex = out.count
                        out.append(0)
                    } else {
                        return out
                    }
                }
            }
        }
        out[codeIndex] = code
        return out
    }

    public static func decode(_ input: [UInt8]) throws -> [UInt8] {
        var out: [UInt8] = []
        out.reserveCapacity(input.count)
        var i = 0
        let n = input.count
        while i < n {
            let code = Int(input[i])
            if code == 0 { throw ProtocolError.badCOBS }
            i += 1
            let end = i + code - 1
            if end > n { throw ProtocolError.badCOBS }
            for j in i..<end {
                if input[j] == 0 { throw ProtocolError.badCOBS }
                out.append(input[j])
            }
            i = end
            if code < 0xFF && i < n { out.append(0) }
        }
        return out
    }
}
