//
//  WiFiModel.swift — RTL Wi-Fi
//  RTL8852AU-macOS
//
//  State shared by the menu-bar icon and the settings window:
//  reads the kext every 2 s, auto-connect, actions.
//
//  SPDX-License-Identifier: GPL-2.0-only
//

import AppKit
import Combine
import ServiceManagement

final class WiFiModel: ObservableObject {
    static let shared = WiFiModel()

    @Published private(set) var status = KextStatus()
    @Published private(set) var knownSSIDs: [String] = []
    @Published private(set) var pendingSSID: String?
    @Published private(set) var ipAddress: String?

    private let defaults = UserDefaults.standard
    private var timer: Timer?

    // Connection requested by the user, not done yet
    private var pendingPassword: String?
    private var pendingRemember = false
    private var pendingSawProgress = false
    private var pendingSince = Date.distantPast

    // Automatic connection
    private var nextAutoTry = Date.distantPast
    private var autoBackoff: TimeInterval = 15
    private var ejecting = false
    private var userDisconnected = false     // "Disconnect": until the next choice

    // MARK: Settings

    /// "Wi-Fi" switch: off = disconnected and no reconnection.
    var wifiEnabled: Bool {
        get { defaults.object(forKey: "wifiEnabled") as? Bool ?? true }
        set {
            objectWillChange.send()
            defaults.set(newValue, forKey: "wifiEnabled")
            if newValue {
                userDisconnected = false
                nextAutoTry = .distantPast
                autoBackoff = 15
            } else {
                clearPending()
                Kext.disconnect()
            }
        }
    }

    /// Switch to a clearly stronger access point of the same network.
    var roaming: Bool {
        get { defaults.object(forKey: "roaming") as? Bool ?? true }
        set {
            objectWillChange.send()
            defaults.set(newValue, forKey: "roaming")
        }
    }

    var autoConnect: Bool {
        get { defaults.object(forKey: "autoConnect") as? Bool ?? true }
        set {
            objectWillChange.send()
            defaults.set(newValue, forKey: "autoConnect")
            if newValue {
                nextAutoTry = .distantPast
                autoBackoff = 15
            }
        }
    }

    var lastSSID: String? {
        get { defaults.string(forKey: "lastSSID") }
        set { objectWillChange.send(); defaults.set(newValue, forKey: "lastSSID") }
    }

    private lazy var loginEnabled = SMAppService.mainApp.status == .enabled

    var launchAtLogin: Bool {
        get { loginEnabled }
        set {
            objectWillChange.send()
            defer { loginEnabled = SMAppService.mainApp.status == .enabled }
            do {
                if newValue { try SMAppService.mainApp.register() }
                else { try SMAppService.mainApp.unregister() }
            } catch {
                Prompts.alert(L("Could not change this setting"),
                              L("macOS refused: %@\nCheck System Settings > General > Login Items.",
                                error.localizedDescription))
            }
        }
    }

    // MARK: Derived views

    var connectedNetwork: Network? {
        guard status.link == .connected else { return nil }
        return status.networks.first { $0.ssid == status.linkSSID }
            ?? Network(ssid: status.linkSSID, rssi: -100, channel: status.linkChannel,
                       security: .wpa2Personal)
    }

    var connectingSSID: String? {
        guard status.link.inProgress else { return nil }
        return pendingSSID ?? (status.linkSSID.isEmpty ? lastSSID : status.linkSSID)
    }

    var knownNetworksInRange: [Network] {
        status.networks.filter { knownSSIDs.contains($0.ssid) && $0.ssid != status.linkSSID }
    }

    var otherNetworks: [Network] {
        status.networks.filter { !knownSSIDs.contains($0.ssid) && $0.ssid != status.linkSSID }
    }

    enum Summary { case off, absent, starting, connected, connecting, failed, idle }

