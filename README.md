# Retro6809Recomp v0.2

Prototype original, indépendant et générique de recompilation dynamique d'un sous-ensemble MC6809 sur x86-64, destiné à évoluer vers une infrastructure multi-CPU pour le matériel rétro. Il ne contient aucun code ou ressource de jeu, ni les fichiers ROM fournis par l'utilisateur.

## Ce qui fonctionne

- Génération JIT de blocs de code machine x86-64 : le décodeur sélectionne des fonctions sémantiques spécialisées pour chaque instruction au moment de la compilation. Le bloc natif appelle ensuite directement les fonctions choisies, avec leurs opérandes pré-décodés. Pas de switch opcode à chaque instruction exécutée. Ce n'est pas encore une traduction entièrement inline.
- ABI System V (Linux) et Microsoft x64 (Windows), pages mémoire RW à la création puis RX à l'exécution, sans pages RWX permanentes.
- Registres 6809 A/B, X/Y/U/S, DP, CC, PC. Instructions LDA/B, STA/B, ADDA/B, ADCA/B, SUBA/B, SBCA/B, CMPA/B, ANDA/B, EORA/B, ORA/B, BITA/B (immédiat/direct/indexé/étendu selon leur forme valide) ; INCA/B, DECA/B, CLRA/B, TSTA/B ; LDD/LDX/LDY/LDU/LDS et STD/STX/STY/STU/STS ; ADDD, SUBD, CMPD/CMPX/CMPY/CMPU/CMPS. Toutes les formes indexées documentées (217 post-octets en incluant les bits non significatifs, 39 réservés rejetés). LEAX/Y/S/U, TFR/EXG de même largeur, PSHS/PULS/PSHU/PULU, branches courtes et longues, JMP/JSR direct/indexé/étendu, BSR/LBSR/RTS, ORCC/ANDCC, NOP.
- Mémoire 64 Kio, ROM immuable, arrêt explicite si une instruction non prise en charge est rencontrée, budget de blocs, cache réutilisable. Créer un nouveau Runtime après avoir chargé une nouvelle ROM.
- Cycles comptabilisés pour le sous-ensemble pris en charge selon le modèle MC6809 (pas encore les timings HD6309 en mode natif).
- Mire vidéo originale 256 × 240 : barres de couleur, damier 1 pixel, dégradé et contour. La mire ne représente pas les graphismes d'un jeu.

## Windows 10/11 x64

1. Extraire cette archive dans un nouveau dossier.
2. Ouvrir le terminal **x64 Native Tools Command Prompt for VS** (Visual Studio Build Tools, C++) ou un terminal configuré MinGW-w64 x64.
3. Exécuter `build_windows.bat`. Ce script compile **Retro6809Recomp.exe**, lance les autotests et génère `selftest-windows.txt`.

Un workflow GitHub Actions est fourni : ajouter le contenu du dossier à un dépôt GitHub vide, y compris le dossier caché `.github`. Le workflow compile et teste sous Windows x64 ; récupérer ensuite l'artifact **Retro6809Recomp-Windows-x64**. Ne pas envoyer de ROM au dépôt.

Commandes :
```bat
Retro6809Recomp.exe --version
Retro6809Recomp.exe --selftest
Retro6809Recomp.exe --timing
Retro6809Recomp.exe --modes
Retro6809Recomp.exe --window
Retro6809Recomp.exe --fullscreen
```

Échap ferme la mire. En fenêtre, la mire est dessinée avec un agrandissement entier. En plein écran, elle est centrée au plus grand facteur entier dans le mode **déjà actif** ; le programme ne modifie pas le mode d'affichage. À 240 lignes, une sortie 256×240 occupe l'écran ; à 320×240, 32 pixels noirs de chaque côté. Pour un CRT, sélectionner au préalable une modeline 240p compatible avec le matériel, sans forcer une fréquence ou un mode non supporté. Le mode fenêtre est prévu pour les résolutions supérieures.

Le matériel documenté dans MAME utilise 6 MHz pixel clock, 384 pixels × 272 lignes au total, 256 × 240 visibles. Calcul : 6 000 000 / 384 = 15 625 Hz horizontal ; 15 625 / 272 = 57,444853 Hz vertical. Windows expose généralement une fréquence arrondie ; les modes réellement disponibles dépendent du pilote vidéo/EDID. Ce prototype ne garantit pas les timings physiques ni la synchronisation à 57,445 Hz, car il ne configure pas le CRTC et ne synchronise pas encore le rafraîchissement du rendu.

## Linux et vérification

```sh
./build_linux.sh
./Retro6809Recomp --pattern mire_256x240.ppm
```

Le test ABI Microsoft émet la même séquence d'appels x64 que sur Windows et l'exécute sous Linux via l'attribut GCC ms_abi. Cela valide le conventionnement des appels, pas les API Win32 ni un exécutable PE Windows.

L'archive générée par GitHub Actions contient le binaire Windows x64, le journal `selftest-windows.txt` et la mire. La compilation et l'exécution des tests CPU sont vérifiées dans le runner Windows ; l'affichage GDI sur un CRT réel reste à vérifier.

### Sonde optionnelle de code brut

```bat
Retro6809Recomp.exe --probe mon_programme_test.bin 0x8000 0x8000 100
```

Adresse de chargement, PC initial et budget maximal de blocs. Ce mode utilise un bus mémoire générique plat et une seule fenêtre ROM ; il ne charge ni ZIP, ni ROM set arcade, ni système complet. Il ne réalise pas de mapping de carte arcade, de banques ou de périphériques.

## Nouveautés et vérifications v0.2

- 217 cas indexés exécutés, 256 post-octets classés, 262 144 combinaisons ADC/SBC avec retenue, 363 cas limites ADDD/SUBD/CMPD.
- Cas limites mémoire 16 bits, bouclage d'adresse, pile S/U complète et arrêt atomique sur écriture ROM, transfert vers PC et timing des branches longues.
- Corrections du calcul de cycles de JMP étendu et du tampon vidéo alloué sur le tas. Tests synthétiques, pas une validation exhaustive du comportement matériel ; notamment les combinaisons auto-indexées référençant le registre source/destination et les flags indéfinis ne sont pas validés sur un vrai CPU.

## Limites / suite technique

- Aucun jeu ne démarre dans cette version ; aucun écran de jeu n'est généré. Les autotests exécutent uniquement des programmes synthétiques originaux.
- Manquent en particulier : autres instructions 6809 (opérations de décalage et mémoire, interruptions, etc.) et extensions 6309, interruptions, gestion des cycles avancée, périphériques et bus génériques à banques, CPU secondaire compatible 6801, synchronisation multi-CPU, moteur graphique et audio génériques, contrôleurs et sortie CRT synchronisée. La vidéo est simplement une mire de diagnostic.
- Aucun code MAME n'a été copié. La démarche utilise sa documentation publique pour le contexte matériel.

## Références techniques

- Driver MAME : https://github.com/mamedev/mame/blob/master/src/mame/technos/ddragon.cpp
- Motorola MC6809/MC6809E Reference Card : https://colorcomputerarchive.com/repo/Documents/Datasheets/MC6809-MC6809E%20Reference%20Card%20%28Motorola%29.pdf

- Manuel MC6809, tableau des opcodes et de l'adressage indexé : https://www.maddes.net/m6809pm/appendix_f.htm
