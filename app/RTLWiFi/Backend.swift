//
//  Backend.swift — RTL Wi-Fi
//  RTL8852AU-macOS
//
//  Talks to the RTL8852AU kext (IOKit registry), WPA2 key, Keychain,
//  the adapter's installer CD.
//
//  The password never leaves this app: it derives the WPA2 key
//  (PMK = PBKDF2-SHA1(password, SSID, 4096, 32)) and sends only that
//  key to the kext.
//
//  It also ejects the "installer CD" the adapter shows at power-on
//  (USB 0bda:1a2b): while it is there, the Wi-Fi device does not exist.
//
//  SPDX-License-Identifier: GPL-2.0-only
//

import Foundation
import CommonCrypto
import IOKit
import Security

/// Localized text (<language>.lproj/Localizable.strings files). The key is
/// the English text; arguments follow String(format:) syntax.
func L(_ key: String, _ args: CVarArg...) -> String {
    let fmt = Bundle.main.localizedString(forKey: key, value: key, table: nil)
    return args.isEmpty ? fmt : String(format: fmt, locale: Locale.current, arguments: args)
}

// MARK: - Kext

enum LinkState: Int {
    case idle = 0, search, prepare, auth, assoc, handshake, connected, failed, disconnected

    var inProgress: Bool { (1...5).contains(rawValue) }

    var label: String {
        switch self {
        case .idle: return L("Not connected")
        case .search: return L("Looking for the network…")
        case .prepare: return L("Preparing…")
        case .auth: return L("Authenticating…")
        case .assoc: return L("Associating…")
        case .handshake: return L("Exchanging keys…")
        case .connected: return L("Connected")
        case .failed: return L("Connection failed")
        case .disconnected: return L("Disconnected by the router")
        }
    }
}

/// Failure reason (the kext's enum rtw_macos_link_error).
func linkErrorText(_ code: Int) -> String {
    switch code {
    case 0: return ""
    case 1: return L("Network not found")
    case 2: return L("Security not supported (WPA2-Personal only)")
    case 3: return L("Internal driver error")
    case 4: return L("Could not send")
    case 5: return L("No answer to authentication")
    case 6: return L("Authentication refused")
    case 7: return L("No answer to association")
    case 8: return L("Association refused")
    case 9: return L("Key exchange: the router does not answer")
    case 10: return L("Wrong password")
    case 11: return L("Unreadable group key")
    case 12: return L("Could not install the keys")
    case 13: return L("Disconnected by the router")
    case 14: return L("Interrupted")
    default: return L("Unknown error (%d)", code)
    }
}

enum Security: Int {
    case open = 0, wpa2Personal, other
}

struct Network: Identifiable, Equatable {
    var id: String { ssid }
    let ssid: String
    var rssi: Int
    var channel: Int
    let security: Security
}

struct KextStatus {
    var present = false
    var ready = false
    var link = LinkState.idle
    var linkError = 0
    var linkErrorName = ""
    var linkSSID = ""
    var linkBSSID = ""
    var linkChannel = 0
    var linkMode = ""
    var linkOpen = false
    var linkRate = 0
    var linkWidth = 20
    var linkRSSI = 0          // live, dBm (0: unknown)
    var linkTxRate = 0        // live, 100 kb/s (0: no report)
    var country = ""          // regulatory country set in the kext
    var roamBSSID = ""        // stronger AP of the same network
    var roamSeq = 0           // new candidate: +1
    var bsdName: String?
    var macAddress = ""
    var dataTX = 0
    var dataRX = 0
    var dataDropped = 0
    var gtkRekeys = 0
    var scanning = false
    var networks: [Network] = []
}

enum Kext {
    static let className = "RTL8852AU"

