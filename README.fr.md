# RTL8852AU-macOS

Pilote macOS (kext) pour les clés USB Wi-Fi **Realtek RTL8832AU / RTL8852AU**,
porté depuis le pilote Linux `rtl8852au`, avec une app de barre de menus.

*English version: [README.md](README.md)*

Matériel visé : **TP-Link Archer TX20U Plus** (USB `2357:013f`).
Testé sur un Mac Intel / Hackintosh sous macOS 26 (x86_64).

Pour macOS, la clé est une **carte Ethernet** (`enX`) : le système y fait son
DHCP, son DNS et son routage comme sur un câble. Le Wi-Fi lui-même (recherche,
connexion, clés) est géré par le kext et piloté par l'app **RTL Wi-Fi**.

Licence : GPL-2.0, comme le pilote Realtek d'origine.

---

## État

| Étape | Contenu | État |
|---|---|---|
| 1 | Détection de la clé, descripteurs USB | ✅ |
| 2 | Couche USB (registres, transferts bulk) | ✅ |
| 3 | Allumage de la puce + firmware (0.14.3.0) | ✅ |
| 4 | Scan passif 2,4 + 5 GHz (38 canaux, ~32 s) | ✅ |
| 5 | Connexion WPA2-Personnel (CCMP) | ✅ |
| 6 | Interface Ethernet, trafic chiffré par la puce | ✅ |
| 7 | App de barre de menus + fenêtre de réglages | ✅ |

### Ce qui marche

- Recherche des réseaux, avec signal et sécurité de chacun.
- Connexion WPA2-Personnel (AES-CCMP), échange de clés en 4 temps,
  renouvellement de la clé de groupe.
- Envoi et réception de données : chiffrement et déchiffrement faits par la puce.
- Adresse IP par DHCP, internet sans câble (testé en IPv4).
- Préférence pour le 5 GHz quand le signal est correct.
- Reconnexion automatique au démarrage et si la box coupe.
- Éjection automatique du « CD d'installation » de la clé (voir plus bas).

### Limites actuelles

- **Débit :** 802.11a/g uniquement, 20 MHz, 54 Mb/s maximum théorique
  (~20 Mb/s mesurés). Le 802.11n/ac/ax reste à faire.
- **Sécurité :** WPA2-Personnel seulement. Pas de réseau ouvert, de WEP, de
  WPA3 seul (SAE), de WPA2/3 Entreprise ni de PMF obligatoire. Une box en
  « WPA2/WPA3 mixte » fonctionne.
- **Réseaux cachés :** pas encore pris en charge.
- La recherche de réseaux n'est possible que déconnecté : elle change de canal.
- Un seul adaptateur à la fois.

---

## Organisation du dépôt

```
RTL8852AU/              le kext
  RTL8852AU.cpp/.hpp      contrôleur IOEthernetController, commandes, état publié dans ioreg
  RtlUsbIo.cpp/.hpp       accès USB (contrôle, bulk in asynchrone, bulk out)
  RtlPower.cpp/.hpp       mise sous tension de la puce
  osdep/                  couche « système » pour le code Realtek :
    osdep_macos.cpp         mémoire, verrous, USB pour la PHL
    osdep_sync.cpp          minuteurs, tâches différées, threads, événements
    rtw_core_macos.c        démarrage de la PHL (comme rtw_hw_init/start), scan, réception
    rtw_mlme_macos.c        authentification, association, WPA2, données Ethernet <-> 802.11
    rtw_wpa_crypto.c        HMAC-SHA1, PRF, AES-128, AES Key Unwrap
realtek/phl/            code Realtek (PHL, HAL, MAC, BB, RF) repris du pilote Linux
app/RTLWiFi/            l'app « RTL Wi-Fi » (Swift, AppKit + SwiftUI)
  Resources/*.lproj/      traductions (Localizable.strings)
tools/rtlctl.c          outil en ligne de commande
third_party/rtl8852au/  pilote Linux d'origine (référence)
MacKernelSDK/           en-têtes du noyau (sous-module)
```

---

## Compilation

Prérequis : Xcode (pour `clang`, `swiftc` et le SDK macOS).

```sh
git submodule update --init
make                 # build/RTL8852AU.kext
make app             # build/RTL Wi-Fi.app
make rtlctl          # build/rtlctl
```

Le kext est compilé pour x86_64. L'app est signée « ad hoc » (`codesign -s -`).

---

## Installation

### Le kext (OpenCore)

1. Monter la partition EFI de démarrage, par exemple `diskutil mount disk0s1`.
2. Copier `build/RTL8852AU.kext` dans `EFI/OC/Kexts/`.
3. Dans `config.plist`, ajouter une entrée `Kernel > Add` :
   - `BundlePath` : `RTL8852AU.kext`
   - `ExecutablePath` : `Contents/MacOS/RTL8852AU`
   - `PlistPath` : `Contents/Info.plist`
   - `Enabled` : `true`
4. Éteindre complètement le Mac, puis le rallumer.

Avant de modifier l'EFI, garde une copie de la configuration qui démarre.
`RESTAURER-EFI.md` explique quoi faire si le Mac ne démarre plus.

Le kext dépend de : `IOUSBHostFamily`, `IONetworkingFamily`, `kpi.iokit`,
`kpi.libkern`, `kpi.mach`, `kpi.bsd` (aucune KPI privée).

### L'app

```sh
cp -R "build/RTL Wi-Fi.app" /Applications/
open "/Applications/RTL Wi-Fi.app"
```

