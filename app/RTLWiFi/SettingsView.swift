//
//  SettingsView.swift — RTL Wi-Fi
//  RTL8852AU-macOS
//
//  Fenêtre « Wi-Fi » dans le style des Réglages Système (formulaire groupé).
//
//  SPDX-License-Identifier: GPL-2.0-only
//

import AppKit
import SwiftUI

// MARK: - Fenêtre

final class SettingsWindowController: NSWindowController, NSWindowDelegate {
    static let shared = SettingsWindowController()

    private init() {
        let host = NSHostingController(rootView: SettingsView().environmentObject(WiFiModel.shared))
        let window = NSWindow(contentViewController: host)
        window.title = "Wi-Fi"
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
        // Comme une vraie app tant que la fenêtre est ouverte (Dock, Cmd-Tab)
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

// MARK: - Éléments communs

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
        // -90 dBm (vide) à -50 dBm (plein)
        let level = max(0.05, min(1, Double(rssi + 90) / 40))
        Image(systemName: "wifi", variableValue: level)
            .foregroundColor(.secondary)
            .help("\(rssi) dBm")
    }
}

func bandText(_ channel: Int) -> String { channel > 14 ? "5 GHz" : "2,4 GHz" }

// MARK: - Vue principale

struct SettingsView: View {
    @EnvironmentObject var model: WiFiModel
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