    var summary: Summary {
        if !wifiEnabled { return .off }
        if !status.present { return .absent }
        if !status.ready { return .starting }
        switch status.link {
        case .connected: return .connected
        case .failed, .disconnected: return .failed
        case let l where l.inProgress: return .connecting
        default: return .idle
        }
    }

    var summaryText: String {
        switch summary {
        case .off: return L("Wi-Fi Off")
        case .absent: return L("Wi-Fi adapter not found")
        case .starting: return L("Starting the adapter…")
        case .connected: return L("Connected to “%@”", status.linkSSID)
        case .connecting:
            if let s = connectingSSID { return L("Connecting to “%@”…", s) }
            return status.link.label
        case .failed:
            return status.linkErrorName.isEmpty ? status.link.label
                : L("Failed: %@", status.linkErrorName)
        case .idle: return L("Not connected")
        }
    }

    // MARK: Loop

    func start() {
        refresh()
        timer = Timer.scheduledTimer(withTimeInterval: 2, repeats: true) { [weak self] _ in
            self?.refresh()
        }
    }

    func refresh() {
        status = Kext.status()
        knownSSIDs = Keychain.savedSSIDs()
        ipAddress = status.bsdName.flatMap(ipv4Address(of:))
        if !status.present {
            ejectZeroCDIfNeeded()
        }
        followPending()
        syncCountry()
        roamIfNeeded()
        autoConnectIfNeeded()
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
                knownSSIDs = Keychain.savedSSIDs()
            }
            if knownSSIDs.contains(ssid) {
                lastSSID = ssid
            }
            autoBackoff = 15
            clearPending()
        } else if settled && (status.link == .failed || status.link == .disconnected) {
            let reason = status.linkErrorName
            clearPending()
            DispatchQueue.main.async { self.offerRetry(ssid: ssid, reason: reason) }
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
        guard wifiEnabled, autoConnect, !userDisconnected, pendingSSID == nil,
              status.present, status.ready,
              status.link == .idle || status.link == .failed || status.link == .disconnected,
              Date() >= nextAutoTry else { return }

        // Last network first, otherwise the known network with the best signal
        let candidates = ([lastSSID].compactMap { $0 } + knownNetworksInRange.map(\.ssid))
            .filter { knownSSIDs.contains($0) }
        guard let ssid = candidates.first else { return }

        nextAutoTry = Date().addingTimeInterval(autoBackoff)
        autoBackoff = min(autoBackoff * 2, 300)
        guard let pw = Keychain.password(ssid), let pmk = derivePMK(password: pw, ssid: ssid) else { return }
        if Kext.connect(ssid: ssid, pmk: pmk) == KERN_SUCCESS {
            pendingSSID = ssid
            pendingPassword = nil
            pendingRemember = false
            pendingSawProgress = false
            pendingSince = Date()
            // Automatic reconnection failed: no window
            silentPending = true
        }
    }

    private var silentPending = false

    private func isOpen(_ ssid: String) -> Bool {
        status.networks.first { $0.ssid == ssid }?.security == .open
    }

    private func offerRetry(ssid: String, reason: String) {
        if silentPending {
            silentPending = false
            return
        }
        if isOpen(ssid) {
            Prompts.alert(L("Could not join “%@”", ssid), reason)
            return
        }
        if Prompts.failure(ssid: ssid, reason: reason),
           let (pw, remember) = Prompts.password(ssid: ssid, retry: true) {
            startConnect(ssid: ssid, password: pw, remember: remember, typed: true)
        }
    }

    // MARK: Roaming (the kext finds the AP, the app has the password)

    private var roamSeqSeen: Int?
    private var lastRoam = Date.distantPast

    private func roamIfNeeded() {
        let st = status
        defer { roamSeqSeen = st.roamSeq }
        guard let seen = roamSeqSeen, st.roamSeq != seen, roaming, wifiEnabled,
              st.link == .connected, pendingSSID == nil,
              st.roamBSSID != st.linkBSSID, st.roamBSSID != "00:00:00:00:00:00",
              !st.linkSSID.isEmpty, Date().timeIntervalSince(lastRoam) > 60 else { return }
        let ssid = st.linkSSID
        var pmk: Data?
        if !st.linkOpen {
            guard let pw = Keychain.password(ssid), let k = derivePMK(password: pw, ssid: ssid)
            else { return }    // password not remembered: stay
            pmk = k
        }
        lastRoam = Date()
        if Kext.connect(ssid: ssid, pmk: pmk, bssid: st.roamBSSID) == KERN_SUCCESS {
            pendingSSID = ssid
            pendingPassword = nil
            pendingRemember = false
            pendingSawProgress = false
            pendingSince = Date()
            silentPending = true    // a failure is handled by auto-reconnect
        }
    }

    // MARK: Country (regulatory rules follow the Mac's region)

    private var nextCountryTry = Date.distantPast

    private func syncCountry() {
        guard status.present, status.ready, Date() >= nextCountryTry,
              let cc = Locale.current.region?.identifier, cc.count == 2,
              cc.uppercased() != status.country else { return }
        nextCountryTry = Date().addingTimeInterval(60)
        Kext.setCountry(cc.uppercased())
    }

    // MARK: Actions

    func join(_ ssid: String) {
        if status.link == .connected && status.linkSSID == ssid { return }
        if !wifiEnabled { wifiEnabled = true }
        userDisconnected = false
        if isOpen(ssid) {
            startConnect(ssid: ssid, password: nil, remember: false, typed: false)
        } else if let pw = Keychain.password(ssid) {
            startConnect(ssid: ssid, password: pw, remember: false, typed: false)
        } else if let (pw, remember) = Prompts.password(ssid: ssid, retry: false) {
            startConnect(ssid: ssid, password: pw, remember: remember, typed: true)
        }
    }

    /// password nil: open network.
    /// Network typed by hand (hidden network).
    func joinOther() {
        guard let (ssid, pw, remember) = Prompts.otherNetwork() else { return }
        if !wifiEnabled { wifiEnabled = true }
        userDisconnected = false
        startConnect(ssid: ssid, password: pw, remember: remember, typed: pw != nil)
    }

    private func startConnect(ssid: String, password: String?, remember: Bool, typed: Bool) {
        let kr: kern_return_t
        if let password = password {
            guard let pmk = derivePMK(password: password, ssid: ssid) else { return }
            kr = Kext.connect(ssid: ssid, pmk: pmk)
        } else {
            kr = Kext.connectOpen(ssid: ssid)
        }
        switch kr {
        case KERN_SUCCESS:
            silentPending = false
            pendingSSID = ssid
            pendingPassword = typed ? password : nil
            pendingRemember = remember
            pendingSawProgress = false
            pendingSince = Date()
            if !typed { lastSSID = ssid }
        case kIOReturnNotPrivileged:
            Prompts.alert(L("Access denied"), L("Only an administrator account can change the Wi-Fi network."))
        case kIOReturnNotReady:
            Prompts.alert(L("The adapter is not ready yet"), L("Try again in a few seconds."))
        case kIOReturnNoDevice:
            Prompts.alert(L("Wi-Fi adapter not found"), L("Plug in the TP-Link Archer TX20U Plus adapter."))
        default:
            Prompts.alert(L("Could not connect"), L("Driver error: 0x%x", kr))
        }
        refresh()
    }

    func disconnect() {
        clearPending()
        userDisconnected = true     // otherwise auto-reconnect would start again
        Kext.disconnect()
        refresh()
    }

    func scan() {
        if Kext.scan() == kIOReturnNotPrivileged {
            Prompts.alert(L("Access denied"), L("Only an administrator account can search for networks."))
        }
        refresh()
    }

    var canScan: Bool {
        status.present && status.ready && !status.scanning && !status.link.inProgress
    }

    func forget(_ ssid: String) {
        Keychain.delete(ssid)
        if lastSSID == ssid { lastSSID = nil }
        knownSSIDs = Keychain.savedSSIDs()
    }
}
