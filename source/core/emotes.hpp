// Images des émoticônes, téléchargées en arrière-plan.
#pragma once
#include <atomic>
#include <deque>
#include <string>
#include <vector>
#include "sync.hpp"

struct EmoteImage {
    std::string id;
    int width = 0, height = 0;          // 0 : échec
    std::vector<unsigned char> rgba;    // width * height * 4
};

// Décode un PNG et le réduit s'il dépasse 32x32.
bool decodeEmote(const std::string& png, EmoteImage& out);

class EmoteLoader {
public:
    ~EmoteLoader() { stop(); }
    void start();
    void stop();
    bool request(const std::string& id);  // false : file pleine, redemander plus tard
    bool next(EmoteImage& out);
    // Suspend les téléchargements (la vidéo passe avant).
    void pause(bool on) { paused_ = on; }
private:
    void run();
    Worker worker_;
    Mutex mutex_;
    std::atomic<bool> quit_{false}, paused_{false};
    std::deque<std::string> wanted_;
    std::deque<EmoteImage> ready_;
};
