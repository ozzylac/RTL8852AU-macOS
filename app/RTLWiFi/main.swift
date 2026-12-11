//
//  main.swift — RTL Wi-Fi
//  RTL8852AU-macOS
//
//  App de barre de menus pour le kext RTL8852AU (TP-Link Archer TX20U Plus) :
//  état de la connexion, liste des réseaux, connexion / déconnexion,
//  connexion automatique, mots de passe dans le trousseau.
//
//  Le mot de passe ne quitte jamais cette app : elle calcule la clé WPA2
//  (PMK = PBKDF2-SHA1(mot de passe, SSID, 4096, 32)) et n'envoie que cette
//  clé au kext.
//
//  Elle éjecte aussi le « CD d'installation » que la clé présente au
//  démarrage (USB 0bda:1a2b) : tant qu'il est là, le Wi-Fi n'existe pas.
//
//  SPDX-License-Identifier: GPL-2.0-only
//

import Cocoa
import CommonCrypto
import IOKit
import Security
import ServiceManagement

// MARK: - Kext

enum LinkState: Int {
    case idle = 0, search, prepare, auth, assoc, handshake, connected, failed, disconnected

    var inProgress: Bool { (1...5).contains(rawValue) }

    var label: String {
        switch self {
        case .idle: return "Non connecté"
        case .search: return "Recherche du réseau…"
        case .prepare: return "Préparation…"
        case .auth: return "Authentification…"
        case .assoc: return "Association…"
        case .handshake: return "Échange de clés…"
        case .connected: return "Connecté"
        case .failed: return "Échec de la connexion"
        case .disconnected: return "Déconnecté par la box"
        }
    }
}

enum Security: Int {
    case open = 0, wpa2Personal, other
}

struct Network {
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
    var linkChannel = 0
    var bsdName: String?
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
        st.linkErrorName = d["RTL Link Error Name"] as? String ?? ""
        st.linkSSID = d["RTL Link SSID"] as? String ?? ""
        st.linkChannel = num("RTL Link Channel") ?? 0
        st.bsdName = d["RTL BSD Name"] as? String
        let scan = num("RTL Scan State") ?? 0
        st.scanning = scan == 1 || scan == 2

        // Un réseau par nom, avec le meilleur signal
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

    @discardableResult static func disconnect() -> kern_return_t { send(["RTL Disconnect": true]) }
    @discardableResult static func scan() -> kern_return_t { send(["RTL Scan": true]) }
}

// MARK: - Crypto et trousseau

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
        q[kSecAttrLabel as String] = "Wi-Fi TX20U Plus : \(ssid)"
        SecItemAdd(q as CFDictionary, nil)
    }

    static func delete(_ ssid: String) {
        SecItemDelete(base(ssid) as CFDictionary)
    }
}

// MARK: - CD d'installation de la clé (mode « ZeroCD », USB 0bda:1a2b)

enum ZeroCD {
    /// Nom BSD (diskN) du CD virtuel, s'il est présent.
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

// MARK: - App

final class AppDelegate: NSObject, NSApplicationDelegate, NSMenuDelegate {
    private var statusItem: NSStatusItem!
    private var timer: Timer?
    private var status = KextStatus()
    private let defaults = UserDefaults.standard

    // Connexion demandée depuis le menu (et pas encore aboutie)
    private var pendingSSID: String?
    private var pendingPassword: String?
    private var pendingRemember = false
    private var pendingSawProgress = false
    private var pendingSince = Date.distantPast

    // Connexion automatique
    private var nextAutoTry = Date.distantPast
    private var autoBackoff: TimeInterval = 15
    private var userDisconnected = false
    private var ejecting = false

    private var autoConnect: Bool {
        get { defaults.object(forKey: "autoConnect") as? Bool ?? true }
        set { defaults.set(newValue, forKey: "autoConnect") }
    }

    private var lastSSID: String? {
        get { defaults.string(forKey: "lastSSID") }
        set { defaults.set(newValue, forKey: "lastSSID") }
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        statusItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.squareLength)
        let menu = NSMenu()
        menu.delegate = self
        menu.autoenablesItems = false
        statusItem.menu = menu
        refresh()
        timer = Timer.scheduledTimer(withTimeInterval: 2, repeats: true) { [weak self] _ in self?.refresh() }
    }

    // MARK: Boucle d'état (toutes les 2 s)

