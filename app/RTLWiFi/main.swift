//
//  main.swift — RTL Wi-Fi
//  RTL8852AU-macOS
//
//  App for the RTL8852AU kext (TP-Link Archer TX20U Plus): menu-bar icon
//  and a "Wi-Fi" window in the style of System Settings.
//
//  The password never leaves this app: it derives the WPA2 key
//  (PMK = PBKDF2-SHA1(password, SSID, 4096, 32)) and sends only that key
//  to the kext. It also ejects the "installer CD" the adapter shows at
//  power-on (USB 0bda:1a2b).
//
//  SPDX-License-Identifier: GPL-2.0-only
//

import AppKit
import Combine

final class AppDelegate: NSObject, NSApplicationDelegate, NSMenuDelegate {
    private let model = WiFiModel.shared
    private var statusItem: NSStatusItem!
    private var watch: AnyCancellable?

    func applicationDidFinishLaunching(_ notification: Notification) {
        statusItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.squareLength)
        let menu = NSMenu()
        menu.delegate = self
        menu.autoenablesItems = false
        statusItem.menu = menu

        watch = model.objectWillChange
            .receive(on: RunLoop.main)
            .sink { [weak self] _ in DispatchQueue.main.async { self?.updateIcon() } }
        model.start()
        Updater.shared.start()
        updateIcon()

