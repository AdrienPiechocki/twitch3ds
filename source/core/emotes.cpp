#include "emotes.hpp"
#include <gif_lib.h>
#include <png.h>
#include <algorithm>
#include <cstring>
#include <ctime>
#include "http.hpp"
#include "log.hpp"

namespace {
// Émoticônes mondiales de Twitch les plus employées : {nom, identifiant}.
const char* const kTwitchGlobals[][2] = {
    {"Kappa", "25"}, {"LUL", "425618"}, {"PogChamp", "305954156"}, {"HeyGuys", "30259"},
    {"Kreygasm", "41"}, {"NotLikeThis", "58765"}, {"4Head", "354"},
    {"SeemsGood", "64138"}, {"VoHiYo", "81274"}, {"TwitchUnity", "196892"}, {"DansGame", "33"},
    {"ResidentSleeper", "245"}, {"Jebaited", "114836"}, {"CoolStoryBob", "123171"}, {"TriHard", "120232"},
};
// Réduit à 64x32 au plus, en gardant les proportions.
void shrink(const std::vector<unsigned char>& full, int w, int h, EmoteImage& out) {
    int tw = w, th = h;
    if (th > 32) { tw = std::max(1, tw * 32 / th); th = 32; }
    if (tw > 64) { th = std::max(1, th * 64 / tw); tw = 64; }
    out.width = tw;
    out.height = th;
    out.rgba.resize(size_t(tw) * th * 4);
    for (int y = 0; y < th; y++)
        for (int x = 0; x < tw; x++) {
            int x0 = x * w / tw, x1 = std::max(x0 + 1, (x + 1) * w / tw);
            int y0 = y * h / th, y1 = std::max(y0 + 1, (y + 1) * h / th);
            unsigned sum[3] = {0, 0, 0}, alpha = 0;
            for (int j = y0; j < y1; j++)
                for (int i = x0; i < x1; i++) {
                    const unsigned char* p = &full[(size_t(j) * w + i) * 4];
                    for (int k = 0; k < 3; k++) sum[k] += p[k] * p[3];
                    alpha += p[3];
                }
            unsigned char* q = &out.rgba[(size_t(y) * tw + x) * 4];
            for (int k = 0; k < 3; k++) q[k] = alpha ? sum[k] / alpha : 0;
            q[3] = alpha / ((x1 - x0) * (y1 - y0));
        }
}

bool sizeOk(int w, int h) { return w > 0 && h > 0 && w <= 256 && h <= 128; }

struct Source {
    const std::string* data;
    size_t at;
};
int readGif(GifFileType* gif, GifByteType* buffer, int size) {
    Source* s = static_cast<Source*>(gif->UserData);
    size_t n = std::min(size_t(size), s->data->size() - s->at);
    memcpy(buffer, s->data->data() + s->at, n);
    s->at += n;
    return int(n);
}

// Seule la première image est lue : les émoticônes animées restent fixes.
bool decodeGif(const std::string& data, EmoteImage& out) {
    Source source{&data, 0};
    int error = 0;
    GifFileType* gif = DGifOpen(&source, readGif, &error);
    if (!gif) return false;
    int w = gif->SWidth, h = gif->SHeight, transparent = -1;
    bool ok = false;
    GifRecordType type;
    while (sizeOk(w, h) && DGifGetRecordType(gif, &type) == GIF_OK && type != TERMINATE_RECORD_TYPE) {
        if (type == EXTENSION_RECORD_TYPE) {
            int code = 0;
            GifByteType* block = nullptr;
            if (DGifGetExtension(gif, &code, &block) != GIF_OK) break;
            while (block) {
                GraphicsControlBlock control;
                if (code == GRAPHICS_EXT_FUNC_CODE && DGifExtensionToGCB(block[0], block + 1, &control) == GIF_OK)
                    transparent = control.TransparentColor;
                if (DGifGetExtensionNext(gif, &block) != GIF_OK) break;
            }
            continue;
        }
        if (type != IMAGE_DESC_RECORD_TYPE || DGifGetImageDesc(gif) != GIF_OK) break;
        const GifImageDesc& d = gif->Image;
        const ColorMapObject* map = d.ColorMap ? d.ColorMap : gif->SColorMap;
        if (!map || d.Width <= 0 || d.Height <= 0 || d.Width > w || d.Height > h || d.Left < 0 || d.Top < 0 ||
            d.Left > w - d.Width || d.Top > h - d.Height)
            break;
        std::vector<unsigned char> full(size_t(w) * h * 4, 0);
        std::vector<GifPixelType> line(d.Width);
        // Un GIF entrelacé donne ses lignes en quatre passes.
        const int first[4] = {0, 4, 2, 1}, step[4] = {8, 8, 4, 2};
        ok = true;
        for (int pass = 0; ok && pass < (d.Interlace ? 4 : 1); pass++)
            for (int y = d.Interlace ? first[pass] : 0; ok && y < d.Height; y += d.Interlace ? step[pass] : 1) {
                ok = DGifGetLine(gif, line.data(), d.Width) == GIF_OK;
                for (int x = 0; ok && x < d.Width; x++) {
                    int c = line[x];
                    if (c == transparent || c >= map->ColorCount) continue;
                    unsigned char* p = &full[(size_t(d.Top + y) * w + d.Left + x) * 4];
                    p[0] = map->Colors[c].Red;
                    p[1] = map->Colors[c].Green;
                    p[2] = map->Colors[c].Blue;
                    p[3] = 255;
                }
            }
        if (ok) shrink(full, w, h, out);
        break;
    }
    DGifCloseFile(gif, &error);
    return ok;
}
}

