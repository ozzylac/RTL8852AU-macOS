//
//  SettingsView.swift — RTL Wi-Fi
//  RTL8852AU-macOS
//
//  "Wi-Fi" window in the style of System Settings (grouped form).
//
//  SPDX-License-Identifier: GPL-2.0-only
//

import AppKit
import SwiftUI

// MARK: - Window

final class SettingsWindowController: NSWindowController, NSWindowDelegate {
    static let shared = SettingsWindowController()

    private init() {
        let host = NSHostingController(rootView: SettingsView().environmentObject(WiFiModel.shared))
        let window = NSWindow(contentViewController: host)
        window.title = L("Wi-Fi")
        window.styleMask = [.titled, .closable, .miniaturizable, .resizable]
        window.setContentSize(NSSize(width: 580, height: 660))
        window.contentMinSize = NSSize(width: 520, height: 420)
        window.isReleasedWhenClosed = false
        window.setFrameAutosaveName("RTLWiFiSettings")
        super.init(window: window)
        window.delegate = self
    }

    required init?(coder: NSCoder) { fatalError() }

    func show() {
        // Behaves like a regular app while the window is open (Dock, Cmd-Tab)
        NSApp.setActivationPolicy(.regular)
        if window?.isVisible != true { window?.center() }
        showWindow(nil)
        window?.makeKeyAndOrderFront(nil)
        NSApp.activate(ignoringOtherApps: true)
        WiFiModel.shared.refresh()
    }

    func windowWillClose(_ notification: Notification) {
        NSApp.setActivationPolicy(.accessory)
    }
}

// MARK: - Shared elements

struct WiFiBadge: View {
    var body: some View {
        RoundedRectangle(cornerRadius: 6, style: .continuous)
            .fill(LinearGradient(colors: [Color(red: 0.25, green: 0.6, blue: 1), Color(red: 0.05, green: 0.4, blue: 0.95)],
                                 startPoint: .top, endPoint: .bottom))
            .frame(width: 26, height: 26)
            .overlay(Image(systemName: "wifi").font(.system(size: 13, weight: .semibold)).foregroundColor(.white))
    }
}

struct SignalIcon: View {
    let rssi: Int
    var body: some View {
        // -90 dBm (empty) to -50 dBm (full)
        let level = max(0.05, min(1, Double(rssi + 90) / 40))
        Image(systemName: "wifi", variableValue: level)
            .foregroundColor(.secondary)
            .help("\(rssi) dBm")
    }
}

func bandText(_ channel: Int) -> String { channel > 14 ? L("5 GHz") : L("2.4 GHz") }

// MARK: - Vue principale

struct SettingsView: View {
    @EnvironmentObject var model: WiFiModel
    @ObservedObject private var updater = Updater.shared
    @State private var showDetails = false

    var body: some View {
        Form {
            mainSection
            if model.wifiEnabled && model.status.present && model.status.ready {
                knownSection
                otherSection
            }
            optionsSection
            deviceSection
        }
        .formStyle(.grouped)
        .sheet(isPresented: $showDetails) {
            DetailsView(isPresented: $showDetails).environmentObject(model)
        }
    }

    // Switch, state, current network
    private var mainSection: some View {
        Section {
            HStack(alignment: .center, spacing: 10) {
                WiFiBadge()
                Text(L("Wi-Fi"))
                Spacer()
                Toggle("", isOn: Binding(get: { model.wifiEnabled }, set: { model.wifiEnabled = $0 }))
                    .toggleStyle(.switch).labelsHidden()
                    .controlSize(.regular)
                    .tint(.accentColor)
            }

            if let net = model.connectedNetwork {
                HStack(spacing: 8) {
                    VStack(alignment: .leading, spacing: 2) {
                        Text(net.ssid)
                        HStack(spacing: 5) {
                            Circle().fill(Color.green).frame(width: 7, height: 7)
                            Text(L("Connected")).font(.callout).foregroundColor(.secondary)
                        }
                    }
                    Spacer()
                    Image(systemName: "lock.fill").foregroundColor(.secondary).font(.caption)
                    SignalIcon(rssi: net.rssi)
                    Button(L("Details…")) { showDetails = true }
                }
            } else {
                HStack {
                    HStack(spacing: 6) {
                        Circle().fill(dotColor).frame(width: 8, height: 8)
                        Text(model.summaryText).foregroundColor(.secondary)
                    }
                    Spacer()
                    if model.summary == .connecting {
                        ProgressView().controlSize(.small)
                    }
                }
            }
        }
    }

