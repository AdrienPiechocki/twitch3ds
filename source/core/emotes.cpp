#include "emotes.hpp"
#include <png.h>
#include <algorithm>
#include <cstring>
#include <ctime>
#include "http.hpp"
#include "log.hpp"

bool decodeEmote(const std::string& png, EmoteImage& out) {
    png_image image;
    memset(&image, 0, sizeof image);
    image.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&image, png.data(), png.size())) return false;
    if (!image.width || !image.height || image.width > 128 || image.height > 128) {
        png_image_free(&image);
        return false;
    }
    image.format = PNG_FORMAT_RGBA;
    std::vector<unsigned char> full(PNG_IMAGE_SIZE(image));
    if (!png_image_finish_read(&image, nullptr, full.data(), 0, nullptr)) {
        png_image_free(&image);
        return false;
    }
    int w = int(image.width), h = int(image.height), largest = std::max(w, h);
    int tw = largest > 32 ? std::max(1, w * 32 / largest) : w;
    int th = largest > 32 ? std::max(1, h * 32 / largest) : h;
    out.width = tw;
    out.height = th;
    out.rgba.resize(size_t(tw) * th * 4);
    for (int y = 0; y < th; y++)
        for (int x = 0; x < tw; x++)
            memcpy(&out.rgba[(size_t(y) * tw + x) * 4], &full[(size_t(y * h / th) * w + x * w / tw) * 4], 4);
    return true;
}

void EmoteLoader::start() {
    stop();
    quit_ = false;
    worker_.start([this] { run(); });
}

void EmoteLoader::stop() {
    quit_ = true;
    worker_.join();
}

bool EmoteLoader::request(const std::string& id) {
    Lock lock(mutex_);
    if (wanted_.size() >= 24) return false;
    wanted_.push_back(id);
    return true;
}

bool EmoteLoader::next(EmoteImage& out) {
    Lock lock(mutex_);
    if (ready_.empty()) return false;
    out = std::move(ready_.front());
    ready_.pop_front();
    return true;
}

void EmoteLoader::run() {
    http::Client client;
    while (!quit_) {
        std::string id;
        {
            Lock lock(mutex_);
            if (!paused_ && !wanted_.empty() && ready_.size() < 8) {
                id = wanted_.front();
                wanted_.pop_front();
            }
        }
        if (id.empty()) {
#ifdef __3DS__
            svcSleepThread(50000000LL);
#else
            struct timespec t{0, 50000000};
            nanosleep(&t, nullptr);
#endif
            continue;
        }
        http::Response r = client.request("https://static-cdn.jtvnw.net/emoticons/v2/" + id + "/static/dark/1.0",
                                          {}, "", &quit_);
        EmoteImage image;
        if (!r.ok() || !decodeEmote(r.body, image)) {
            image = EmoteImage();
            logf("emoticone %s : %s", id.c_str(), r.why().c_str());
        }
        image.id = id;
        Lock lock(mutex_);
        ready_.push_back(std::move(image));
    }
}