    static func service() -> io_service_t {
        IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(className))
    }

    static func status() -> KextStatus {
        var st = KextStatus()
        let s = service()
        guard s != IO_OBJECT_NULL else { return st }
        defer { IOObjectRelease(s) }
        st.present = true

        var props: Unmanaged<CFMutableDictionary>?
        guard IORegistryEntryCreateCFProperties(s, &props, kCFAllocatorDefault, 0) == KERN_SUCCESS,
              let d = props?.takeRetainedValue() as? [String: Any] else { return st }

        func num(_ k: String) -> Int? { (d[k] as? NSNumber)?.intValue }

        st.ready = num("RTL Core Step") == 6 && num("RTL Core Status") == 0
        st.link = LinkState(rawValue: num("RTL Link State") ?? 0) ?? .idle
        st.linkError = num("RTL Link Error") ?? 0
        st.linkErrorName = linkErrorText(st.linkError)
        st.linkSSID = d["RTL Link SSID"] as? String ?? ""
        st.linkBSSID = d["RTL Link BSSID"] as? String ?? ""
        st.linkChannel = num("RTL Link Channel") ?? 0
        st.linkMode = d["RTL Link Mode"] as? String ?? ""
        st.linkOpen = (d["RTL Link Open"] as? NSNumber)?.boolValue ?? false
        st.linkRate = num("RTL Link Rate") ?? 0
        st.linkWidth = num("RTL Link Width") ?? 20
        st.linkRSSI = Int(Int32(truncatingIfNeeded: (d["RTL Link RSSI"] as? NSNumber)?.int64Value ?? 0))
        st.linkTxRate = num("RTL Link TX Rate") ?? 0
        st.country = d["RTL Country"] as? String ?? ""
        st.roamBSSID = d["RTL Roam Candidate"] as? String ?? ""
        st.roamSeq = num("RTL Roam Seq") ?? 0
        st.bsdName = d["RTL BSD Name"] as? String
        if let mac = d["IOMACAddress"] as? Data {
            st.macAddress = mac.map { String(format: "%02x", $0) }.joined(separator: ":")
        }
        st.dataTX = num("RTL Data TX") ?? 0
        st.dataRX = num("RTL Data RX") ?? 0
        st.dataDropped = (num("RTL Data TX Dropped") ?? 0) + (num("RTL Data RX Dropped") ?? 0)
        st.gtkRekeys = num("RTL GTK Rekeys") ?? 0
        let scan = num("RTL Scan State") ?? 0
        st.scanning = scan == 1 || scan == 2

        // One network per name, with the best signal
        var best: [String: Network] = [:]
        for item in d["RTL Network List"] as? [[String: Any]] ?? [] {
            guard let raw = item["SSID"] as? Data, !raw.isEmpty, raw.contains(where: { $0 != 0 }),
                  let ssid = String(data: raw, encoding: .utf8) else { continue }
            let rssi = Int(Int32(truncatingIfNeeded: (item["RSSI"] as? NSNumber)?.int64Value ?? 0))
            let net = Network(ssid: ssid,
                              rssi: rssi == 0 ? -100 : rssi,
                              channel: (item["Channel"] as? NSNumber)?.intValue ?? 0,
                              security: Security(rawValue: (item["Security"] as? NSNumber)?.intValue ?? 2) ?? .other)
            if let old = best[ssid], old.rssi >= net.rssi { continue }
            best[ssid] = net
        }
        st.networks = best.values.sorted { $0.rssi > $1.rssi }
        return st
    }

    @discardableResult
    static func send(_ dict: [String: Any]) -> kern_return_t {
        let s = service()
        guard s != IO_OBJECT_NULL else { return kIOReturnNoDevice }
        defer { IOObjectRelease(s) }
        return IORegistryEntrySetCFProperties(s, dict as CFDictionary)
    }

    static func connect(ssid: String, pmk: Data) -> kern_return_t {
        send(["RTL Connect": ["SSID": ssid, "PMK": pmk]])
    }

    /// Roaming: same network, given access point ("aa:bb:cc:dd:ee:ff").
    static func connect(ssid: String, pmk: Data?, bssid: String) -> kern_return_t {
        let bytes = bssid.split(separator: ":").compactMap { UInt8($0, radix: 16) }
        guard bytes.count == 6 else { return kIOReturnBadArgument }
        var req: [String: Any] = ["SSID": ssid, "BSSID": Data(bytes)]
        if let pmk = pmk { req["PMK"] = pmk }
        return send(["RTL Connect": req])
    }

    /// Open network: no PMK.
    static func connectOpen(ssid: String) -> kern_return_t {
        send(["RTL Connect": ["SSID": ssid]])
    }

    @discardableResult static func disconnect() -> kern_return_t { send(["RTL Disconnect": true]) }
    @discardableResult static func setCountry(_ cc: String) -> kern_return_t { send(["RTL Country": cc]) }
    @discardableResult static func scan() -> kern_return_t { send(["RTL Scan": true]) }
}

// MARK: - Crypto and Keychain

func derivePMK(password: String, ssid: String) -> Data? {
    let pw = Array(password.utf8)
    let salt = Array(ssid.utf8)
    var out = [UInt8](repeating: 0, count: 32)
    let rc = pw.withUnsafeBufferPointer { p in
        CCKeyDerivationPBKDF(CCPBKDFAlgorithm(kCCPBKDF2),
                             UnsafeRawPointer(p.baseAddress!).assumingMemoryBound(to: CChar.self), p.count,
                             salt, salt.count,
                             CCPseudoRandomAlgorithm(kCCPRFHmacAlgSHA1), 4096,
                             &out, out.count)
    }
    defer { for i in out.indices { out[i] = 0 } }
    return rc == kCCSuccess ? Data(out) : nil
}