    private var dotColor: Color {
        switch model.summary {
        case .connected: return .green
        case .connecting, .starting: return .orange
        case .idle: return .gray
        default: return .red
        }
    }

    // Remembered networks
    @ViewBuilder private var knownSection: some View {
        let known = model.knownSSIDs.filter { $0 != model.status.linkSSID || model.status.link != .connected }
        if !known.isEmpty {
            Section(L("Known Networks")) {
                ForEach(known, id: \.self) { ssid in
                    let net = model.status.networks.first { $0.ssid == ssid }
                    NetworkRow(ssid: ssid, network: net, known: true)
                }
            }
        }
    }

    // Networks in range
    private var otherSection: some View {
        Section {
            if model.otherNetworks.isEmpty {
                Text(model.status.scanning ? L("Searching…") : L("No other networks"))
                    .foregroundColor(.secondary)
            }
            ForEach(model.otherNetworks) { net in
                NetworkRow(ssid: net.ssid, network: net, known: false)
            }
        } header: {
            HStack {
                Text(L("Other Networks"))
                Spacer()
                Button(L("Other…")) { model.joinOther() }
                    .controlSize(.small)
                    .disabled(!(model.status.present && model.status.ready))
                    .help(L("Join Other Network…"))
                if model.status.scanning {
                    ProgressView().controlSize(.small)
                } else {
                    Button(L("Search")) { model.scan() }
                        .controlSize(.small)
                        .disabled(!model.canScan)
                        .help(model.canScan ? L("Search for networks in range")
                              : L("Wait until the connection is finished."))
                }
            }
        }
    }

    private var optionsSection: some View {
        Section {
            Toggle(L("Reconnect automatically"),
                   isOn: Binding(get: { model.autoConnect }, set: { model.autoConnect = $0 }))
            Toggle(L("Switch to a stronger access point"),
                   isOn: Binding(get: { model.roaming }, set: { model.roaming = $0 }))
            Toggle(L("Launch when the Mac starts"),
                   isOn: Binding(get: { model.launchAtLogin }, set: { model.launchAtLogin = $0 }))
            Toggle(L("Check for updates"),
                   isOn: Binding(get: { updater.enabled }, set: { updater.enabled = $0 }))
            if let v = updater.available {
                HStack {
                    Text(L("Version %@ is available.", v))
                    Spacer()
                    Button(L("Download")) { NSWorkspace.shared.open(Updater.releasesPage) }
                        .controlSize(.small)
                }
            }
        }
    }

    private var deviceSection: some View {
        Section {
            LabeledContent(L("Adapter"), value: "Realtek RTL8832AU (802.11a/b/g/n/ac/ax)")
            LabeledContent(L("Adapter status"), value: deviceState)
            if let bsd = model.status.bsdName {
                LabeledContent(L("Interface"), value: bsd)
            }
            if !model.status.macAddress.isEmpty {
                LabeledContent(L("MAC address"), value: model.status.macAddress)
                    .textSelection(.enabled)
            }
        } header: {
            Text(L("Hardware"))
        } footer: {
            Text(String(format: L("Made by %@ · version %@"), "ozzylac",
                        Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "?"))
                .font(.footnote).foregroundColor(.secondary)
                .frame(maxWidth: .infinity, alignment: .center)
                .padding(.top, 8)
        }
    }

    private var deviceState: String {
        if !model.status.present { return L("Not found (or installer disc not ejected yet)") }
        if !model.status.ready { return L("Starting…") }
        return L("Ready")
    }
}

// MARK: - Network row

struct NetworkRow: View {
    @EnvironmentObject var model: WiFiModel
    let ssid: String
    let network: Network?
    let known: Bool
    @State private var hover = false

    var body: some View {
        HStack(spacing: 8) {
            VStack(alignment: .leading, spacing: 1) {
                Text(ssid).foregroundColor(inRange ? .primary : .secondary)
                if let note = note {
                    Text(note).font(.caption).foregroundColor(.secondary)
                }
            }
            Spacer()
            if connecting {
                ProgressView().controlSize(.small)
            } else if hover && supported && inRange {
                Button(L("Join")) { model.join(ssid) }
                    .controlSize(.small)
            }
            if network?.security != .open {
                Image(systemName: "lock.fill").foregroundColor(.secondary).font(.caption)
            }
            if let net = network {
                SignalIcon(rssi: net.rssi)
            } else {
                Image(systemName: "wifi.slash").foregroundColor(.secondary.opacity(0.5))
            }
            if known {
                Menu {
                    Button(L("Join")) { model.join(ssid) }.disabled(!inRange)
                    Divider()
                    Button(L("Forget This Network")) { model.forget(ssid) }
                } label: {
                    Image(systemName: "ellipsis.circle")
                }
                .menuStyle(.borderlessButton)
                .menuIndicator(.hidden)
                .fixedSize()
            }
        }
        .contentShape(Rectangle())
        .onHover { hover = $0 }
        .onTapGesture(count: 2) { if supported && inRange { model.join(ssid) } }
    }