bool decodeEmote(const std::string& data, EmoteImage& out) {
    if (data.compare(0, 4, "GIF8") == 0) return decodeGif(data, out);
    png_image image;
    memset(&image, 0, sizeof image);
    image.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&image, data.data(), data.size())) return false;
    if (!sizeOk(int(image.width), int(image.height))) {
        png_image_free(&image);
        return false;
    }
    image.format = PNG_FORMAT_RGBA;
    std::vector<unsigned char> full(PNG_IMAGE_SIZE(image));
    if (!png_image_finish_read(&image, nullptr, full.data(), 0, nullptr)) {
        png_image_free(&image);
        return false;
    }
    shrink(full, int(image.width), int(image.height), out);
    return true;
}

void EmoteLoader::channel(const std::string& roomId) {
    Lock lock(mutex_);
    if (roomId.empty() || roomId == room_ || roomId.find_first_not_of("0123456789") != std::string::npos) return;
    room_ = roomId;
    channelNames_.clear();
    channelBadges_.clear();
    set7tv_.clear();
    channelStep_ = 0;
}

void EmoteLoader::annotate(ChatLine& line) {
    Lock lock(mutex_);
    thirdparty::annotate(line, channelNames_, global_);
    for (const auto& e : kTwitchGlobals) twitch_.emplace(e[0], e[1]);
    thirdparty::annotate(line, twitch_, EmoteNames());
    thirdparty::badgeImages(line, channelBadges_, globalBadges_);
}

std::vector<std::pair<std::string, std::string>> EmoteLoader::choices() {
    Lock lock(mutex_);
    std::vector<std::pair<std::string, std::string>> out;
    auto sorted = [&](const EmoteNames& names) {
        size_t from = out.size();
        out.insert(out.end(), names.begin(), names.end());
        std::sort(out.begin() + from, out.end());
    };
    sorted(channelNames_);
    for (const auto& e : kTwitchGlobals) out.push_back({e[0], e[1]});
    sorted(global_);
    return out;
}

size_t EmoteLoader::names() {
    Lock lock(mutex_);
    return global_.size() + channelNames_.size();
}

// Listes globales une fois pour toutes, puis celles de la chaîne. Groupées par serveur,
// pour réutiliser la connexion.
bool EmoteLoader::loadList(http::Client& client) {
    std::string room, set;
    int step;
    bool global;
    {
        Lock lock(mutex_);
        if (room_.empty()) return false;
        global = globalStep_ < 4;
        step = global ? globalStep_ : channelStep_;
        if (!global && step >= 5) return false;
        room = room_;
        set = set7tv_;
    }
    const std::string kGql = "https://7tv.io/v3/gql";
    const std::string kFields = "{emotes{id name data{animated}}}}\"}";
    std::string url, post;
    bool badges = step == (global ? 3 : 4);
    if (badges) {
        url = "https://gql.twitch.tv/gql";
        const std::string fields = "{setID version imageURL(size:NORMAL)}";
        post = global ? "{\"query\":\"{badges" + fields + "}\"}"
                      : "{\"query\":\"{user(id:\\\"" + room + "\\\"){broadcastBadges" + fields + "}}\"}";
    } else if (global) {
        if (step == 0) url = "https://api.betterttv.net/3/cached/emotes/global";
        else if (step == 1) url = "https://api.frankerfacez.com/v1/set/global";
        else { url = kGql; post = "{\"query\":\"{namedEmoteSet(name:GLOBAL)" + kFields; }
    } else {
        if (step == 0) url = "https://api.betterttv.net/3/cached/users/twitch/" + room;
        else if (step == 1) url = "https://api.frankerfacez.com/v1/room/id/" + room;
        else if (step == 2) {
            url = kGql;
            post = "{\"query\":\"{userByConnection(platform:TWITCH,id:\\\"" + room +
                   "\\\"){connections{platform emote_set_id}}}\"}";
        } else if (!set.empty()) {
            url = kGql;
            post = "{\"query\":\"{emoteSet(id:\\\"" + set + "\\\")" + kFields;
        }
    }
    http::Response r;
    if (!url.empty()) {
        std::vector<std::string> headers;
        if (!post.empty()) headers.push_back("Content-Type: application/json");
        if (badges) headers.push_back("Client-Id: kimne78kx3ncx6brgo4mv6wki5h1ko");
        r = client.request(url, headers, post, &quit_);
        // 404 : la chaîne n'a simplement pas de liste chez ce service.
        if (!r.ok() && r.status != 404) logf("liste d'emoticones %d/%d : %s", global, step, r.why().c_str());
    }
    Lock lock(mutex_);
    if (!global && room != room_) return true;  // chaîne changée entre-temps
    EmoteNames& names = global ? global_ : channelNames_;
    if (r.ok() && badges) {
        EmoteNames& list = global ? globalBadges_ : channelBadges_;
        thirdparty::parseBadges(r.body, list);
        logf("badges %d : %u", global, unsigned(list.size()));
    } else if (r.ok()) {
        if (step == 0) thirdparty::parseBttv(r.body, names);
        else if (step == 1) thirdparty::parseFfz(r.body, names);
        else if (!global && step == 2) set7tv_ = thirdparty::parse7tvSetId(r.body);
        else thirdparty::parse7tv(r.body, names);
        logf("liste d'emoticones %d/%d : %u noms", global, step, unsigned(names.size()));
    }
    if (global) globalStep_++;
    else channelStep_++;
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
    client.compressed = true;  // les listes se compriment très bien
    while (!quit_) {
        if (!paused_ && loadList(client)) continue;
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
        // Les émoticônes des services tiers sont désignées par leur adresse complète.
        std::string url = id.compare(0, 8, "https://") == 0
                              ? id : "https://static-cdn.jtvnw.net/emoticons/v2/" + id + "/static/dark/1.0";
        http::Response r = client.request(url, {}, "", &quit_);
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