enum Keychain {
    static let service = "RTL8852AU Wi-Fi"

    private static func base(_ ssid: String) -> [String: Any] {
        [kSecClass as String: kSecClassGenericPassword,
         kSecAttrService as String: service,
         kSecAttrAccount as String: ssid]
    }

    static func has(_ ssid: String) -> Bool {
        var q = base(ssid)
        q[kSecReturnAttributes as String] = true
        return SecItemCopyMatching(q as CFDictionary, nil) == errSecSuccess
    }

    static func password(_ ssid: String) -> String? {
        var q = base(ssid)
        q[kSecReturnData as String] = true
        q[kSecMatchLimit as String] = kSecMatchLimitOne
        var r: CFTypeRef?
        guard SecItemCopyMatching(q as CFDictionary, &r) == errSecSuccess,
              let d = r as? Data else { return nil }
        return String(data: d, encoding: .utf8)
    }

    static func save(_ ssid: String, _ password: String) {
        delete(ssid)
        var q = base(ssid)
        q[kSecValueData as String] = Data(password.utf8)
        q[kSecAttrLabel as String] = "Wi-Fi TX20U Plus: \(ssid)"
        SecItemAdd(q as CFDictionary, nil)
    }

    static func delete(_ ssid: String) {
        SecItemDelete(base(ssid) as CFDictionary)
    }

    /// Remembered networks (without reading the passwords).
    static func savedSSIDs() -> [String] {
        let q: [String: Any] = [kSecClass as String: kSecClassGenericPassword,
                                kSecAttrService as String: service,
                                kSecReturnAttributes as String: true,
                                kSecMatchLimit as String: kSecMatchLimitAll]
        var r: CFTypeRef?
        guard SecItemCopyMatching(q as CFDictionary, &r) == errSecSuccess,
              let items = r as? [[String: Any]] else { return [] }
        return items.compactMap { $0[kSecAttrAccount as String] as? String }.sorted()
    }
}

// MARK: - Adapter installer CD ("ZeroCD" mode, USB 0bda:1a2b)

enum ZeroCD {
    /// BSD name (diskN) of the virtual CD, if present.
    static func find() -> String? {
        var it: io_iterator_t = 0
        guard IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOMedia"), &it) == KERN_SUCCESS else {
            return nil
        }
        defer { IOObjectRelease(it) }
        let opts = IOOptionBits(kIORegistryIterateParents | kIORegistryIterateRecursively)
        var m = IOIteratorNext(it)
        while m != 0 {
            defer { IOObjectRelease(m); m = IOIteratorNext(it) }
            guard (IORegistryEntryCreateCFProperty(m, "Whole" as CFString, kCFAllocatorDefault, 0)?
                    .takeRetainedValue() as? Bool) == true else { continue }
            let vid = IORegistryEntrySearchCFProperty(m, kIOServicePlane, "idVendor" as CFString, kCFAllocatorDefault, opts) as? Int
            let pid = IORegistryEntrySearchCFProperty(m, kIOServicePlane, "idProduct" as CFString, kCFAllocatorDefault, opts) as? Int
            if vid == 0x0bda && pid == 0x1a2b,
               let bsd = IORegistryEntryCreateCFProperty(m, "BSD Name" as CFString, kCFAllocatorDefault, 0)?
                .takeRetainedValue() as? String {
                return bsd
            }
        }
        return nil
    }

    static func eject(_ bsd: String) {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: "/usr/sbin/diskutil")
        p.arguments = ["eject", "/dev/\(bsd)"]
        p.standardOutput = FileHandle.nullDevice
        p.standardError = FileHandle.nullDevice
        try? p.run()
        p.waitUntilExit()
    }
}

func ipv4Address(of ifname: String) -> String? {
    var addrs: UnsafeMutablePointer<ifaddrs>?
    guard getifaddrs(&addrs) == 0, let first = addrs else { return nil }
    defer { freeifaddrs(addrs) }
    for p in sequence(first: first, next: { $0.pointee.ifa_next }) {
        let ifa = p.pointee
        guard let sa = ifa.ifa_addr, sa.pointee.sa_family == UInt8(AF_INET),
              String(cString: ifa.ifa_name) == ifname else { continue }
        var host = [CChar](repeating: 0, count: Int(NI_MAXHOST))
        if getnameinfo(sa, socklen_t(sa.pointee.sa_len), &host, socklen_t(host.count), nil, 0, NI_NUMERICHOST) == 0 {
            return String(cString: host)
        }
    }
    return nil
}

