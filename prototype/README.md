# Prototype vidéo pour un client Twitch sur 2DS / 3DS

Décode un extrait **synthétique** au format du 160p de Twitch (284x160, 30 i/s,
H.264 Main + AAC, MPEG-TS, ~290 kbit/s) et mesure la cadence.
Ni réseau ni Twitch ici : seulement le décodage, la conversion et l'affichage.

1. Copier `video-test.3dsx` dans `/3ds/` sur la carte SD et le lancer.
2. A : mesure (1 à 2 minutes), puis 15 s de lecture en temps réel avec le son.
3. Les résultats sont aussi écrits dans `/3ds/twitch_bench.txt`.

Compilation : `tools/build-ffmpeg.sh` (sources FFmpeg 7.1.1, dans l'image
`devkitpro/devkitarm`), puis `make` avec `FFMPEG=<dossier d'installation>`.

Vérification sans console : `tests/run.sh <dossier FFmpeg>` décode l'extrait sous
`qemu-arm` avec 20 Mo de mémoire (un seul fil d'exécution).
