#include "lang.hpp"
#include "twitch.hpp"
#include "log.hpp"
#include <jansson.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace twitch {
namespace {
// Identifiant public du lecteur web de Twitch : requis pour la lecture.
const char* kWebClient = "Client-Id: kimne78kx3ncx6brgo4mv6wki5h1ko";
const char* kScopes = "user:read:follows chat:read chat:edit";

struct Json {
    json_t* root;
    explicit Json(const std::string& text) : root(json_loadb(text.data(), text.size(), 0, nullptr)) {}
    explicit Json(json_t* owned) : root(owned) {}
    ~Json() { if (root) json_decref(root); }
};

json_t* get(json_t* o, const char* key) { return o ? json_object_get(o, key) : nullptr; }
std::string str(json_t* o, const char* key) {
    const char* s = json_string_value(get(o, key));
    return s ? s : "";
}
int num(json_t* o, const char* key, int fallback) {
    json_t* v = get(o, key);
    return json_is_integer(v) ? int(json_integer_value(v)) : fallback;
}
std::string dump(json_t* o) {
    char* s = json_dumps(o, JSON_COMPACT);
    std::string out = s ? s : "";
    free(s);
    return out;
}

bool gql(http::Client& h, const char* query, const char* variable, const std::string& value,
         json_t** data, std::string& error) {
    json_t* body = json_object();
    json_object_set_new(body, "query", json_string(query));
    if (variable) {
        json_t* vars = json_object();
        json_object_set_new(vars, variable, json_string(value.c_str()));
        json_object_set_new(body, "variables", vars);
    }
    std::string post = dump(body);
    json_decref(body);
    http::Response r = h.request("https://gql.twitch.tv/gql", {kWebClient, "Content-Type: application/json"}, post);
    if (!r.ok()) { error = r.why(); return false; }
    Json j(r.body);
    json_t* d = get(j.root, "data");
    if (!d || json_is_null(d)) { error = tr("Réponse inattendue de Twitch", "Unexpected reply from Twitch"); return false; }
    *data = json_incref(d);
    return true;
}

std::string apiMessage(const http::Response& r) {
    if (!r.error.empty()) return r.error;
    Json j(r.body);
    std::string m = str(j.root, "message");
    return m.empty() ? r.why() : m;
}

void storeTokens(Session& s, json_t* j) {
    s.access = str(j, "access_token");
    std::string next = str(j, "refresh_token");
    if (!next.empty()) s.refresh = next;
}

// Requête à l'API officielle ; renouvelle le jeton une fois s'il a expiré.
bool helix(http::Client& h, Session& s, const std::string& path, std::string& body, std::string& error) {
    for (int attempt = 0; attempt < 2; attempt++) {
        http::Response r = h.request("https://api.twitch.tv/helix/" + path,
                                     {"Authorization: Bearer " + s.access, "Client-Id: " + s.clientId});
        if (r.ok()) { body = r.body; return true; }
        error = apiMessage(r);
        if (r.status != 401 || attempt || !refresh(h, s, error)) break;
    }
    return false;
}

bool fetchUser(http::Client& h, Session& s, std::string& error) {
    std::string body;
    if (!helix(h, s, "users", body, error)) return false;
    Json j(body);
    json_t* user = json_array_get(get(j.root, "data"), 0);
    s.login = str(user, "login");
    s.userId = str(user, "id");
    if (s.login.empty()) { error = tr("Compte illisible", "Unreadable account"); return false; }
    return true;
}
}

bool Session::load(const std::string& path) {
    file = path;
    json_t* j = json_load_file(path.c_str(), 0, nullptr);
    if (!j) return false;
    Json owned(j);
    std::string id = str(j, "client_id");
    if (!id.empty()) clientId = id;
    access = str(j, "access");
    refresh = str(j, "refresh");
    login = str(j, "login");
    userId = str(j, "user_id");
    return true;
}

void Session::save(const std::string& file) const {
    json_t* j = json_pack("{s:s, s:s, s:s, s:s, s:s}", "client_id", clientId.c_str(), "access", access.c_str(),
                          "refresh", refresh.c_str(), "login", login.c_str(), "user_id", userId.c_str());
    if (!j) return;
    json_dump_file(j, file.c_str(), JSON_INDENT(2));
    json_decref(j);
}

bool deviceStart(http::Client& h, const Session& s, DeviceCode& out, std::string& error) {
    http::Response r = h.request("https://id.twitch.tv/oauth2/device", {},
                                 "client_id=" + http::escape(s.clientId) + "&scopes=" + http::escape(kScopes));
    if (!r.ok()) { error = apiMessage(r); return false; }
    Json j(r.body);
    out.device = str(j.root, "device_code");
    out.user = str(j.root, "user_code");
    out.url = str(j.root, "verification_uri");
    out.interval = num(j.root, "interval", 5);
    out.expires = num(j.root, "expires_in", 600);
    if (out.device.empty() || out.user.empty()) { error = tr("Réponse inattendue de Twitch", "Unexpected reply from Twitch"); return false; }
    return true;
}