    private var inRange: Bool { network != nil }
    private var supported: Bool { network.map { $0.security != .other } ?? known }
    private var connecting: Bool { model.connectingSSID == ssid }

    private var note: String? {
        guard let net = network else { return known ? L("Out of range") : nil }
        switch net.security {
        case .wpa2Personal, .open: return L("%@ · channel %d", bandText(net.channel), net.channel)
        case .other: return L("Security not supported (WPA3 only, enterprise…)")
        }
    }
}

// MARK: - Connected network details

func signalQuality(_ rssi: Int) -> String {
    switch rssi {
    case (-55)...: return L("Excellent")
    case (-67)...: return L("Good")
    case (-75)...: return L("Fair")
    default: return L("Weak")
    }
}

struct DetailsView: View {
    @EnvironmentObject var model: WiFiModel
    @Binding var isPresented: Bool

    var body: some View {
        let st = model.status
        let net = model.connectedNetwork
        VStack(spacing: 0) {
            HStack(spacing: 10) {
                WiFiBadge()
                VStack(alignment: .leading) {
                    Text(net?.ssid ?? L("Not connected")).font(.headline)
                    Text(net == nil ? "" : L("Connected")).font(.callout).foregroundColor(.secondary)
                }
                Spacer()
            }
            .padding([.horizontal, .top], 20)

            Form {
                Section {
                    LabeledContent(L("Security"), value: st.linkOpen ? L("None") : L("WPA2 Personal (AES-CCMP)"))
                    LabeledContent(L("Channel"), value: L("%d (%@, %d MHz)", st.linkChannel, bandText(st.linkChannel), st.linkWidth))
                    if let rssi = st.linkRSSI < 0 ? st.linkRSSI : net?.rssi, rssi > -100 {
                        LabeledContent(L("Signal"), value: L("%d dBm", rssi) + " · " + signalQuality(rssi))
                    }
                    if st.linkTxRate > 0 {
                        LabeledContent(L("Current rate"),
                                       value: L("%@ Mb/s", String(format: "%.1f", Double(st.linkTxRate) / 10)))
                    }
                    if !st.linkMode.isEmpty {
                        LabeledContent(L("Wi-Fi standard"), value: st.linkMode)
                    }
                    if st.linkRate > 0 {
                        LabeledContent(L("Maximum rate"), value: L("%d Mb/s", st.linkRate))
                    }
                    LabeledContent(L("Access point (BSSID)"), value: st.linkBSSID)
                    if !st.country.isEmpty {
                        LabeledContent(L("Country"), value: Locale.current.localizedString(forRegionCode: st.country) ?? st.country)
                    }
                }
                Section("TCP/IP") {
                    LabeledContent(L("IP address"), value: model.ipAddress ?? L("Waiting for DHCP…"))
                    LabeledContent(L("Interface"), value: st.bsdName ?? "—")
                    LabeledContent(L("MAC address"), value: st.macAddress)
                }
                Section(L("Traffic")) {
                    LabeledContent(L("Packets sent"), value: "\(st.dataTX)")
                    LabeledContent(L("Packets received"), value: "\(st.dataRX)")
                    LabeledContent(L("Packets lost"), value: "\(st.dataDropped)")
                    LabeledContent(L("Group key renewals"), value: "\(st.gtkRekeys)")
                }
            }
            .formStyle(.grouped)
            .textSelection(.enabled)

            HStack {
                if let ssid = net?.ssid, model.knownSSIDs.contains(ssid) {
                    Button(L("Forget This Network…")) {
                        model.forget(ssid)
                        model.disconnect()
                        isPresented = false
                    }
                }
                Spacer()
                Button(L("Disconnect")) {
                    model.disconnect()
                    isPresented = false
                }
                Button(L("OK")) { isPresented = false }
                    .keyboardShortcut(.defaultAction)
            }
            .padding(20)
        }
        .frame(width: 460, height: 560)
    }
}
