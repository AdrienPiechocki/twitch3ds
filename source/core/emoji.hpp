// Emojis : la police de la console ne les a pas, leurs images viennent de Twemoji.
#pragma once
#include <string>
#include <vector>
#include "chat.hpp"

namespace emoji {
// Ajoute à la liste les emojis du texte qui n'y sont pas déjà, chacun avec l'adresse de son image.
void annotate(const std::string& text, std::vector<Emote>& out);
}