Poll devicePoll(http::Client& h, Session& s, const DeviceCode& code, std::string& error) {
    http::Response r = h.request("https://id.twitch.tv/oauth2/token", {},
                                 "client_id=" + http::escape(s.clientId) + "&scopes=" + http::escape(kScopes) +
                                 "&device_code=" + http::escape(code.device) +
                                 "&grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Adevice_code");
    if (!r.ok()) {
        error = apiMessage(r);
        bool waiting = !r.error.empty() || error.find("pending") != std::string::npos ||
                       error.find("slow_down") != std::string::npos;
        return waiting ? Poll::Waiting : Poll::Failed;
    }
    Json j(r.body);
    storeTokens(s, j.root);
    if (s.access.empty() || !fetchUser(h, s, error)) return Poll::Failed;
    return Poll::Done;
}

bool refresh(http::Client& h, Session& s, std::string& error) {
    if (s.refresh.empty()) return false;
    http::Response r = h.request("https://id.twitch.tv/oauth2/token", {},
                                 "grant_type=refresh_token&client_id=" + http::escape(s.clientId) +
                                 "&refresh_token=" + http::escape(s.refresh));
    if (!r.ok()) {
        error = apiMessage(r);
        logf("renouvellement de la session refuse : http %ld, %s", r.status, error.c_str());
        // Une application « confidentielle » exige un secret que la console n'a pas.
        if (error.find("client secret") != std::string::npos)
            error = tr("Appli non « Public » : créez-en une, reconnectez-vous", "App is not \"Public\": make a new one, log in again");
        else if ((r.status == 400 || r.status == 401) && error.find("refresh token") != std::string::npos) {
            s.clear();
            error = tr("Session expirée : reconnectez-vous", "Session expired: log in again");
        }
        return false;
    }
    Json j(r.body);
    std::string old = s.refresh;
    storeTokens(s, j.root);
    // Un jeton de renouvellement ne sert qu'une fois : on l'écrit sans attendre la fin
    // de la requête, sauf si le compte a changé entre-temps.
    if (!s.access.empty() && !s.file.empty()) {
        Session saved;
        if (saved.load(s.file) && saved.refresh == old) s.save(s.file);
    }
    return !s.access.empty();
}

bool topStreams(http::Client& h, std::vector<Channel>& out, std::string& error) {
    json_t* data = nullptr;
    if (!gql(h, "{streams(first:30){edges{node{broadcaster{login displayName} game{displayName} viewersCount title}}}}",
             nullptr, "", &data, error)) return false;
    Json owned(data);
    out.clear();
    size_t i;
    json_t* edge;
    json_array_foreach(get(get(data, "streams"), "edges"), i, edge) {
        json_t* n = get(edge, "node");
        json_t* b = get(n, "broadcaster");
        Channel c{str(b, "login"), str(b, "displayName"), str(n, "title"), str(get(n, "game"), "displayName"),
                  num(n, "viewersCount", -1)};
        if (!c.login.empty()) out.push_back(c);
    }
    return true;
}

// Ajoute à la liste (les directs) les autres chaînes suivies, par ordre alphabétique.
static bool offlineFollows(http::Client& h, Session& s, std::vector<Channel>& out, std::string& error) {
    std::vector<Channel> offline;
    std::string cursor;
    for (int page = 0; page < 10; page++) {  // 1000 chaînes au plus
        std::string body;
        std::string path = "channels/followed?first=100&user_id=" + http::escape(s.userId);
        if (!cursor.empty()) path += "&after=" + http::escape(cursor);
        if (!helix(h, s, path, body, error)) return false;
        if (!parseFollows(body, out, offline, cursor)) break;
    }
    std::sort(offline.begin(), offline.end(), [](const Channel& a, const Channel& b) { return a.login < b.login; });
    out.insert(out.end(), offline.begin(), offline.end());
    return true;
}

bool parseFollows(const std::string& body, const std::vector<Channel>& live, std::vector<Channel>& offline,
                  std::string& cursor) {
    Json j(body);
    size_t i;
    json_t* v;
    json_array_foreach(get(j.root, "data"), i, v) {
        Channel c{str(v, "broadcaster_login"), str(v, "broadcaster_name"), "", "", -1};
        bool isLive = std::any_of(live.begin(), live.end(), [&](const Channel& l) { return l.login == c.login; });
        if (!c.login.empty() && !isLive) offline.push_back(c);
    }
    cursor = str(get(j.root, "pagination"), "cursor");
    return !cursor.empty();
}

