# RTL8852AU-macOS

Pilote macOS (kext) pour les clés USB Wi-Fi Realtek RTL8832AU / RTL8852AU,
porté depuis le pilote Linux `rtl8852au`. Cible : TP-Link Archer TX20U Plus (`2357:013f`).

Licence : GPL-2.0 (comme le pilote d'origine).

## État

- [x] Étape 1 : le kext s'attache à la clé et publie ses descripteurs USB dans ioreg (`ioreg -r -c RTL8852AU -l`)
- [x] Étape 2 : couche USB (lectures/écritures de registres) — chip id 0x50 lu sur la clé
- [x] Étape 3 : chargement du firmware, initialisation de la puce (firmware 0.14.3.0, via le code MAC Realtek)
- [x] Étape 4 : scan passif 2,4 + 5 GHz (38 canaux, ~32 s), liste des réseaux avec RSSI dans ioreg (`RTL Networks`)
- [ ] Étape 5 : connexion WPA2
- [ ] Étape 6 : interface Ethernet
- [ ] Étape 7 : appli de barre des menus

## Compilation

```sh
git submodule update --init
make
```

Produit `build/RTL8852AU.kext` (x86_64).

## Mode « CD virtuel »

La clé démarre en `0bda:1a2b` (stockage de masse « TP-Link »). Il faut éjecter
ce disque pour qu'elle passe en `2357:013f`. Le kext ne prend pas encore en charge cette bascule.

## Logs

```sh
/usr/bin/log show --last boot --predicate 'eventMessage CONTAINS "RTL8852AU"'   # messages du kext pas encore visibles : utiliser ioreg
```
