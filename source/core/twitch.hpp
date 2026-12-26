// Twitch : connexion par code, listes de chaînes et adresses de lecture.
#pragma once
#include <atomic>
#include <string>
#include <vector>
#include "http.hpp"

namespace twitch {
struct Channel {
    std::string login, name, title, game;
    int viewers = -1;  // -1 : hors ligne ou inconnu
};

struct Session {
    std::string clientId, access, refresh, login, userId;
    std::string file;  // fichier de la session : les jetons renouvelés y sont écrits aussitôt
    bool loggedIn() const { return !access.empty() && !login.empty(); }
    bool load(const std::string& file);
    void save(const std::string& file) const;
    void clear() { access.clear(); refresh.clear(); login.clear(); userId.clear(); }
};

// Rediffusion d'un ancien stream.
struct Vod {
    std::string id, title, game, date;  // date : JJ/MM/AAAA
    int seconds = 0, views = 0;
};

struct DeviceCode {
    std::string device, user, url;
    int interval = 5, expires = 600;
};

enum class Poll { Waiting, Done, Failed };

// Toutes les fonctions renvoient false et remplissent error en cas d'échec.
bool deviceStart(http::Client& h, const Session& s, DeviceCode& out, std::string& error);
Poll devicePoll(http::Client& h, Session& s, const DeviceCode& code, std::string& error);
bool refresh(http::Client& h, Session& s, std::string& error);

bool topStreams(http::Client& h, std::vector<Channel>& out, std::string& error);
bool followed(http::Client& h, Session& s, std::vector<Channel>& out, std::string& error);
// Lit une page de /channels/followed ; false quand c'est la dernière.
bool parseFollows(const std::string& body, const std::vector<Channel>& live, std::vector<Channel>& offline,
                  std::string& cursor);
bool search(http::Client& h, Session& s, const std::string& query, std::vector<Channel>& out, std::string& error);
bool lookup(http::Client& h, const std::string& login, Channel& out, std::string& error);

// Adresse de la liste de segments d'une chaîne (lecture non officielle).
bool playlistUrl(http::Client& h, const std::string& login, bool audioOnly, std::string& url, std::string& error);

bool vods(http::Client& h, const std::string& login, std::vector<Vod>& out, std::string& error);
bool vodPlaylistUrl(http::Client& h, const std::string& id, bool audioOnly, std::string& url, std::string& error);

struct Segment {
    long long sequence = 0;
    std::string url;
    double duration = 0;
    std::string init;  // MP4 fragmenté : en-tête commun (EXT-X-MAP) ; vide pour du MPEG-TS
};
void parseMedia(const std::string& text, std::vector<Segment>& out, bool& ended);
std::string pickVariant(const std::string& master, bool audioOnly);
// Essai : lire en 360p au lieu de 160p (trop lourd pour l'ancienne console).
inline std::atomic<bool>& highQuality() {
    static std::atomic<bool> high{false};
    return high;
}
std::string cleanLogin(const std::string& input);
// Adresse complète d'un segment cité dans la liste base.
std::string resolve(const std::string& base, const std::string& uri);
std::string duration(int seconds);  // 1:02:03
}
