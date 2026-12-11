# Que faire si le Mac ne démarre plus

Le kext Wi-Fi `RTL8852AU.kext` est chargé par OpenCore depuis la **clé USB de
boot** (partition `EFI`, dossier `EFI\OC\`).

## 1. D'abord : identifier le problème

### A. L'écran reste figé sur du texte, avec en haut des lignes

```
bool ATIController::TestVRAM(PCI_REG_INDEX, bool) - FAILED at offset ...
```

et au démarrage suivant une fenêtre « rapport de problème » pour **WindowServer**.

→ C'est la **carte graphique AMD RX 580**, pas le kext Wi-Fi. C'est déjà arrivé
sans le kext. **Ne touche pas à la config.**

1. Maintiens le bouton d'alimentation jusqu'à l'arrêt.
2. **Attends 10 secondes** (arrêt complet, pas un simple redémarrage).
3. Rallume et choisis macOS normalement.

Si ça recommence souvent même après des arrêts complets : vérifier dans le BIOS
que le CSM est désactivé et l'Above 4G Decoding activé, et que la carte est
bien enfoncée et alimentée.

### B. Kernel panic, redémarrage en boucle, ou blocage avec « RTL8852AU » à l'écran

→ Probablement le kext. Désactive-le (section 2).

### C. Doute

Désactive le kext (section 2). Si le problème continue sans lui, ce n'est pas lui.

## 2. Désactiver le kext Wi-Fi

Fichiers dans `EFI\OC\` sur la clé :

| Fichier | Contenu |
|---|---|
| `config.plist` | la config utilisée au démarrage |
| `config.plist.bak-20261211-150836` | **config d'origine, SANS le kext** |
| `config.plist.casse` | config testée **AVEC le kext** (malgré son nom, elle est bonne) |

Pour désactiver : **remplacer `config.plist` par une copie de
`config.plist.bak-20261211-150836`**.

### Depuis Windows (si macOS ne démarre plus)

1. Démarrer sur Windows (disque interne).
2. Brancher la clé : sa partition `EFI` (FAT32) apparaît comme un lecteur
   normal dans l'Explorateur. Sinon, lui attribuer une lettre dans
   **Gestion des disques**.
3. Aller dans `EFI\OC\`.
4. Supprimer `config.plist`.
5. Copier `config.plist.bak-20261211-150836` et renommer la copie en `config.plist`.
6. Redémarrer sur la clé.

### Depuis macOS

```sh
cd /Volumes/EFI/EFI/OC
cp -X config.plist.bak-20261211-150836 config.plist
```

Si `/Volumes/EFI` n'existe pas, monter la clé d'abord : `diskutil list` pour
trouver la partition « EFI » de la clé de 31,5 Go, puis
`sudo diskutil mount diskXs1`.

## 3. Réactiver le kext

Même chose dans l'autre sens : remplacer `config.plist` par une copie de
`config.plist.casse`.

```sh
cd /Volumes/EFI/EFI/OC
cp -X config.plist.casse config.plist
```

**Ne pas** modifier `config.plist` à la main ou avec PlistBuddy : une erreur
dans ce fichier peut empêcher OpenCore de démarrer. Toujours recopier l'une des
deux versions ci-dessus.

## 4. Retirer complètement le kext

1. Remettre la config d'origine (section 2).
2. Supprimer le dossier `EFI\OC\Kexts\RTL8852AU.kext`.

## Copies de secours

Les mêmes configs sont aussi sur le Mac, dans
`~/Developer/RTL8852AU-macOS/backups/`.
