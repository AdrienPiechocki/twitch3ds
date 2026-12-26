// Images des émoticônes, téléchargées en arrière-plan.
#pragma once
#include <atomic>
#include <deque>
#include <string>
#include <vector>
#include "http.hpp"
#include "sync.hpp"
#include "thirdparty.hpp"

struct EmoteImage {
    std::string id;
    int width = 0, height = 0;          // 0 : échec
    std::vector<unsigned char> rgba;    // width * height * 4
};

// Décode un PNG ou la première image d'un GIF, et le réduit s'il dépasse 64x32.
bool decodeEmote(const std::string& data, EmoteImage& out);

class EmoteLoader {
public:
    ~EmoteLoader() { stop(); }
    void start();
    void stop();
    bool request(const std::string& id);  // false : file pleine, redemander plus tard
    bool next(EmoteImage& out);
    bool hasNext() { Lock lock(mutex_); return !ready_.empty(); }
    // Identifiant Twitch de la chaîne regardée : charge ses listes BTTV, FFZ et 7TV.
    void channel(const std::string& roomId);
    // Repère les émoticônes BTTV, FFZ et 7TV d'un message.
    void annotate(ChatLine& line);
    size_t names();  // nombre de noms connus
    // Émoticônes proposées par le clavier : {nom, image}, celles de la chaîne d'abord,
    // puis les plus courantes de Twitch et les globales des autres services.
    std::vector<std::pair<std::string, std::string>> choices();
    // Suspend les téléchargements (la vidéo passe avant).
    void pause(bool on) { paused_ = on; }
private:
    void run();
    bool loadList(http::Client& client);  // une liste par appel ; false s'il n'y a rien à faire
    Worker worker_;
    Mutex mutex_;
    std::atomic<bool> quit_{false}, paused_{false};
    std::deque<std::string> wanted_;
    std::deque<EmoteImage> ready_;
    EmoteNames global_, channelNames_, globalBadges_, channelBadges_, twitch_;
    std::string room_, set7tv_;
    int globalStep_ = 0, channelStep_ = 0;
};