bool followed(http::Client& h, Session& s, std::vector<Channel>& out, std::string& error) {
    std::string body;
    if (!helix(h, s, "streams/followed?first=100&user_id=" + http::escape(s.userId), body, error)) return false;
    Json j(body);
    out.clear();
    size_t i;
    json_t* v;
    json_array_foreach(get(j.root, "data"), i, v) {
        out.push_back({str(v, "user_login"), str(v, "user_name"), str(v, "title"), str(v, "game_name"),
                       num(v, "viewer_count", -1)});
    }
    return offlineFollows(h, s, out, error);
}

bool search(http::Client& h, Session& s, const std::string& query, std::vector<Channel>& out, std::string& error) {
    std::string body;
    if (!helix(h, s, "search/channels?first=30&query=" + http::escape(query), body, error)) return false;
    Json j(body);
    out.clear();
    size_t i;
    json_t* v;
    json_array_foreach(get(j.root, "data"), i, v) {
        bool live = json_is_true(get(v, "is_live"));
        Channel c{str(v, "broadcaster_login"), str(v, "display_name"), str(v, "title"), str(v, "game_name"),
                  live ? 0 : -1};
        // Les chaînes en direct d'abord ; l'API de recherche ne donne pas l'audience.
        if (live) {
            size_t at = 0;
            while (at < out.size() && out[at].viewers == 0) at++;
            out.insert(out.begin() + at, c);
        } else {
            out.push_back(c);
        }
    }
    return true;
}

bool lookup(http::Client& h, const std::string& login, Channel& out, std::string& error) {
    json_t* data = nullptr;
    if (!gql(h, "query($l:String!){user(login:$l){login displayName stream{viewersCount title game{displayName}}}}",
             "l", login, &data, error)) return false;
    Json owned(data);
    json_t* u = get(data, "user");
    if (!u || json_is_null(u)) { error = tr("Chaîne introuvable", "Channel not found"); return false; }
    json_t* st = get(u, "stream");
    bool live = st && !json_is_null(st);
    out = {str(u, "login"), str(u, "displayName"), str(st, "title"), str(get(st, "game"), "displayName"),
           live ? num(st, "viewersCount", 0) : -1};
    return true;
}

std::string cleanLogin(const std::string& input) {
    std::string out;
    for (char c : input) {
        if (c >= 'A' && c <= 'Z') c = char(c + 32);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_') out += c;
    }
    return out.substr(0, 25);
}

namespace {
// Appelle fn pour chaque ligne, sans le retour chariot.
template <class F> void eachLine(const std::string& text, F fn) {
    for (size_t start = 0; start < text.size();) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        size_t len = end - start;
        if (len && text[end - 1] == '\r') len--;
        fn(text.substr(start, len));
        start = end + 1;
    }
}
}

std::string pickVariant(const std::string& master, bool audioOnly) {
    std::string wanted, best, low;
    long long bestBandwidth = 0, bandwidth = 0;
    bool exact = false, is160 = false;
    const std::string quality = highQuality() ? "VIDEO=\"360p" : "VIDEO=\"160p";
    eachLine(master, [&](const std::string& line) {
        if (line.compare(0, 18, "#EXT-X-STREAM-INF:") == 0) {
            size_t b = line.find("BANDWIDTH=");
            bandwidth = b == std::string::npos ? 0 : atoll(line.c_str() + b + 10);
            bool audio = line.find("VIDEO=\"audio_only\"") != std::string::npos;
            is160 = line.find("VIDEO=\"160p") != std::string::npos;
            exact = audioOnly ? audio : line.find(quality) != std::string::npos;
        } else if (!line.empty() && line[0] != '#') {
            if (exact) wanted = line;
            if (is160 && !audioOnly) low = line;  // chaîne sans 360p : on garde le 160p
            is160 = false;
            // À défaut de 160p, la console ne peut lire que le son.
            if (audioOnly && (!bestBandwidth || bandwidth < bestBandwidth)) { best = line; bestBandwidth = bandwidth; }
            exact = false;
        }
    });
    return !wanted.empty() ? wanted : audioOnly ? best : low;
}

void parseMedia(const std::string& text, std::vector<Segment>& out, bool& ended) {
    out.clear();
    ended = false;
    long long sequence = 0;
    double duration = 0;
    std::string init;
    eachLine(text, [&](const std::string& line) {
        if (line.compare(0, 22, "#EXT-X-MEDIA-SEQUENCE:") == 0) sequence = atoll(line.c_str() + 22);
        else if (line.compare(0, 8, "#EXTINF:") == 0) duration = atof(line.c_str() + 8);
        else if (line.compare(0, 14, "#EXT-X-ENDLIST") == 0) ended = true;
        else if (line.compare(0, 11, "#EXT-X-MAP:") == 0) {
            size_t a = line.find("URI=\""), b = a == std::string::npos ? a : line.find('"', a + 5);
            if (b != std::string::npos) init = line.substr(a + 5, b - a - 5);
        }
        else if (!line.empty() && line[0] != '#') out.push_back({sequence++, line, duration, init});
    });
}