    private func refresh() {
        status = Kext.status()

        if !status.present {
            ejectZeroCDIfNeeded()
        }
        followPending()
        autoConnectIfNeeded()
        updateIcon()
    }

    private func ejectZeroCDIfNeeded() {
        guard !ejecting else { return }
        ejecting = true
        DispatchQueue.global(qos: .utility).async {
            if let bsd = ZeroCD.find() {
                ZeroCD.eject(bsd)
            }
            DispatchQueue.main.async { self.ejecting = false }
        }
    }

    private func followPending() {
        guard let ssid = pendingSSID else { return }
        if status.link.inProgress { pendingSawProgress = true }
        let settled = pendingSawProgress || Date().timeIntervalSince(pendingSince) > 6

        if status.link == .connected && status.linkSSID == ssid {
            if pendingRemember, let pw = pendingPassword {
                Keychain.save(ssid, pw)
            }
            if pendingRemember || Keychain.has(ssid) {
                lastSSID = ssid
            }
            autoBackoff = 15
            clearPending()
        } else if settled && (status.link == .failed || status.link == .disconnected) {
            let reason = status.linkErrorName
            let hadTyped = pendingPassword != nil
            clearPending()
            showFailure(ssid: ssid, reason: reason, retypeOffered: true, typed: hadTyped)
        } else if Date().timeIntervalSince(pendingSince) > 180 {
            clearPending()
        }
    }

    private func clearPending() {
        pendingSSID = nil
        pendingPassword = nil
        pendingRemember = false
        pendingSawProgress = false
    }

    private func autoConnectIfNeeded() {
        guard autoConnect, !userDisconnected, pendingSSID == nil,
              status.present, status.ready,
              status.link == .idle || status.link == .failed || status.link == .disconnected,
              Date() >= nextAutoTry,
              let ssid = lastSSID, Keychain.has(ssid) else { return }

        nextAutoTry = Date().addingTimeInterval(autoBackoff)
        autoBackoff = min(autoBackoff * 2, 300)
        guard let pw = Keychain.password(ssid), let pmk = derivePMK(password: pw, ssid: ssid) else { return }
        _ = Kext.connect(ssid: ssid, pmk: pmk)
    }

    private func updateIcon() {
        let name: String
        var dim = false
        switch (status.present, status.link) {
        case (false, _):
            name = "wifi.slash"; dim = true
        case (true, .connected):
            name = "wifi"
        case (true, let l) where l.inProgress:
            name = "wifi"; dim = true
        case (true, .failed), (true, .disconnected):
            name = "wifi.exclamationmark"
        default:
            name = "wifi.slash"
        }
        let img = NSImage(systemSymbolName: name, accessibilityDescription: "Wi-Fi TX20U Plus")
        img?.isTemplate = true
        statusItem.button?.image = img
        statusItem.button?.appearsDisabled = dim
        statusItem.button?.toolTip = "Wi-Fi TX20U Plus : " + statusLine()
    }

    private func statusLine() -> String {
        if !status.present { return "clé absente ou en démarrage" }
        if !status.ready { return "démarrage de la clé…" }
        switch status.link {
        case .connected:
            return "connecté à « \(status.linkSSID) »"
        case .failed:
            return "échec : \(status.linkErrorName)"
        default:
            return status.link.label.lowercased()
        }
    }

    // MARK: Menu

