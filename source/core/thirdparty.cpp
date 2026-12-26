#include "thirdparty.hpp"
#include <jansson.h>
#include <algorithm>
#include <cctype>

namespace thirdparty {
namespace {
const size_t kMaxNames = 2500;

std::string str(json_t* o, const char* key) {
    const char* s = json_string_value(json_object_get(o, key));
    return s ? s : "";
}

// Les identifiants entrent dans une adresse : lettres et chiffres seulement.
bool safe(const std::string& id) {
    return !id.empty() && id.size() < 64 &&
           std::all_of(id.begin(), id.end(), [](char c) { return isalnum((unsigned char)c); });
}

void add(EmoteNames& out, const std::string& name, const std::string& url) {
    if (!name.empty() && name.size() < 64 && out.size() < kMaxNames) out[name] = url;
}

void bttvArray(json_t* list, EmoteNames& out) {
    size_t i;
    json_t* e;
    json_array_foreach(list, i, e) {
        std::string id = str(e, "id");
        if (safe(id)) add(out, str(e, "code"), "https://cdn.betterttv.net/emote/" + id + "/1x");
    }
}
}

void parseBttv(const std::string& json, EmoteNames& out) {
    json_t* root = json_loads(json.c_str(), 0, nullptr);
    if (json_is_array(root)) bttvArray(root, out);
    bttvArray(json_object_get(root, "channelEmotes"), out);
    bttvArray(json_object_get(root, "sharedEmotes"), out);
    json_decref(root);
}

void parseFfz(const std::string& json, EmoteNames& out) {
    json_t* root = json_loads(json.c_str(), 0, nullptr);
    json_t* sets = json_object_get(root, "sets");
    // La réponse globale contient aussi des listes réservées à certains comptes.
    json_t* wanted = json_object_get(root, "default_sets");
    const char* key;
    json_t* set;
    json_object_foreach(sets, key, set) {
        bool keep = !wanted;
        size_t i;
        json_t* id;
        json_array_foreach(wanted, i, id) keep |= std::to_string(json_integer_value(id)) == key;
        if (!keep) continue;
        json_t* e;
        json_array_foreach(json_object_get(set, "emoticons"), i, e) {
            // Les « modificateurs » changent l'émoticône voisine : rien à dessiner.
            if (json_is_true(json_object_get(e, "modifier"))) continue;
            std::string url = str(json_object_get(e, "urls"), "1");
            if (url.compare(0, 2, "//") == 0) url = "https:" + url;
            if (url.compare(0, 29, "https://cdn.frankerfacez.com/") == 0) add(out, str(e, "name"), url);
        }
    }
    json_decref(root);
}

void parse7tv(const std::string& json, EmoteNames& out) {
    // Le serveur joint de longues mesures internes, coûteuses à analyser : on les coupe.
    size_t cut = json.find(",\"extensions\":");
    std::string body = cut == std::string::npos ? json : json.substr(0, cut) + "}";
    json_t* root = json_loads(body.c_str(), 0, nullptr);
    json_t* data = json_object_get(root, "data");
    json_t* set = json_object_get(data, "emoteSet");
    if (!set) set = json_object_get(data, "namedEmoteSet");
    size_t i;
    json_t* e;
    json_array_foreach(json_object_get(set, "emotes"), i, e) {
        std::string id = str(e, "id");
        bool animated = json_is_true(json_object_get(json_object_get(e, "data"), "animated"));
        if (safe(id))
            add(out, str(e, "name"), "https://cdn.7tv.app/emote/" + id + (animated ? "/1x.gif" : "/1x.png"));
    }
    json_decref(root);
}

std::string parse7tvSetId(const std::string& json) {
    json_t* root = json_loads(json.c_str(), 0, nullptr);
    json_t* user = json_object_get(json_object_get(root, "data"), "userByConnection");
    std::string result;
    size_t i;
    json_t* c;
    json_array_foreach(json_object_get(user, "connections"), i, c)
        if (str(c, "platform") == "TWITCH") result = str(c, "emote_set_id");
    json_decref(root);
    return safe(result) ? result : "";
}

void annotate(ChatLine& line, const EmoteNames& channel, const EmoteNames& global) {
    if (line.name.empty() || (channel.empty() && global.empty())) return;
    const std::string& t = line.text;
    std::vector<Emote> found;
    size_t twitch = 0;
    for (size_t at = 0; at < t.size();) {
        if (t[at] == ' ') { at++; continue; }
        size_t end = std::min(t.find(' ', at), t.size());
        while (twitch < line.emotes.size() && line.emotes[twitch].end <= at) twitch++;
        if (twitch >= line.emotes.size() || line.emotes[twitch].begin >= end) {
            std::string word = t.substr(at, end - at);
            auto it = channel.find(word);
            if (it != channel.end()) found.push_back({at, end, it->second});
            else if ((it = global.find(word)) != global.end()) found.push_back({at, end, it->second});
        }
        at = end;
    }
    if (found.empty()) return;
    line.emotes.insert(line.emotes.end(), found.begin(), found.end());
    std::sort(line.emotes.begin(), line.emotes.end(), [](const Emote& a, const Emote& b) { return a.begin < b.begin; });
}

void parseBadges(const std::string& json, EmoteNames& out) {
    json_t* root = json_loads(json.c_str(), 0, nullptr);
    json_t* data = json_object_get(root, "data");
    json_t* list = json_object_get(data, "badges");
    if (!list) list = json_object_get(json_object_get(data, "user"), "broadcastBadges");
    size_t i;
    json_t* b;
    json_array_foreach(list, i, b) {
        std::string url = str(b, "imageURL");
        if (url.compare(0, 36, "https://static-cdn.jtvnw.net/badges/") == 0)
            add(out, str(b, "setID") + "/" + str(b, "version"), url);
    }
    json_decref(root);
}

void badgeImages(ChatLine& line, const EmoteNames& channel, const EmoteNames& global) {
    const std::string& t = line.badges;
    for (size_t at = 0; at < t.size() && line.badgeImages.size() < 3;) {
        size_t end = std::min(t.find(',', at), t.size());
        std::string key = t.substr(at, end - at);
        auto it = channel.find(key);
        if (it != channel.end()) line.badgeImages.push_back(it->second);
        else if ((it = global.find(key)) != global.end()) line.badgeImages.push_back(it->second);
        at = end + 1;
    }
}
}