namespace {
// Jeton de lecture, puis liste des qualités, puis celle qui nous convient.
bool stream(http::Client& h, const char* query, const char* variable, const std::string& value,
            const char* field, const std::string& path, bool audioOnly, std::string& url, std::string& error,
            const char* missing) {
    json_t* data = nullptr;
    if (!gql(h, query, variable, value, &data, error)) return false;
    Json owned(data);
    json_t* t = get(data, field);
    std::string token = str(t, "value"), sig = str(t, "signature");
    if (token.empty()) { error = tr("Lecture refusée par Twitch", "Playback refused by Twitch"); return false; }
    http::Response r = h.request("https://usher.ttvnw.net/" + path + http::escape(value) +
                                 ".m3u8?allow_source=true&allow_audio_only=true&sig=" + http::escape(sig) +
                                 "&token=" + http::escape(token));
    if (r.status == 404) { error = missing; return false; }
    if (r.status == 403) { error = tr("Réservé aux abonnés ou à certaines régions", "Subscribers only or region-locked"); return false; }
    if (!r.ok()) { error = r.why(); return false; }
    url = pickVariant(r.body, audioOnly);
    if (url.empty()) { error = audioOnly ? tr("Son indisponible", "Audio unavailable") : tr("Pas de qualité 160p : essayez « Son seul »", "No 160p quality: try \"Audio only\""); return false; }
    return true;
}
}

bool playlistUrl(http::Client& h, const std::string& login, bool audioOnly, std::string& url, std::string& error) {
    return stream(h, "query($l:String!){streamPlaybackAccessToken(channelName:$l,params:{platform:\"web\","
                     "playerBackend:\"mediaplayer\",playerType:\"site\"}){value signature}}",
                  "l", login, "streamPlaybackAccessToken", "api/channel/hls/", audioOnly, url, error,
                  tr("La chaîne n'est pas en direct", "The channel is not live"));
}

bool vodPlaylistUrl(http::Client& h, const std::string& id, bool audioOnly, std::string& url, std::string& error) {
    return stream(h, "query($i:ID!){videoPlaybackAccessToken(id:$i,params:{platform:\"web\","
                     "playerBackend:\"mediaplayer\",playerType:\"site\"}){value signature}}",
                  "i", id, "videoPlaybackAccessToken", "vod/", audioOnly, url, error, tr("Vidéo introuvable", "Video not found"));
}

bool vods(http::Client& h, const std::string& login, std::vector<Vod>& out, std::string& error) {
    json_t* data = nullptr;
    if (!gql(h, "query($l:String!){user(login:$l){videos(first:30,type:ARCHIVE,sort:TIME){edges{node{id title "
                "lengthSeconds publishedAt viewCount game{displayName}}}}}}", "l", login, &data, error)) return false;
    Json owned(data);
    out.clear();
    size_t i;
    json_t* edge;
    json_array_foreach(get(get(get(data, "user"), "videos"), "edges"), i, edge) {
        json_t* n = get(edge, "node");
        std::string at = str(n, "publishedAt"), date;
        if (at.size() >= 10) date = at.substr(8, 2) + "/" + at.substr(5, 2) + "/" + at.substr(0, 4);
        Vod v{str(n, "id"), str(n, "title"), str(get(n, "game"), "displayName"), date,
              num(n, "lengthSeconds", 0), num(n, "viewCount", 0)};
        if (!v.id.empty()) out.push_back(v);
    }
    return true;
}

std::string resolve(const std::string& base, const std::string& uri) {
    if (uri.compare(0, 8, "https://") == 0) return uri;
    size_t scheme = base.find("://");
    if (scheme == std::string::npos) return uri;
    if (!uri.empty() && uri[0] == '/') return base.substr(0, base.find('/', scheme + 3)) + uri;
    std::string path = base.substr(0, base.find('?'));
    return path.substr(0, path.rfind('/') + 1) + uri;
}

std::string duration(int seconds) {
    seconds = std::max(seconds, 0);
    char out[24];
    if (seconds >= 3600) snprintf(out, sizeof out, "%d:%02d:%02d", seconds / 3600, seconds / 60 % 60, seconds % 60);
    else snprintf(out, sizeof out, "%d:%02d", seconds / 60, seconds % 60);
    return out;
}
}