    func menuNeedsUpdate(_ menu: NSMenu) {
        status = Kext.status()
        menu.removeAllItems()

        let title = NSMenuItem(title: "Wi-Fi TX20U Plus", action: nil, keyEquivalent: "")
        title.attributedTitle = NSAttributedString(string: "Wi-Fi TX20U Plus",
                                                   attributes: [.font: NSFont.boldSystemFont(ofSize: 13)])
        title.isEnabled = false
        menu.addItem(title)

        menu.addItem(info(currentText()))
        if status.link == .connected {
            var parts = ["Canal \(status.linkChannel)", status.linkChannel > 14 ? "5 GHz" : "2,4 GHz"]
            if let rssi = status.networks.first(where: { $0.ssid == status.linkSSID })?.rssi, rssi > -100 {
                parts.append("\(rssi) dBm")
            }
            if let bsd = status.bsdName, let ip = ipv4Address(of: bsd) {
                parts.append("IP \(ip)")
            }
            menu.addItem(info(parts.joined(separator: " · ")))
        } else if status.link == .failed, !status.linkErrorName.isEmpty {
            menu.addItem(info(status.linkErrorName))
        }

        if status.present && status.ready {
            menu.addItem(.separator())
            if status.link == .connected || status.link.inProgress {
                menu.addItem(action("Se déconnecter", #selector(disconnect)))
                menu.addItem(.separator())
            }

            let header = info(status.scanning ? "Réseaux (recherche en cours…)" : "Réseaux")
            menu.addItem(header)
            if status.networks.isEmpty {
                menu.addItem(info("   Aucun réseau trouvé"))
            }
            for net in status.networks.prefix(20) {
                menu.addItem(networkItem(net))
            }
            let scan = action("Rechercher des réseaux", #selector(rescan))
            if status.link == .connected || status.link.inProgress || status.scanning {
                scan.isEnabled = false
                scan.toolTip = "La recherche n'est possible que déconnecté."
            }
            menu.addItem(scan)
        }

        menu.addItem(.separator())
        let auto = action("Connexion automatique", #selector(toggleAuto))
        auto.state = autoConnect ? .on : .off
        if let ssid = lastSSID {
            auto.toolTip = "Se reconnecte tout seul à « \(ssid) »."
        }
        menu.addItem(auto)

        let login = action("Ouvrir à l'ouverture de session", #selector(toggleLogin))
        login.state = SMAppService.mainApp.status == .enabled ? .on : .off
        menu.addItem(login)

        if let ssid = lastSSID {
            menu.addItem(action("Oublier « \(ssid) »", #selector(forgetLast)))
        }

        menu.addItem(.separator())
        menu.addItem(action("Quitter RTL Wi-Fi", #selector(quit), key: "q"))
    }

    private func currentText() -> String {
        if !status.present { return "Clé absente (ou en démarrage)" }
        if !status.ready { return "Démarrage de la clé…" }
        switch status.link {
        case .connected: return "Connecté à « \(status.linkSSID) »"
        case let l where l.inProgress:
            let who = pendingSSID ?? status.linkSSID
            return who.isEmpty ? l.label : "\(l.label) (« \(who) »)"
        default: return status.link.label
        }
    }

    private func info(_ text: String) -> NSMenuItem {
        let item = NSMenuItem(title: text, action: nil, keyEquivalent: "")
        item.isEnabled = false
        return item
    }

    private func action(_ title: String, _ sel: Selector, key: String = "") -> NSMenuItem {
        let item = NSMenuItem(title: title, action: sel, keyEquivalent: key)
        item.target = self
        return item
    }

    private func networkItem(_ net: Network) -> NSMenuItem {
        var title = net.ssid
        switch net.security {
        case .wpa2Personal: title += "  🔒"
        case .open: title += "  (ouvert, pas encore pris en charge)"
        case .other: title += "  (sécurité non prise en charge)"
        }
        let item = action(title, #selector(chooseNetwork(_:)))
        item.representedObject = net.ssid
        item.isEnabled = net.security == .wpa2Personal
        // Force du signal : -90 dBm (vide) à -50 dBm (plein)
        let level = max(0, min(1, Double(net.rssi + 90) / 40))
        item.image = NSImage(systemSymbolName: "wifi", variableValue: level, accessibilityDescription: nil)
        item.toolTip = "\(net.rssi) dBm, canal \(net.channel) (\(net.channel > 14 ? "5" : "2,4") GHz)"
        if status.link == .connected && status.linkSSID == net.ssid {
            item.state = .on
        }
        return item
    }

    // MARK: Actions

    @objc private func chooseNetwork(_ sender: NSMenuItem) {
        guard let ssid = sender.representedObject as? String else { return }
        if status.link == .connected && status.linkSSID == ssid { return }

        if let pw = Keychain.password(ssid) {
            startConnect(ssid: ssid, password: pw, remember: false, typed: false)
        } else if let (pw, remember) = askPassword(ssid: ssid, retry: false) {
            startConnect(ssid: ssid, password: pw, remember: remember, typed: true)
        }
    }

    private func startConnect(ssid: String, password: String, remember: Bool, typed: Bool) {
        guard let pmk = derivePMK(password: password, ssid: ssid) else { return }
        let kr = Kext.connect(ssid: ssid, pmk: pmk)
        switch kr {
        case KERN_SUCCESS:
            userDisconnected = false
            pendingSSID = ssid
            pendingPassword = typed ? password : nil
            pendingRemember = remember
            pendingSawProgress = false
            pendingSince = Date()
            if !typed { lastSSID = ssid }
        case kIOReturnNotPrivileged:
            alert("Accès refusé",
                  "Seul un compte administrateur peut changer de réseau Wi-Fi.")
        case kIOReturnNotReady:
            alert("La clé n'est pas encore prête",
                  "Réessaie dans quelques secondes.")
        default:
            alert("Connexion impossible", String(format: "Erreur du pilote : 0x%x", kr))
        }
    }

    @objc private func disconnect() {
        userDisconnected = true
        clearPending()
        Kext.disconnect()
    }

    @objc private func rescan() {
        let kr = Kext.scan()
        if kr == kIOReturnNotPrivileged {
            alert("Accès refusé", "Seul un compte administrateur peut lancer une recherche.")
        }
    }

    @objc private func toggleAuto() {
        autoConnect.toggle()
        if autoConnect {
            userDisconnected = false
            nextAutoTry = .distantPast
            autoBackoff = 15
        }
    }

    @objc private func toggleLogin() {
        do {
            if SMAppService.mainApp.status == .enabled {
                try SMAppService.mainApp.unregister()
            } else {
                try SMAppService.mainApp.register()
            }
        } catch {
            alert("Réglage impossible",
                  "macOS a refusé : \(error.localizedDescription)\n"
                  + "Vérifie Réglages Système > Général > Ouverture.")
        }
    }

    @objc private func forgetLast() {
        guard let ssid = lastSSID else { return }
        Keychain.delete(ssid)
        lastSSID = nil
    }

    @objc private func quit() {
        NSApp.terminate(nil)
    }

    // MARK: Fenêtres

    private func askPassword(ssid: String, retry: Bool) -> (String, Bool)? {
        NSApp.activate(ignoringOtherApps: true)
        let a = NSAlert()
        a.messageText = retry ? "Mot de passe incorrect pour « \(ssid) » ?"
                              : "Mot de passe Wi-Fi pour « \(ssid) »"
        a.informativeText = "Le mot de passe reste sur ce Mac : seule la clé WPA2 qui en est "
            + "dérivée est transmise au pilote."
        a.addButton(withTitle: "Se connecter")
        a.addButton(withTitle: "Annuler")

        let field = NSSecureTextField(frame: NSRect(x: 0, y: 28, width: 280, height: 24))
        field.placeholderString = "Mot de passe"
        let remember = NSButton(checkboxWithTitle: "Mémoriser ce réseau", target: nil, action: nil)
        remember.state = .on
        remember.frame = NSRect(x: 0, y: 0, width: 280, height: 20)
        let box = NSView(frame: NSRect(x: 0, y: 0, width: 280, height: 54))
        box.addSubview(field)
        box.addSubview(remember)
        a.accessoryView = box
        a.window.initialFirstResponder = field

        guard a.runModal() == .alertFirstButtonReturn else { return nil }
        let pw = field.stringValue
        field.stringValue = ""
        guard (8...63).contains(pw.utf8.count) else {
            alert("Mot de passe invalide", "Un mot de passe WPA2 fait de 8 à 63 caractères.")
            return nil
        }
        return (pw, remember.state == .on)
    }

    private func showFailure(ssid: String, reason: String, retypeOffered: Bool, typed: Bool) {
        NSApp.activate(ignoringOtherApps: true)
        let a = NSAlert()
        a.messageText = "Connexion à « \(ssid) » impossible"
        a.informativeText = reason.isEmpty ? "La box n'a pas accepté la connexion."
            : "Raison : \(reason).\nSi le mot de passe est faux, la box coupe souvent pendant l'échange de clés."
        a.addButton(withTitle: "Ressaisir le mot de passe")
        a.addButton(withTitle: "Fermer")
        guard a.runModal() == .alertFirstButtonReturn else { return }
        if let (pw, remember) = askPassword(ssid: ssid, retry: true) {
            startConnect(ssid: ssid, password: pw, remember: remember, typed: true)
        }
    }

    private func alert(_ title: String, _ text: String) {
        NSApp.activate(ignoringOtherApps: true)
        let a = NSAlert()
        a.messageText = title
        a.informativeText = text
        a.runModal()
    }
}

let app = NSApplication.shared
let delegate = AppDelegate()
app.delegate = delegate
app.setActivationPolicy(.accessory)
app.run()
