//
//  Updater.swift — RTL Wi-Fi
//  RTL8852AU-macOS
//
//  Checks GitHub for a newer release (once a day). Only the public
//  "latest release" endpoint is read: nothing about this Mac is sent.
//
//  SPDX-License-Identifier: GPL-2.0-only
//

import Foundation

final class Updater: ObservableObject {
    static let shared = Updater()

    static let releasesPage = URL(string: "https://github.com/ozzylac/RTL8852AU-macOS/releases/latest")!
    private static let api = URL(string: "https://api.github.com/repos/ozzylac/RTL8852AU-macOS/releases/latest")!

    /// Newer version found ("0.0.3"), nil if up to date or unknown.
    @Published private(set) var available: String?

    private let defaults = UserDefaults.standard
    private var timer: Timer?

    var enabled: Bool {
        get { defaults.object(forKey: "checkUpdates") as? Bool ?? true }
        set {
            objectWillChange.send()
            defaults.set(newValue, forKey: "checkUpdates")
            if newValue { check() } else { available = nil }
        }
    }

    static var currentVersion: String {
        Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "0"
    }

    func start() {
        check()
        timer = Timer.scheduledTimer(withTimeInterval: 24 * 3600, repeats: true) { [weak self] _ in
            self?.check()
        }
    }

    func check() {
        guard enabled else { return }
        var req = URLRequest(url: Self.api, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: 20)
        req.setValue("application/vnd.github+json", forHTTPHeaderField: "Accept")
        req.setValue("RTL-WiFi", forHTTPHeaderField: "User-Agent")
        URLSession.shared.dataTask(with: req) { [weak self] data, resp, _ in
            guard let data = data, (resp as? HTTPURLResponse)?.statusCode == 200,
                  let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                  let tag = obj["tag_name"] as? String else { return }
            let latest = tag.hasPrefix("v") ? String(tag.dropFirst()) : tag
            let newer = Self.isNewer(latest, than: Self.currentVersion)
            DispatchQueue.main.async { self?.available = newer ? latest : nil }
        }.resume()
    }

    /// "0.0.10" > "0.0.9": numeric comparison, part by part.
    static func isNewer(_ a: String, than b: String) -> Bool {
        let pa = a.split(separator: ".").map { Int($0) ?? 0 }
        let pb = b.split(separator: ".").map { Int($0) ?? 0 }
        for i in 0..<max(pa.count, pb.count) {
            let x = i < pa.count ? pa[i] : 0, y = i < pb.count ? pb[i] : 0
            if x != y { return x > y }
        }
        return false
    }
}