        // Opened by hand: show the window. At login: stay quiet.
        if !launchedAtLogin() {
            SettingsWindowController.shared.show()
        }
    }

    func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows flag: Bool) -> Bool {
        SettingsWindowController.shared.show()
        return true
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { false }

    private func launchedAtLogin() -> Bool {
        guard let event = NSAppleEventManager.shared().currentAppleEvent else { return false }
        return event.eventID == kAEOpenApplication
            && event.paramDescriptor(forKeyword: keyAEPropData)?.enumCodeValue == keyAELaunchedAsLogInItem
    }

    // MARK: Icon

    private func updateIcon() {
        let name: String
        var dim = false
        switch model.summary {
        case .connected: name = "wifi"
        case .connecting, .starting: name = "wifi"; dim = true
        case .failed: name = "wifi.exclamationmark"
        case .absent: name = "wifi.slash"; dim = true
        case .off, .idle: name = "wifi.slash"
        }
        let img = NSImage(systemSymbolName: name, accessibilityDescription: L("Wi-Fi"))
        img?.isTemplate = true
        statusItem.button?.image = img
        statusItem.button?.appearsDisabled = dim
        statusItem.button?.toolTip = L("Wi-Fi (TX20U Plus): %@", model.summaryText)
    }

    // MARK: Menu

    func menuNeedsUpdate(_ menu: NSMenu) {
        model.refresh()
        menu.removeAllItems()

        let header = NSMenuItem()
        header.view = MenuHeaderView(model: model)
        menu.addItem(header)
        menu.addItem(.separator())

        let st = model.status
        if model.wifiEnabled && st.present && st.ready {
            if let net = model.connectedNetwork {
                menu.addItem(section(L("Current Network")))
                menu.addItem(networkItem(net, connected: true))
                menu.addItem(.separator())
            }
            let known = model.knownNetworksInRange
            if !known.isEmpty {
                menu.addItem(section(L("Known Networks")))
                known.forEach { menu.addItem(networkItem($0, connected: false)) }
                menu.addItem(.separator())
            }
            menu.addItem(section(st.scanning ? L("Other Networks (searching…)") : L("Other Networks")))
            let others = model.otherNetworks.prefix(15)
            if others.isEmpty {
                menu.addItem(disabled(L("No networks")))
            }
            others.forEach { menu.addItem(networkItem($0, connected: false)) }
            menu.addItem(item(L("Join Other Network…"), #selector(joinOther)))
            if st.link == .connected || st.link.inProgress {
                menu.addItem(.separator())
                menu.addItem(item(L("Disconnect"), #selector(disconnect)))
            }
            menu.addItem(.separator())
        }

        if let v = Updater.shared.available {
            menu.addItem(item(L("Update Available (%@)…", v), #selector(openUpdate)))
        }
        menu.addItem(item(L("Wi-Fi Settings…"), #selector(openSettings), key: ","))
        menu.addItem(.separator())
        menu.addItem(item(L("Quit RTL Wi-Fi"), #selector(quit), key: "q"))
    }

    private func section(_ title: String) -> NSMenuItem {
        if #available(macOS 14.0, *) {
            return NSMenuItem.sectionHeader(title: title)
        }
        return disabled(title)
    }

    private func disabled(_ title: String) -> NSMenuItem {
        let i = NSMenuItem(title: title, action: nil, keyEquivalent: "")
        i.isEnabled = false
        return i
    }

    private func item(_ title: String, _ sel: Selector, key: String = "") -> NSMenuItem {
        let i = NSMenuItem(title: title, action: sel, keyEquivalent: key)
        i.target = self
        return i
    }

    private func networkItem(_ net: Network, connected: Bool) -> NSMenuItem {
        let i = item(net.ssid, #selector(join(_:)))
        i.representedObject = net.ssid
        i.isEnabled = net.security != .other
        let level = max(0.05, min(1, Double(net.rssi + 90) / 40))
        i.image = NSImage(systemSymbolName: "wifi", variableValue: level, accessibilityDescription: nil)
        i.toolTip = L("%d dBm · channel %d · %@", net.rssi, net.channel, bandText(net.channel))
            + (net.security == .other ? " · " + L("security not supported") : "")
        if connected { i.state = .on }
        return i
    }

    @objc private func join(_ sender: NSMenuItem) {
        if let ssid = sender.representedObject as? String { model.join(ssid) }
    }

    @objc private func disconnect() { model.disconnect() }
    @objc private func joinOther() { model.joinOther() }
    @objc private func openUpdate() { NSWorkspace.shared.open(Updater.releasesPage) }
    @objc private func openSettings() { SettingsWindowController.shared.show() }
    @objc private func quit() { NSApp.terminate(nil) }
}

/// Menu header: "Wi-Fi" + switch, like the macOS Wi-Fi menu.
final class MenuHeaderView: NSView {
    private let model: WiFiModel
    private let toggle = NSSwitch()

    init(model: WiFiModel) {
        self.model = model
        super.init(frame: NSRect(x: 0, y: 0, width: 300, height: 46))

        let title = NSTextField(labelWithString: L("Wi-Fi"))
        title.font = .boldSystemFont(ofSize: 13)
        let sub = NSTextField(labelWithString: model.summaryText)
        sub.font = .systemFont(ofSize: 11)
        sub.textColor = .secondaryLabelColor
        sub.lineBreakMode = .byTruncatingTail

        // Regular-size switch, blue when on (like AirDrop)
        toggle.state = model.wifiEnabled ? .on : .off
        toggle.controlSize = .regular
        toggle.target = self
        toggle.action = #selector(toggled)

        for v in [title, sub, toggle] as [NSView] {
            v.translatesAutoresizingMaskIntoConstraints = false
            addSubview(v)
        }
        NSLayoutConstraint.activate([
            title.leadingAnchor.constraint(equalTo: leadingAnchor, constant: 14),
            title.topAnchor.constraint(equalTo: topAnchor, constant: 5),
            sub.leadingAnchor.constraint(equalTo: title.leadingAnchor),
            sub.topAnchor.constraint(equalTo: title.bottomAnchor, constant: 1),
            sub.trailingAnchor.constraint(lessThanOrEqualTo: toggle.leadingAnchor, constant: -8),
            toggle.trailingAnchor.constraint(equalTo: trailingAnchor, constant: -14),
            toggle.centerYAnchor.constraint(equalTo: centerYAnchor),
        ])
    }

    required init?(coder: NSCoder) { fatalError() }

    @objc private func toggled() {
        model.wifiEnabled = toggle.state == .on
    }
}

let app = NSApplication.shared
let delegate = AppDelegate()
app.delegate = delegate
app.setActivationPolicy(.accessory)
app.run()
