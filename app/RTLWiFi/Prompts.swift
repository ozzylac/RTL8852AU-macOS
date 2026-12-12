//
//  Prompts.swift — RTL Wi-Fi
//  RTL8852AU-macOS
//
//  Native alert windows (password, failure, error).
//
//  SPDX-License-Identifier: GPL-2.0-only
//

import AppKit

enum Prompts {
    /// Asks for the password; nil if cancelled. The Bool: "Remember".
    static func password(ssid: String, retry: Bool) -> (String, Bool)? {
        NSApp.activate(ignoringOtherApps: true)
        let a = NSAlert()
        a.icon = NSImage(systemSymbolName: "wifi", accessibilityDescription: nil)
        a.messageText = retry ? L("Enter the password for “%@” again", ssid)
                              : L("The Wi-Fi network “%@” requires a WPA2 password.", ssid)
        a.informativeText = L("Your password stays on this Mac: only the WPA2 key derived from it is sent to the driver.")
        a.addButton(withTitle: L("Join"))
        a.addButton(withTitle: L("Cancel"))

        let field = NSSecureTextField(frame: NSRect(x: 0, y: 30, width: 290, height: 24))
        field.placeholderString = L("Password")
        let remember = NSButton(checkboxWithTitle: L("Remember this network"), target: nil, action: nil)
        remember.state = .on
        remember.frame = NSRect(x: 0, y: 0, width: 290, height: 20)
        let box = NSView(frame: NSRect(x: 0, y: 0, width: 290, height: 56))
        box.addSubview(field)
        box.addSubview(remember)
        a.accessoryView = box
        a.window.initialFirstResponder = field

        guard a.runModal() == .alertFirstButtonReturn else { return nil }
        let pw = field.stringValue
        field.stringValue = ""
        guard (8...63).contains(pw.utf8.count) else {
            alert(L("Invalid password"), L("A WPA2 password is 8 to 63 characters long."))
            return nil
        }
        return (pw, remember.state == .on)
    }

    /// Network typed by hand (hidden network): name, password (nil: open
    /// network) and "Remember"; nil if cancelled.
    static func otherNetwork() -> (String, String?, Bool)? {
        NSApp.activate(ignoringOtherApps: true)
        let a = NSAlert()
        a.icon = NSImage(systemSymbolName: "wifi", accessibilityDescription: nil)
        a.messageText = L("Join Other Network")
        a.informativeText = L("Enter the name of the network, for example a hidden network.")
        a.addButton(withTitle: L("Join"))
        a.addButton(withTitle: L("Cancel"))

        let name = NSTextField(frame: NSRect(x: 0, y: 92, width: 290, height: 24))
        name.placeholderString = L("Network name")
        let security = NSPopUpButton(frame: NSRect(x: 0, y: 60, width: 290, height: 26), pullsDown: false)
        security.addItems(withTitles: [L("WPA2 Personal"), L("None")])
        let field = NSSecureTextField(frame: NSRect(x: 0, y: 30, width: 290, height: 24))
        field.placeholderString = L("Password")
        let remember = NSButton(checkboxWithTitle: L("Remember this network"), target: nil, action: nil)
        remember.state = .on
        remember.frame = NSRect(x: 0, y: 0, width: 290, height: 20)
        let box = NSView(frame: NSRect(x: 0, y: 0, width: 290, height: 118))
        [name, security, field, remember].forEach { box.addSubview($0) }
        a.accessoryView = box
        a.window.initialFirstResponder = name

        guard a.runModal() == .alertFirstButtonReturn else { return nil }
        let ssid = name.stringValue
        let pw = field.stringValue
        field.stringValue = ""
        guard (1...32).contains(ssid.utf8.count) else {
            alert(L("Invalid network name"), L("A network name is 1 to 32 bytes long."))
            return nil
        }
        if security.indexOfSelectedItem == 1 { return (ssid, nil, false) }
        guard (8...63).contains(pw.utf8.count) else {
            alert(L("Invalid password"), L("A WPA2 password is 8 to 63 characters long."))
            return nil
        }
        return (ssid, pw, remember.state == .on)
    }

    /// A requested connection failed: true if the user wants to retype.
    static func failure(ssid: String, reason: String) -> Bool {
        NSApp.activate(ignoringOtherApps: true)
        let a = NSAlert()
        a.alertStyle = .warning
        a.messageText = L("Could not join “%@”", ssid)
        a.informativeText = reason.isEmpty ? L("The router did not accept the connection.")
            : L("%@.\n\nIf the password is wrong, the router usually disconnects during the key exchange.", reason)
        a.addButton(withTitle: L("Enter Password Again"))
        a.addButton(withTitle: L("Close"))
        return a.runModal() == .alertFirstButtonReturn
    }

    static func alert(_ title: String, _ text: String) {
        NSApp.activate(ignoringOtherApps: true)
        let a = NSAlert()
        a.messageText = title
        a.informativeText = text
        a.runModal()
    }
}
