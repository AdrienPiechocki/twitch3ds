// Émoticônes BetterTTV, FrankerFaceZ et 7TV : leurs noms sont de simples mots du tchat.
#pragma once
#include <string>
#include <unordered_map>
#include "chat.hpp"

// Nom -> adresse de l'image (PNG ou GIF).
using EmoteNames = std::unordered_map<std::string, std::string>;

namespace thirdparty {
void parseBttv(const std::string& json, EmoteNames& out);  // liste globale ou d'une chaîne
void parseFfz(const std::string& json, EmoteNames& out);   // idem
// Réponse à la requête 7TV « emotes{id name data{animated}} ».
void parse7tv(const std::string& json, EmoteNames& out);
// Identifiant de la liste 7TV d'un compte Twitch ; vide s'il n'en a pas.
std::string parse7tvSetId(const std::string& json);
// Badges Twitch (globaux ou d'une chaîne) : « ensemble/version » -> adresse de l'image.
void parseBadges(const std::string& json, EmoteNames& out);
// Adresses des badges d'une ligne (trois au plus), ceux de la chaîne d'abord.
void badgeImages(ChatLine& line, const EmoteNames& channel, const EmoteNames& global);
// Ajoute à la ligne les mots connus qui ne sont pas déjà des émoticônes Twitch.
void annotate(ChatLine& line, const EmoteNames& channel, const EmoteNames& global);
}
