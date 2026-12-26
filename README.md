# Twitch3DS

Client Twitch **non officiel** pour 2DS / 3DS (homebrew) : le stream en haut,
la navigation et le tchat en bas.

**Badges et noms** : les badges Twitch (rôles, abonnement, etc., trois au plus)
précèdent le nom, écrit avec les majuscules choisies par son auteur.

**Émoticônes** : celles de Twitch, BetterTTV, FrankerFaceZ et 7TV (globales et de
la chaîne). Les émoticônes animées affichent leur première image. Les listes et
les images arrivent après la vidéo, qui reste prioritaire.

**Titres** : toucher le nom de la chaîne pendant la lecture affiche le titre
complet. Les emojis (titres et tchat) sont les images [Twemoji](https://github.com/jdecked/twemoji),
sous licence CC BY 4.0, téléchargées à la demande.

**Langue / Language** : français ou anglais, avec le bouton « Langue / Language »
de l'onglet Compte. L'application démarre en anglais.

## Installation
1. Copier `twitch3ds.3dsx` dans `/3ds/` sur la carte SD.
2. Pour le son, le DSP doit avoir été extrait (menu Rosalina, *Dump DSP firmware*).
3. La date de la console doit être juste (vérification des certificats).

## Se connecter
Sans compte : chaînes en direct, ouverture d'une chaîne par son nom, tchat en lecture.
Avec un compte : chaînes suivies (en direct puis hors ligne), recherche et écriture dans le tchat.

1. Activer la double authentification sur le compte Twitch.
2. Sur <https://dev.twitch.tv/console/apps>, « Register Your Application » :
   nom libre (sans le mot « Twitch »), URL de redirection `http://localhost`,
   **type de client : Public**.
3. Copier le « Client ID » dans `/3ds/twitch3ds/client_id.txt`, ou le saisir dans
   l'onglet Compte.
Le type de l'application doit être **Public** : une application « Confidentiel » est
refusée dès la connexion (sa session ne pourrait pas être renouvelée).

4. Onglet Compte > Se connecter : saisir le code affiché sur la page indiquée.
   Le mot de passe n'est jamais tapé sur la console.

Les jetons d'accès sont enregistrés **en clair** dans
`/3ds/twitch3ds/session.json`. Ne partagez pas ce fichier.

## Rediffusions (VOD)
Le bouton **VOD** d'une chaîne dans une liste affiche ses anciens streams (une
chaîne hors ligne les ouvre directement). Toutes les chaînes ne les conservent
pas. Les vidéos réservées aux abonnés ne sont pas lisibles, et leur tchat
d'époque n'est pas rejoué.

## Commandes
| Bouton | Liste | Pendant un stream |
|---|---|---|
| L / R | onglet précédent / suivant | |
| B | annuler la connexion | retour |
| Y | | écrire dans le tchat (direct) |
| A | | direct : revenir au direct ; VOD : pause |
| Croix gauche / droite | | VOD : -30 s / +30 s |
| L / R | | VOD : -5 min / +5 min |
| START | quitter | quitter |
| SELECT | compteur de mémoire | compteur de mémoire |

Tactile : toucher une chaîne pour la regarder, glisser pour faire défiler.

## Limites
- La lecture tourne à 95 % (son et image) pour que la console suive sans sauter
  d'images. Le retard sur le direct grandit d'environ 3 secondes par minute, rattrapé
  par un saut de temps en temps.
- Vidéo en 160p uniquement, sans filtre de lissage. Certaines chaînes ne
  proposent pas cette qualité : elles ne peuvent pas être lues.
- La lecture utilise l'interface interne du site web : Twitch ne l'autorise pas
  officiellement aux applications tierces et peut la casser à tout moment.
- Les publicités sont diffusées.
- Les émoticônes sont des images fixes : les animations ne sont pas jouées.
  Dans vos propres messages, les émoticônes Twitch restent en texte.

## Écrire dans le tchat
Le bouton « Écrire » (ou Y) ouvre un clavier dessiné par l'application : la vidéo
continue pendant la saisie. A envoie, X efface, B ferme en gardant le brouillon.
Le bouton en haut à droite passe d'AZERTY à QWERTY ; le choix est retenu.
La touche « :) » ouvre la grille des émoticônes : celles BetterTTV, FrankerFaceZ et
7TV de la chaîne et globales, et les plus courantes de Twitch (pas les émoticônes
d'abonné).

## En cas de problème
`/3ds/twitch3ds/log.txt` note les étapes de la dernière utilisation (sans jetons
ni mot de passe). Celui du lancement précédent est gardé sous `log.txt.old.txt`.

## Compiler
`make docker` (FFmpeg 7.1.1 est téléchargé et compilé la première fois).

`tools/armv6/` remplace les filtres de compensation de mouvement de FFmpeg par des
versions écrites pour l'ARM11 (mêmes pixels, environ 10 % d'instructions en moins au
décodage). `tools/armv6/test_fast.c` les compare à la norme.

Le décodeur est aussi compilé d'après un profil d'exécution (`tools/pgo/profile`),
à refaire avec `tools/pgo/train.sh <sources ffmpeg>` après un changement de FFmpeg,
de `tools/armv6/` ou de version de devkitARM.

`make -C tests` vérifie l'analyse des listes et du tchat sur PC ;
`make -C tests live` essaie la lecture et le tchat contre le vrai Twitch
(bibliothèques FFmpeg, libcurl et jansson requises).

### Fichier .cia (menu HOME)

Après la compilation, avec `makerom` et `bannertool` installés :

```
tools/make-cia.sh
```

Le `.cia` s'installe avec FBI sur une console à firmware personnalisé (Luma3DS),
puis se lance depuis le menu HOME. Les réglages sont les mêmes qu'avec le `.3dsx`.

## Licence
Code sous licence [MIT](LICENSE). Exception : `tools/armv6/`, qui complète FFmpeg, est sous LGPL 2.1 ou ultérieure.
Les bibliothèques utilisées (FFmpeg et autres) gardent leurs propres licences.
