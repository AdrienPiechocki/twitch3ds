# Twitch2DS

Client Twitch **non officiel** pour 2DS / 3DS (homebrew) : le stream en haut,
la navigation et le tchat en bas.

## Installation
1. Copier `twitch2ds.3dsx` dans `/3ds/` sur la carte SD.
2. Pour le son, le DSP doit avoir été extrait (menu Rosalina, *Dump DSP firmware*).
3. La date de la console doit être juste (vérification des certificats).

## Se connecter
Sans compte : chaînes en direct, ouverture d'une chaîne par son nom, tchat en lecture.
Avec un compte : chaînes suivies, recherche et écriture dans le tchat.

1. Activer la double authentification sur le compte Twitch.
2. Sur <https://dev.twitch.tv/console/apps>, « Register Your Application » :
   nom libre (sans le mot « Twitch »), URL de redirection `http://localhost`,
   **type de client : Public**.
3. Copier le « Client ID » dans `/3ds/twitch2ds/client_id.txt`, ou le saisir dans
   l'onglet Compte.
4. Onglet Compte > Se connecter : saisir le code affiché sur la page indiquée.
   Le mot de passe n'est jamais tapé sur la console.

Les jetons d'accès sont enregistrés **en clair** dans
`/3ds/twitch2ds/session.json`. Ne partagez pas ce fichier.

## Commandes
| Bouton | Liste | Pendant un stream |
|---|---|---|
| L / R | onglet précédent / suivant | |
| B | annuler la connexion | retour |
| X | | vidéo / son seul |
| Y | | écrire dans le tchat |
| A | | revenir au direct |
| START | quitter | quitter |

Tactile : toucher une chaîne pour la regarder, glisser pour faire défiler.

## Limites
- Vidéo en 160p uniquement, sans filtre de lissage. Certaines chaînes ne
  proposent pas cette qualité : seul le son est alors possible.
- La lecture utilise l'interface interne du site web : Twitch ne l'autorise pas
  officiellement aux applications tierces et peut la casser à tout moment.
- Les publicités sont diffusées. Pas d'émoticônes en images.

## Compiler
`make docker` (FFmpeg 7.1.1 est téléchargé et compilé la première fois).

`make -C tests` vérifie l'analyse des listes et du tchat sur PC ;
`make -C tests live` essaie la lecture et le tchat contre le vrai Twitch
(bibliothèques FFmpeg, libcurl et jansson requises).
