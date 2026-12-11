# Restaurer l'EFI si le Mac ne démarre plus

Le kext `RTL8852AU.kext` est chargé par OpenCore depuis la **clé USB de boot**
(partition `EFI`). Si macOS plante au démarrage (kernel panic, blocage), on le
désactive ou on remet l'ancienne config.

Sauvegarde faite avant l'ajout du kext :

- sur la clé : `EFI/OC/config.plist.bak-20261211-150836`
- sur le Mac : `~/Developer/RTL8852AU-macOS/backups/config.plist.bak-20261211-150836`

## Depuis Windows (le plus simple si macOS ne démarre plus)

1. Démarrer sur Windows (disque interne).
2. Brancher la clé : sa partition `EFI` (FAT32) apparaît comme un lecteur
   normal dans l'Explorateur. Si elle n'a pas de lettre, l'en attribuer une
   dans **Gestion des disques**.
3. Aller dans `EFI\OC\`.
4. Renommer `config.plist` en `config.plist.casse`.
5. Copier `config.plist.bak-20261211-150836` et renommer la copie en `config.plist`.
6. Redémarrer sur la clé : on est revenu à l'état d'avant.

Variante sans remplacer le fichier : ouvrir `config.plist` dans un éditeur de
texte, chercher `RTL8852AU.kext`, et dans ce bloc changer

```xml
<key>Enabled</key>
<true/>
```

en

```xml
<key>Enabled</key>
<false/>
```

## Depuis macOS (si on arrive à démarrer)

```sh
sudo diskutil mount disk6s1          # identifiant de la clé : vérifier avec diskutil list
cd /Volumes/EFI/EFI/OC
cp config.plist config.plist.casse
cp config.plist.bak-20261211-150836 config.plist
```

Ou juste désactiver l'entrée :

```sh
cd /Volumes/EFI/EFI/OC
/usr/libexec/PlistBuddy -c "Print :Kernel:Add" config.plist | grep -n BundlePath   # repérer l'index
/usr/libexec/PlistBuddy -c "Set :Kernel:Add:9:Enabled false" config.plist           # 9 = RTL8852AU
```

## Retirer complètement le kext

1. Remettre la config d'origine (voir plus haut).
2. Supprimer le dossier `EFI/OC/Kexts/RTL8852AU.kext`.