Puis, dans sa fenêtre, activer **Lancer au démarrage du Mac**.

---

## Utilisation

### Avec l'app RTL Wi-Fi

- **Icône Wi-Fi dans la barre de menus :** l'état de la connexion, les réseaux
  à portée, se déconnecter, et « Réglages Wi-Fi… ».
- **Fenêtre Wi-Fi**, dans le style des Réglages Système :
  - l'interrupteur Wi-Fi ;
  - le réseau actuel, avec « Détails… » (IP, canal, signal, MAC, trafic) ;
  - les réseaux connus et les autres réseaux, avec « Rechercher » ;
  - **Reconnexion automatique** et **Lancer au démarrage du Mac**.
- **Rejoindre un réseau :** clic sur son nom, puis le mot de passe une seule fois.

L'app est en anglais par défaut et traduite en français, espagnol, italien,
allemand, portugais et néerlandais. Elle suit la langue de macOS.

Piloter le Wi-Fi demande un **compte administrateur** : le kext refuse les
commandes des autres comptes.

### Mot de passe et sécurité

- Le mot de passe Wi-Fi **ne quitte jamais l'app** et n'entre jamais dans le
  noyau. L'app calcule la clé WPA2 (PMK = PBKDF2-SHA1(mot de passe, SSID,
  4096 tours, 32 octets)) et n'envoie que cette clé au kext.
- Les mots de passe mémorisés sont dans le **trousseau** de la session
  (service « RTL8852AU Wi-Fi »).
- Le kext ne publie jamais de clé dans le registre IOKit et les efface à la
  déconnexion.

### En ligne de commande (`rtlctl`)

```sh
rtlctl status                                    # état, réseau, compteurs
rtlctl scan                                      # réseaux vus au dernier scan
sudo rtlctl connect "Nom du réseau"              # demande le mot de passe
pbpaste | sudo rtlctl connect "Nom du réseau" -  # mot de passe depuis le presse-papiers
sudo rtlctl disconnect
```

---

## Le « CD d'installation » de la clé

À la mise sous tension, la TX20U Plus se présente comme un lecteur de CD
(`0bda:1a2b`, disque « TP-Link ») qui contient le pilote Windows. Tant que ce
disque n'est pas éjecté, la partie Wi-Fi (`2357:013f`) n'existe pas.

**L'app l'éjecte toute seule.** Sans l'app :

```sh
diskutil list external        # repérer le disque « TP-Link »
diskutil eject /dev/diskN
```

---

## Diagnostic

Le kext publie son état dans le registre IOKit :

```sh
ioreg -r -c RTL8852AU -l -w0 | grep '"RTL '
```

| Propriété | Contenu |
|---|---|
| `RTL Core Step` / `RTL Core Status` | démarrage de la puce (`6` / `0` = prête) |
| `RTL Scan State` | 0 rien, 1 en attente, 2 en cours, 3 fini, 4 échec |
| `RTL Network List` | réseaux vus (SSID, BSSID, canal, signal, sécurité) |
| `RTL Link State Name` | inactif, authentification, association, échange de clés, connecté… |
| `RTL Link Error` / `RTL Link Status Code` | raison d'un échec, code 802.11 de la box |
| `RTL Data TX` / `RTL Data RX` | paquets de données envoyés et reçus |
| `RTL BSD Name` | interface réseau (`enX`) |
| `RTL Log` | derniers messages du kext et du code Realtek |

Les textes contenant des accents s'affichent mal avec `ioreg` en mode texte.
Pour les lire :

```sh
ioreg -r -c RTL8852AU -a | plutil -extract 0."RTL Log" json -o - -
```

Après un plantage, les rapports de panique du noyau sont dans
`/Library/Logs/DiagnosticReports/Kernel-*.panic`.

---

## Notes techniques

- **Code Realtek :** la PHL tourne telle quelle, compilée avec
  `CONFIG_RTL8852A CONFIG_USB_HCI CONFIG_PHL_ARCH CONFIG_CMD_DISP
  CONFIG_WIFI_6 CONFIG_RX_PSTS_PER_PKT`. La connexion suit le chemin
  « sans répartiteur » du pilote Linux (`CONFIG_STA_CMD_DISPR` absent).
- **Émission :** le kext écrit l'en-tête 802.11 et l'en-tête CCMP (numéro de
  paquet). La puce chiffre et ajoute le MIC (`sec_hw_enc`), comme
  `fill_txreq_mdata()` sous Linux.
- **Réception :** la puce déchiffre et laisse l'en-tête CCMP et le MIC.
  Le kext les retire, ainsi que l'en-tête LLC/SNAP, puis remet une trame
  Ethernet à macOS.
- **Tâches différées :** tous les `thread_call` utilisent
  `THREAD_CALL_OPTIONS_ONCE`. Sans cette option, une tâche relancée pendant
  qu'elle tourne démarre un nouveau thread, et la tâche d'envoi USB en a
  empilé jusqu'à la panique « thread_call group 'high' reached max thread cap ».
- **5 GHz :** les balises n'ont pas toujours d'élément de canal (DS
  Parameter Set). Le canal est alors lu dans l'élément HT Operation, et le
  canal d'écoute n'est utilisé que pendant un scan.

---

## Crédits

- Pilote Linux d'origine et code PHL/HAL : Realtek (GPL-2.0).
- En-têtes du noyau : [MacKernelSDK](https://github.com/acidanthera/MacKernelSDK) (acidanthera).

---

<p align="center">Réalisé par <a href="https://github.com/ozzylac">ozzylac</a> · version 0.0.1</p>
