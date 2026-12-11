//
//  Prompts.swift — RTL Wi-Fi
//  RTL8852AU-macOS
//
//  Fenêtres d'alerte natives (mot de passe, échec, erreur).
//
//  SPDX-License-Identifier: GPL-2.0-only
//

import AppKit

enum Prompts {
    /// Demande le mot de passe ; nil si annulé. Le booléen : « Mémoriser ».
    static func password(ssid: String, retry: Bool) -> (String, Bool)? {
        NSApp.activate(ignoringOtherApps: true)
        let a = NSAlert()
        a.icon = NSImage(systemSymbolName: "wifi", accessibilityDescription: nil)
        a.messageText = retry ? "Saisis à nouveau le mot de passe de « \(ssid) »"
                              : "Le réseau Wi-Fi « \(ssid) » nécessite un mot de passe WPA2."
        a.informativeText = "Le mot de passe reste sur ce Mac : seule la clé WPA2 qui en est "
            + "dérivée est transmise au pilote."
        a.addButton(withTitle: "Se connecter")
        a.addButton(withTitle: "Annuler")

        let field = NSSecureTextField(frame: NSRect(x: 0, y: 30, width: 290, height: 24))
        field.placeholderString = "Mot de passe"
        let remember = NSButton(checkboxWithTitle: "Mémoriser ce réseau", target: nil, action: nil)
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
            alert("Mot de passe invalide", "Un mot de passe WPA2 fait de 8 à 63 caractères.")
            return nil
        }
        return (pw, remember.state == .on)
    }

    /// Échec d'une connexion demandée : true si l'utilisateur veut ressaisir.
    static func failure(ssid: String, reason: String) -> Bool {
        NSApp.activate(ignoringOtherApps: true)
        let a = NSAlert()
        a.alertStyle = .warning
        a.messageText = "Impossible de rejoindre « \(ssid) »"
        a.informativeText = reason.isEmpty ? "La box n'a pas accepté la connexion."
            : "\(reason.prefix(1).uppercased() + reason.dropFirst()).\n\n"
            + "Si le mot de passe est faux, la box coupe en général pendant l'échange de clés."
        a.addButton(withTitle: "Ressaisir le mot de passe")
        a.addButton(withTitle: "Fermer")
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
