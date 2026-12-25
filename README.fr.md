<div align="center">

<img src="docs/br3ds-logo.png" alt="BR3DS" width="340">

### Buckshot Roulette, en natif sur Nintendo 3DS

En solo, et à 2 à 4 joueurs en sans-fil local ou par Internet.

[![Télécharger](https://img.shields.io/github/v/release/xxlplay37/BDR3DS-Multiplayer-version-?label=t%C3%A9l%C3%A9charger&color=8c2f2b)](https://github.com/xxlplay37/BDR3DS-Multiplayer-version-/releases/latest)
![Console](https://img.shields.io/badge/New%203DS%20%C2%B7%20XL%20%C2%B7%202DS%20XL-compatible-c2185b)
![Jeu](https://img.shields.io/badge/jeu-v2.2.0-7b1fa2)
![Outil](https://img.shields.io/badge/outil-Windows%20%C2%B7%20Linux-00897b)
![Fichiers du jeu](https://img.shields.io/badge/fichiers%20du%20jeu-non%20inclus-555555)

[English](README.md) · **Français**

[Installation](#installation) · [Multijoueur](#multijoueur) · [Commandes](#commandes) · [Aide](#aide) · [Développeurs](README.md#for-developers)

<br>

<img src="docs/screenshots/title.png" alt="Écran titre" width="270"> <img src="docs/screenshots/gameplay.png" alt="À toi de jouer contre le croupier" width="270"> <img src="docs/screenshots/mp-table.png" alt="Une table multijoueur à quatre" width="270">

<img src="docs/screenshots/mp-shells.png" alt="Les cartouches de la manche" width="270"> <img src="docs/screenshots/mp-code.png" alt="Un salon et son code à six caractères" width="270">

</div>

> [!IMPORTANT]
> **Il te faut ton propre jeu.** Ni ce dépôt ni ses téléchargements ne contiennent de fichier du jeu. L'outil fabrique le CIA sur ton ordinateur, à partir de ta copie de Buckshot Roulette. Ce CIA est pour toi seul : ne le partage pas.

## C'est quoi ?

Le jeu réécrit en C++ pour la 3DS : ce n'est ni un émulateur, ni du streaming. L'écran du haut montre la table, celui du bas ton côté, au stylet ou aux boutons.

- **Tout le jeu solo** : le croupier, tous les objets, Double or Nothing, les fins.
- **Multijoueur de 2 à 4**, avec des bots sur les places vides si tu veux.
- **3D stéréoscopique**, anticrénelage, ombres et vue « Split Table ».
- **Un outil à un seul bouton**, pour Windows et Linux.

C'est une version de [BR3DS de saucekid](https://github.com/saucekid/BR3DS), le portage d'origine. Ajouts ici : l'outil, tout tiré de la seule v2.2.0 du jeu, et des codes plus courts pour les tables en ligne.

## Installation

Il te faut une 3DS avec custom firmware, **ta copie de Buckshot Roulette v2.2.0**, et environ 7 Go libres pendant la conversion.

**1. Prends l'outil** dans la [dernière version](https://github.com/xxlplay37/BDR3DS-Multiplayer-version-/releases/latest) :

| | Téléchargement | Ensuite |
| --- | --- | --- |
| **Windows** 10, 11 | `BR3DS-Builder-Windows.zip` | Installe [Python](https://www.python.org/downloads/) (coche *Add python.exe to PATH*), décompresse, lance `BR3DS-Builder.bat` |
| **Linux**, Steam Deck | `BR3DS-Builder-x86_64.AppImage` | Rends-le exécutable et lance-le. Rien à installer |

**2. Fabrique le CIA.** Choisis le dossier du jeu et clique sur **Créer le CIA**. La première fois prend 10 à 20 minutes et télécharge environ 200 Mo d'outils.

<div align="center"><img src="docs/screenshots/builder.png" alt="La fenêtre du BR3DS Builder" width="440"></div>

**3. Installe-le.** Copie `br3ds.cia` sur la carte SD et ouvre-le avec FBI.

**4. Pour le son**, la console a besoin de `sdmc:/3ds/dspfirm.cdc`. S'il te manque, lance une fois l'homebrew [DSP1](https://github.com/zoogie/DSP1).

## Multijoueur

**MULTIPLAYER** sur l'écran titre, puis choisis avec qui jouer :

| | Comment les autres rejoignent | Ce qu'il faut |
| --- | --- | --- |
| **Bots only** (bots) | | Rien |
| **Local wireless** (sans-fil local) | Ils choisissent ta table dans une liste | Le jeu sur chaque console |
| **Online** (en ligne) | Ils tapent le code de ta table, par exemple `ABC-234` | [Un petit serveur relais](server/README.md), gratuit sur Cloudflare |
| **Online, by address** (par adresse) | Ils tapent ton adresse | Le port TCP 29320 ouvert sur la box de l'hôte |

La console de l'hôte gère la partie. En cas de coupure, ta place est gardée une minute. Rien n'est chiffré en ligne : choisis un pseudo que tu veux bien montrer.

> [!NOTE]
> Le multijoueur n'a été testé que sur des consoles émulées. Si tu l'essaies sur de vraies 3DS, [raconte-nous](https://github.com/xxlplay37/BDR3DS-Multiplayer-version-/issues).

## Commandes

| | |
| --- | --- |
| Choisir · Valider | Croix · **A** |
| Retour · Non | **B** |
| Utiliser un objet | Touche-le |
| Lire ce que fait un objet | Reste appuyé dessus |
| Prendre le fusil | Touche sa crosse, ou glisse vers le haut |
| Menu des joueurs (multijoueur) | **START** |
| Quitter | **START** + **SELECT** |

## Aide

<details>
<summary><b>Ça marche sur une Old 3DS ou une 2DS ?</b></summary>

C'est expérimental : textures plus petites, sons longs en qualité réduite, et 30 images par seconde au plus.
</details>

<details>
<summary><b>L'outil ne trouve pas mon jeu</b></summary>

Choisis le dossier qui contient `Buckshot Roulette.exe` (dans Steam : clic droit sur le jeu, *Gérer*, *Parcourir les fichiers locaux*). Les versions sans multijoueur sont trop anciennes : mets d'abord le jeu à jour.
</details>

<details>
<summary><b>Ça prend beaucoup de place sur mon PC</b></summary>

Le dossier de travail s'efface tout seul à la fin. Le bouton **Faire le ménage** efface aussi les outils (environ 600 Mo). Ton jeu et ton CIA restent.
</details>

<details>
<summary><b>Tu peux m'envoyer le CIA ?</b></summary>

Non : il contient les fichiers du jeu, que nous n'avons pas le droit de donner. Buckshot Roulette est sur [Steam](https://store.steampowered.com/app/2835570/Buckshot_Roulette/) et [itch.io](https://mikeklubnika.itch.io/buckshot-roulette).
</details>

Autre chose ? [Ouvre un ticket](https://github.com/xxlplay37/BDR3DS-Multiplayer-version-/issues) avec le modèle de ta console, et le `log.txt` de l'outil si le problème vient de lui.

## Crédits

- **[Mike Klubnika](https://mikeklubnika.itch.io/)** a créé Buckshot Roulette. Achète le jeu !
- **[saucekid](https://github.com/saucekid/BR3DS)** a créé BR3DS, le portage 3DS à la base de celui-ci.
- **[xxlplay37](https://github.com/xxlplay37)** : l'outil et cette version.
- Les autres programmes utilisés et leurs licences : [builder/THIRD_PARTY.md](builder/THIRD_PARTY.md).
- Fait avec beaucoup d'aide de l'IA (Claude), le portage d'origine comme cette version.

Buckshot Roulette est © Mike Klubnika. Projet de fan non officiel, sans lien avec son auteur, son éditeur ou Nintendo.