    // Interrupteur, état, réseau actuel
    private var mainSection: some View {
        Section {
            HStack(alignment: .top, spacing: 10) {
                WiFiBadge()
                VStack(alignment: .leading, spacing: 2) {
                    Text("Wi-Fi").font(.body)
                    Text("Clé USB TP-Link Archer TX20U Plus. Choisis un réseau ci-dessous ; "
                         + "le mot de passe est gardé dans ton trousseau.")
                        .font(.callout).foregroundColor(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
                Spacer()
                Toggle("", isOn: Binding(get: { model.wifiEnabled }, set: { model.wifiEnabled = $0 }))
                    .toggleStyle(.switch).labelsHidden()
            }

            if let net = model.connectedNetwork {
                HStack(spacing: 8) {
                    VStack(alignment: .leading, spacing: 2) {
                        Text(net.ssid)
                        HStack(spacing: 5) {
                            Circle().fill(Color.green).frame(width: 7, height: 7)
                            Text("Connecté").font(.callout).foregroundColor(.secondary)
                        }
                    }
                    Spacer()
                    Image(systemName: "lock.fill").foregroundColor(.secondary).font(.caption)
                    SignalIcon(rssi: net.rssi)
                    Button("Détails…") { showDetails = true }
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

    // Réseaux mémorisés
    @ViewBuilder private var knownSection: some View {
        let known = model.knownSSIDs.filter { $0 != model.status.linkSSID || model.status.link != .connected }
        if !known.isEmpty {
            Section("Réseaux connus") {
                ForEach(known, id: \.self) { ssid in
                    let net = model.status.networks.first { $0.ssid == ssid }
                    NetworkRow(ssid: ssid, network: net, known: true)
                }
            }
        }
    }

    // Réseaux à portée
    private var otherSection: some View {
        Section {
            if model.otherNetworks.isEmpty {
                Text(model.status.scanning ? "Recherche…" : "Aucun autre réseau")
                    .foregroundColor(.secondary)
            }
            ForEach(model.otherNetworks) { net in
                NetworkRow(ssid: net.ssid, network: net, known: false)
            }
        } header: {
            HStack {
                Text("Autres réseaux")
                Spacer()
                if model.status.scanning {
                    ProgressView().controlSize(.small)
                } else {
                    Button("Rechercher") { model.scan() }
                        .controlSize(.small)
                        .disabled(!model.canScan)
                        .help(model.canScan ? "Rechercher les réseaux à portée"
                              : "La recherche n'est possible que déconnecté.")
                }
            }
        }
    }

    private var optionsSection: some View {
        Section {
            Toggle(isOn: Binding(get: { model.autoConnect }, set: { model.autoConnect = $0 })) {
                VStack(alignment: .leading, spacing: 2) {
                    Text("Rejoindre automatiquement les réseaux connus")
                    Text("Au démarrage, ou si la box coupe, le Mac se reconnecte tout seul.")
                        .font(.callout).foregroundColor(.secondary)
                }
            }
            Toggle(isOn: Binding(get: { model.launchAtLogin }, set: { model.launchAtLogin = $0 })) {
                VStack(alignment: .leading, spacing: 2) {
                    Text("Ouvrir à l'ouverture de session")
                    Text("Nécessaire pour la connexion automatique au démarrage du Mac.")
                        .font(.callout).foregroundColor(.secondary)
                }
            }
        }
    }

    private var deviceSection: some View {
        Section("Matériel") {
            LabeledContent("Adaptateur", value: "Realtek RTL8832AU (802.11a/b/g)")
            LabeledContent("État de la clé", value: deviceState)
            if let bsd = model.status.bsdName {
                LabeledContent("Interface", value: bsd)
            }
            if !model.status.macAddress.isEmpty {
                LabeledContent("Adresse MAC", value: model.status.macAddress)
                    .textSelection(.enabled)
            }
        }
    }

    private var deviceState: String {
        if !model.status.present { return "Absente (ou CD d'installation pas encore éjecté)" }
        if !model.status.ready { return "Démarrage…" }
        return "Prête"
    }
}

// MARK: - Ligne de réseau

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
                Button("Se connecter") { model.join(ssid) }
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
                    Button("Se connecter") { model.join(ssid) }.disabled(!inRange)
                    Divider()
                    Button("Oublier ce réseau") { model.forget(ssid) }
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
    private var supported: Bool { network.map { $0.security == .wpa2Personal } ?? known }
    private var connecting: Bool { model.connectingSSID == ssid }

    private var note: String? {
        guard let net = network else { return known ? "Hors de portée" : nil }
        switch net.security {
        case .wpa2Personal: return "\(bandText(net.channel)) · canal \(net.channel)"
        case .open: return "Réseau ouvert : pas encore pris en charge"
        case .other: return "Sécurité non prise en charge (WPA3 seul, entreprise…)"
        }
    }
}

// MARK: - Détails du réseau connecté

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
                    Text(net?.ssid ?? "Non connecté").font(.headline)
                    Text(net == nil ? "" : "Connecté").font(.callout).foregroundColor(.secondary)
                }
                Spacer()
            }
            .padding([.horizontal, .top], 20)

            Form {
                Section {
                    LabeledContent("Sécurité", value: "WPA2 Personnel (AES-CCMP)")
                    LabeledContent("Canal", value: "\(st.linkChannel) (\(bandText(st.linkChannel)), 20 MHz)")
                    if let rssi = net?.rssi, rssi > -100 {
                        LabeledContent("Signal", value: "\(rssi) dBm")
                    }
                    LabeledContent("Débit maximal", value: "54 Mb/s")
                    LabeledContent("Borne (BSSID)", value: st.linkBSSID)
                }
                Section("TCP/IP") {
                    LabeledContent("Adresse IP", value: model.ipAddress ?? "En attente (DHCP)…")
                    LabeledContent("Interface", value: st.bsdName ?? "—")
                    LabeledContent("Adresse MAC", value: st.macAddress)
                }
                Section("Trafic") {
                    LabeledContent("Paquets envoyés", value: "\(st.dataTX)")
                    LabeledContent("Paquets reçus", value: "\(st.dataRX)")
                    LabeledContent("Paquets perdus", value: "\(st.dataDropped)")
                    LabeledContent("Clé de groupe renouvelée", value: "\(st.gtkRekeys) fois")
                }
            }
            .formStyle(.grouped)
            .textSelection(.enabled)

            HStack {
                if let ssid = net?.ssid, model.knownSSIDs.contains(ssid) {
                    Button("Oublier ce réseau…") {
                        model.forget(ssid)
                        model.disconnect()
                        isPresented = false
                    }
                }
                Spacer()
                Button("Se déconnecter") {
                    model.disconnect()
                    isPresented = false
                }
                Button("OK") { isPresented = false }
                    .keyboardShortcut(.defaultAction)
            }
            .padding(20)
        }
        .frame(width: 460, height: 560)
    }
}
