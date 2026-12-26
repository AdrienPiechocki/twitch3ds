// Twitch3DS : stream en haut, navigation et tchat en bas.
#include "../core/lang.hpp"
#include "../core/emoji.hpp"
#include <3ds.h>
#include <citro2d.h>
#include <citro3d.h>
#include <malloc.h>
#include <sys/stat.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "chat.hpp"
#include "emotes.hpp"
#include "log.hpp"
#include "http.hpp"
#include "player.hpp"
#include "sync.hpp"
#include "twitch.hpp"

extern "C" {
u32 __stacksize__ = 128 * 1024;
// Par défaut libctru réserve près de la moitié de la mémoire à la mémoire
// « linéaire » (GPU, son), dont nous n'utilisons qu'environ 2 Mo. Le décodeur
// et les connexions chiffrées, eux, ont besoin de mémoire ordinaire.
u32 __ctru_linear_heap_size = 6 * 1024 * 1024;
}

// --- Placement des fils de FFmpeg ------------------------------------------
// libctru les créerait tous sur le cœur 0 en priorité minimale : on en place
// un sur deux sur le second cœur (option --wrap de l'éditeur de liens).
static int gThreadsMade = 0;

extern "C" int __wrap___syscall_thread_create(void** thread, void* (*func)(void*), void* arg,
                                              void* stackAddr, size_t stackSize) {
    if (stackAddr) return 22;
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    int core = (gThreadsMade++ & 1) ? 1 : 0;
    ThreadFunc entry = reinterpret_cast<ThreadFunc>(func);
    Thread t = threadCreate(entry, arg, 128 * 1024, prio, core, false);
    if (!t && core == 1) t = threadCreate(entry, arg, 128 * 1024, prio, 0, false);
    if (!t) return 12;
    *thread = t;
    return 0;
}

namespace {
const char* kDir = "sdmc:/3ds/twitch3ds";
const char* kSessionFile = "sdmc:/3ds/twitch3ds/session.json";
const char* kClientFile = "sdmc:/3ds/twitch3ds/client_id.txt";
const char* kLangFile = "sdmc:/3ds/twitch3ds/lang.txt";
// La console décode un peu moins vite que le direct : en ralentissant de 5 % le son (et donc
// l'image, réglée sur lui), elle suit sans sauter d'images.
const float kSpeed = 0.95f;
// Disposition du clavier du tchat choisie par l'utilisateur ; à défaut, celle de la langue.
const char* kLayoutFile = "sdmc:/3ds/twitch3ds/keyboard.txt";

double now() { return svcGetSystemTick() / double(SYSCLOCK_ARM11); }

Player gPlayer;
Chat gChat;
std::atomic<bool> gPaused{false};

// --- Son -------------------------------------------------------------------
const int kBuffers = 16;
struct Audio {
    Thread thread = nullptr;
    Mutex mutex;
    ndspWaveBuf wave[kBuffers];
    double pts[kBuffers];
    s16* data = nullptr;
    bool dsp = false;
    volatile bool quit = false;
    double clock = -1;  // position du son, en secondes du stream
    int next = 0;
} gAudio;

void resetAudio() {
    Lock lock(gAudio.mutex);
    if (gAudio.dsp) {
        ndspChnWaveBufClear(0);
        for (ndspWaveBuf& w : gAudio.wave) w.status = NDSP_WBUF_FREE;
    }
    gAudio.next = 0;
    gAudio.clock = -1;
}

void audioThread(void*) {
    static short silent[Player::kMaxSamples * 2];
    double due = 0;
    while (!gAudio.quit) {
        bool play = gPlayer.running() && !gPaused && gPlayer.ready();
        {
            Lock lock(gAudio.mutex);
            if (gAudio.dsp) {
                ndspChnSetPaused(0, !play);
                while (play) {
                    ndspWaveBuf& w = gAudio.wave[gAudio.next];
                    if (w.status == NDSP_WBUF_QUEUED || w.status == NDSP_WBUF_PLAYING) break;
                    double pts;
                    int n = gPlayer.decodeAudio(w.data_pcm16, pts);
                    if (!n) break;
                    gAudio.pts[gAudio.next] = pts;
                    w.nsamples = n;
                    DSP_FlushDataCache(w.data_pcm16, n * 4);
                    ndspChnWaveBufAdd(0, &w);
                    gAudio.next = (gAudio.next + 1) % kBuffers;
                }
                for (int i = 0; i < kBuffers; i++)
                    if (gAudio.wave[i].status == NDSP_WBUF_PLAYING)
                        gAudio.clock = gAudio.pts[i] + ndspChnGetSamplePos(0) / double(Player::kRate);
            } else if (play && now() >= due) {
                // Sans DSP : le son sert seulement d'horloge.
                double pts;
                int n = gPlayer.decodeAudio(silent, pts);
                if (n) {
                    gAudio.clock = pts;
                    due = (due < now() - 0.2 ? now() : due) + n / double(Player::kRate * kSpeed);
                }
            }
        }
        svcSleepThread(5000000);
    }
}

// --- Image -----------------------------------------------------------------
struct Video {
    const int texW = 512, texH = 256;  // assez pour le 160p
    C3D_Tex tex[2];
    Tex3DS_SubTexture sub;
    Handle done = 0;
    bool y2r = false;
    int shown = 0, width = 0, height = 0;

    bool init() {
        for (int i = 0; i < 2; i++) {
            if (!C3D_TexInit(&tex[i], texW, texH, GPU_RGB565)) return false;
            C3D_TexSetFilter(&tex[i], GPU_LINEAR, GPU_LINEAR);
        }
        return true;
    }

    void convert(const AVFrame* f) {
        int w = (f->width + 7) & ~7, h = f->height & ~7;
        // Certains streams sont en plage complète (yuvj420p) : mêmes plans, autres coefficients.
        bool full = f->format == AV_PIX_FMT_YUVJ420P || f->color_range == AVCOL_RANGE_JPEG;
        if (!y2r || w > texW || h > texH || f->linesize[0] < w ||
            (f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P)) {
            static bool told = false;
            if (!told) logf("image impossible a afficher : format %d, %dx%d", f->format, f->width, f->height);
            told = true;
            return;
        }
        C3D_Tex& t = tex[shown ^ 1];
        GSPGPU_FlushDataCache(f->data[0], f->linesize[0] * h);
        GSPGPU_FlushDataCache(f->data[1], f->linesize[1] * h / 2);
        GSPGPU_FlushDataCache(f->data[2], f->linesize[2] * h / 2);
        Y2RU_SetInputFormat(INPUT_YUV420_INDIV_8);
        Y2RU_SetOutputFormat(OUTPUT_RGB_16_565);
        Y2RU_SetRotation(ROTATION_NONE);
        Y2RU_SetBlockAlignment(BLOCK_8_BY_8);
        Y2RU_SetInputLineWidth(w);
        Y2RU_SetInputLines(h);
        Y2RU_SetStandardCoefficient(full ? COEFFICIENT_ITU_R_BT_601 : COEFFICIENT_ITU_R_BT_601_SCALING);
        Y2RU_SetSendingY(f->data[0], w * h, w, f->linesize[0] - w);
        Y2RU_SetSendingU(f->data[1], w * h / 4, w / 2, f->linesize[1] - w / 2);
        Y2RU_SetSendingV(f->data[2], w * h / 4, w / 2, f->linesize[2] - w / 2);
        Y2RU_SetReceiving(t.data, w * h * 2, w * 8 * 2, (texW - w) * 8 * 2);
        Y2RU_StartConversion();
        if (R_FAILED(svcWaitSynchronization(done, 100000000LL))) return;
        width = std::min(f->width, w);
        height = h;
        shown ^= 1;
    }

    void draw() {
        if (!width) return;
        sub = {u16(width), u16(height), 0.0f, 1.0f, float(width) / texW, 1.0f - float(height) / texH};
        C2D_Image image{&tex[shown], &sub};
        float scale = std::min(400.0f / width, 240.0f / height);
        C2D_DrawImageAt(image, (400 - width * scale) / 2, (240 - height * scale) / 2, 0.5f, nullptr, scale, scale);
    }
} gVideo;

// --- Texte -----------------------------------------------------------------
C2D_TextBuf gText, gMeasure;

u32 rgb(unsigned c) { return C2D_Color32((c >> 16) & 255, (c >> 8) & 255, c & 255, 255); }
const unsigned kBack = 0x0e0e10, kPanel = 0x1f1f23, kAccent = 0x9146ff, kWhite = 0xefeff1, kGrey = 0xadadb8;

float textWidth(const std::string& s, float scale) {
    C2D_TextBufClear(gMeasure);
    C2D_Text t;
    C2D_TextParse(&t, gMeasure, s.c_str());
    float w, h;
    C2D_TextGetDimensions(&t, scale, scale, &w, &h);
    return w;
}

size_t utf8Next(const std::string& s, size_t i) {
    for (i++; i < s.size() && (s[i] & 0xc0) == 0x80; i++) {}
    return i;
}

// Largeurs des caractères mémorisées : mesurer chacun à chaque image coûte trop.
float glyphWidth(const std::string& glyph) {
    static std::unordered_map<std::string, float> widths;
    auto found = widths.find(glyph);
    if (found == widths.end()) {
        if (widths.size() > 1024) widths.clear();
        found = widths.emplace(glyph, textWidth(glyph, 1.0f)).first;
    }
    return found->second;
}

// Nombre d'octets de s qui tiennent dans la largeur (au moins un caractère).
size_t fit(const std::string& s, float scale, float width) {
    size_t end = 0;
    float used = 0;
    while (end < s.size()) {
        size_t next = utf8Next(s, end);
        used += glyphWidth(s.substr(end, next - end)) * scale;
        if (used > width && end) break;
        end = next;
    }
    return end;
}

std::string ellipsis(const std::string& s, float scale, float width) {
    if (textWidth(s, scale) <= width) return s;
    return s.substr(0, fit(s, scale, width - textWidth("...", scale))) + "...";
}

void text(const std::string& s, float x, float y, float scale, unsigned color) {
    if (s.empty()) return;
    C2D_Text t;
    C2D_TextParse(&t, gText, s.c_str());
    C2D_TextOptimize(&t);
    C2D_DrawText(&t, C2D_WithColor, x, y, 0.5f, scale, scale, rgb(color));
}

void box(float x, float y, float w, float h, unsigned color) { C2D_DrawRectSolid(x, y, 0.5f, w, h, rgb(color)); }

struct Button {
    float x, y, w, h;
    bool hit(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
    void draw(const std::string& label, bool active = false, float scale = 0.45f) const {
        box(x + 1, y + 1, w - 2, h - 2, active ? kAccent : kPanel);
        float tw = textWidth(label, scale);
        text(label, x + std::max(3.0f, (w - tw) / 2), y + (h - 30 * scale) / 2, scale, kWhite);
    }
};

// --- Émoticônes ------------------------------------------------------------
const size_t kMaxEmotes = 96;
const float kEmoteSize = 15, kEmoteRoom = 17, kEmoteMaxRoom = 34;
const float kBadgeRoom = 14;  // un badge et sa marge

struct Emotes {
    struct Entry {
        C3D_Tex tex;
        Tex3DS_SubTexture sub;
        int width = 0, height = 0;
        bool asked = false;
        unsigned used = 0;
    };
    std::unordered_map<std::string, Entry> cache;
    EmoteLoader loader;
    unsigned frame = 0;

    // Largeur à réserver : connue pour les émoticônes déjà chargées, carrée sinon.
    float room(const std::string& id) {
        auto it = cache.find(id);
        if (it == cache.end() || !it->second.width) return kEmoteRoom;
        float w = it->second.width * std::min(1.0f, kEmoteSize / it->second.height) + 2;
        return std::max(kEmoteRoom, std::min(w, kEmoteMaxRoom));
    }

    void draw(const std::string& id, float x, float y, float space, float size = kEmoteSize) {
        Entry& e = cache[id];
        e.used = frame;
        if (!e.width) {
            if (!e.asked) e.asked = loader.request(id);
            box(x + 4, y + 5, 7, 7, kPanel);
            return;
        }
        C2D_Image image{&e.tex, &e.sub};
        float scale = std::min(1.0f, std::min(size / e.height, space / e.width));
        C2D_DrawImageAt(image, x, y, 0.5f, nullptr, scale, scale);
    }

    // À appeler quand le GPU est au repos (juste après C3D_FrameBegin).
    void update() {
        frame++;
        EmoteImage image;
        if (!loader.next(image) || !image.width) return;
        while (cache.size() > kMaxEmotes) {
            auto oldest = cache.end();
            for (auto it = cache.begin(); it != cache.end(); ++it)
                if (it->second.used + 1 < frame && (oldest == cache.end() || it->second.used < oldest->second.used))
                    oldest = it;
            if (oldest == cache.end()) break;
            if (oldest->second.width) C3D_TexDelete(&oldest->second.tex);
            cache.erase(oldest);
        }
        Entry& e = cache[image.id];
        int tw = image.width > 32 ? 64 : 32;  // texture double pour les émoticônes larges
        if (e.width || !C3D_TexInit(&e.tex, tw, 32, GPU_RGBA8)) return;
        C3D_TexSetFilter(&e.tex, GPU_LINEAR, GPU_LINEAR);
        u32* out = static_cast<u32*>(e.tex.data);
        memset(out, 0, tw * 32 * 4);
        for (int y = 0; y < image.height; y++)
            for (int x = 0; x < image.width; x++) {
                // La mémoire des textures est rangée par blocs de 8x8 en ordre de Morton.
                unsigned m = 0;
                for (int bit = 0; bit < 3; bit++) m |= (((x >> bit) & 1) << (2 * bit)) | (((y >> bit) & 1) << (2 * bit + 1));
                const unsigned char* p = &image.rgba[(y * image.width + x) * 4];
                out[((y >> 3) * (tw >> 3) + (x >> 3)) * 64 + m] = (u32(p[0]) << 24) | (u32(p[1]) << 16) | (u32(p[2]) << 8) | p[3];
            }
        C3D_TexFlush(&e.tex);
        e.width = image.width;
        e.height = image.height;
        e.sub = {u16(image.width), u16(image.height), 0.0f, 1.0f, image.width / float(tw), 1.0f - image.height / 32.0f};
        e.used = frame;
    }

    void clear() {
        for (auto& item : cache)
            if (item.second.width) C3D_TexDelete(&item.second.tex);
        cache.clear();
    }
} gEmotes;

float cachedWidth(const std::string& s, float scale) {
    float total = 0;
    for (size_t i = 0; i < s.size();) {
        size_t next = utf8Next(s, i);
        total += glyphWidth(s.substr(i, next - i)) * scale;
        i = next;
    }
    return total;
}

// --- Clavier et fichiers ---------------------------------------------------
double gLastLoop = 0;

std::string keyboard(const char* hint, const std::string& initial, int limit) {
    SwkbdState kb;
    static char buf[1024];
    swkbdInit(&kb, SWKBD_TYPE_NORMAL, 2, limit);
    swkbdSetHintText(&kb, hint);
    swkbdSetInitialText(&kb, initial.c_str());
    swkbdSetButton(&kb, SWKBD_BUTTON_LEFT, tr("Annuler", "Cancel"), false);
    swkbdSetButton(&kb, SWKBD_BUTTON_RIGHT, "OK", true);
    SwkbdButton b = swkbdInputText(&kb, buf, sizeof buf);
    gLastLoop = now();  // le clavier a suspendu la boucle : ce n'est pas une veille
    return b == SWKBD_BUTTON_RIGHT ? std::string(buf) : std::string();
}

std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

std::string readFile(const char* path) {
    char buf[128] = "";
    FILE* f = fopen(path, "r");
    if (!f) return "";
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    return trim(std::string(buf, n));
}

// --- Requêtes en arrière-plan ----------------------------------------------
struct Jobs {
    Worker worker;
    std::atomic<bool> done{false};
    bool busy = false;
    std::function<void()> apply;
    // work s'exécute à part et renvoie ce qu'il faut faire ensuite dans l'interface.
    bool start(std::function<std::function<void()>()> work) {
        if (busy) return false;
        done = false;
        busy = worker.start([this, work] { apply = work(); done = true; });
        return busy;
    }
    void poll() {
        if (!busy || !done) return;
        worker.join();
        busy = false;
        std::function<void()> fn = std::move(apply);
        if (fn) fn();
    }
} gJobs;

// --- Application -----------------------------------------------------------
enum Tab { kFollowed, kTop, kSearch, kAccount, kTabs };

struct Piece {
    float x;
    std::string text, emote;  // l'un des deux
    float room = 0;           // largeur réservée à l'émoticône
};

struct Row {
    std::string name;
    unsigned color;  // couleur du nom ; 0 : ligne système
    std::vector<Piece> pieces;
    std::vector<std::string> badges;  // images placées devant le nom
};

struct App {
    twitch::Session session;
    bool watching = false, quit = false;
    Tab tab = kTop;
    std::vector<twitch::Channel> list[3];
    std::string message;
    float scroll = 0;
    twitch::Channel channel;
    // Rediffusions : liste d'une chaîne, puis lecture.
    bool vodList = false, vodMode = false, paused = false;
    bool showMemory = false;
    double chatAt = 0;  // tchat lancé une fois la vidéo partie (ou à cette heure au plus tard)
    int cpuLimit = 30;
    double cpuAt = 0;
    bool info = false;                  // titre complet affiché à la place du tchat
    bool topDirty = true, bottomDirty = true;
    double lag = 0, skippedAt = 0, reportAt = 0;  // retard de l'image sur le son
    int loops = 0, seen[6] = {};
    int shownFrames = 0;
    std::unordered_map<std::string, std::vector<Row>> wrapped;  // titres déjà mis en page
    std::vector<twitch::Vod> vods;
    twitch::Vod vod;
    double seekTo = -1, seekAt = 0;  // déplacement demandé, appliqué après une courte pause
    std::deque<Row> chat;
    int chatScroll = 0;
    twitch::DeviceCode code;
    bool loggingIn = false, reload = false;  // reload : onglet à charger dès que possible
    double nextPoll = 0, codeExpiry = 0;

    void load(Tab which, const std::string& query = "") {
        twitch::Session s = session;
        message = tr("Chargement...", "Loading...");
        std::string before = s.access;
        bool started = gJobs.start([this, which, query, s, before]() mutable -> std::function<void()> {
            http::Client h;
            std::vector<twitch::Channel> result;
            std::string error;
            bool ok;
            if (which == kFollowed) ok = twitch::followed(h, s, result, error);
            else if (which == kTop) ok = twitch::topStreams(h, result, error);
            else if (s.loggedIn()) ok = twitch::search(h, s, query, result, error);
            else {
                twitch::Channel c;
                ok = twitch::lookup(h, twitch::cleanLogin(query), c, error);
                if (ok) result.push_back(c);
            }
            return [this, which, result, error, ok, s, before] {
                adopt(s, before);
                list[which] = result;
                if (which != tab) return;
                scroll = 0;
                if (!ok) message = error;
                else message = result.empty() ? (which == kFollowed ? tr("Aucune chaîne suivie", "No followed channel") : tr("Aucun résultat", "No result")) : "";
            };
        });
        if (!started) {
            message = tr("Patientez...", "Please wait...");
            reload = which != kSearch;
        }
    }

    bool chatRenewed = false;

    void renewChat() {
        chatRenewed = true;
        twitch::Session s = session;
        std::string before = s.access, login = channel.login;
        gJobs.start([this, s, before, login]() mutable -> std::function<void()> {
            http::Client h;
            std::string error;
            bool ok = twitch::refresh(h, s, error);
            return [this, s, before, login, ok, error] {
                adopt(s, before);
                if (!watching || channel.login != login) return;
                if (ok) gChat.start(channel.login, session.login, session.access);
                else addChat({"", error, 0, {}});
            };
        });
    }

    // Reprend les jetons renouvelés pendant une requête.
    void adopt(const twitch::Session& s, const std::string& before) {
        // Rien à reprendre, ou le compte a changé entre-temps.
        if (s.access == before || session.access != before) return;
        session = s;
        session.save(kSessionFile);
    }

    void showVods(const twitch::Channel& c) {
        if (gJobs.busy) { message = tr("Patientez...", "Please wait..."); return; }
        channel = c;
        vodList = true;
        vods.clear();
        scroll = 0;
        message = tr("Chargement...", "Loading...");
        std::string login = c.login;
        gJobs.start([this, login]() -> std::function<void()> {
            http::Client h;
            std::vector<twitch::Vod> result;
            std::string error;
            bool ok = twitch::vods(h, login, result, error);
            return [this, login, result, error, ok] {
                if (!vodList || channel.login != login) return;
                vods = result;
                message = !ok ? error : result.empty() ? tr("Aucune rediffusion disponible", "No past broadcast available") : "";
            };
        });
    }

    void closeVods() {
        vodList = false;
        scroll = 0;
        message = "";
    }

    void show(Tab which) {
        vodList = false;
        tab = which;
        scroll = 0;
        message = "";
        if (which == kFollowed) {
            if (session.loggedIn()) load(which);
            else message = tr("Connectez-vous dans l'onglet Compte", "Log in from the Account tab");
        } else if (which == kTop) {
            load(which);
        }
    }

    void askSearch() {
        std::string q = keyboard(session.loggedIn() ? tr("Chercher une chaîne", "Search for a channel") : tr("Nom exact de la chaîne", "Exact channel name"), "", 50);
        if (!trim(q).empty()) load(kSearch, trim(q));
    }

    void play(double offset = 0) {
        gPlayer.stop();
        resetAudio();
        gVideo.width = 0;
        gThreadsMade = 0;
        seekTo = -1;
        gPlayer.start(vodMode ? vod.id : channel.login, false, vodMode, offset);
    }

    void watch(const twitch::Channel& c) {
        channel = c;
        watching = true;
        vodMode = paused = gPaused = false;
        chat.clear();
        chatScroll = 0;
        chatAt = now() + 25;
        play();
        addChat({"", tr("Le tchat démarre avec la vidéo...", "The chat starts with the video..."), 0, {}});
    }

    void watchVod(const twitch::Vod& v) {
        vod = v;
        watching = vodMode = true;
        chatAt = 0;
        paused = gPaused = false;
        play();
    }

    // Le second cœur fait aussi tourner le réseau de la console : le décodeur ne
    // doit en prendre une grande part que pendant la lecture, et jamais tout.
    void balance() {
        bool playing = watching && gPlayer.running() && gPlayer.ready();
        if (now() >= cpuAt) {
            cpuAt = now() + 1;
            // 80 % est la mesure du prototype ; le réseau reprend sa part quand sa réserve baisse.
            // Le réseau n'a la priorité que si sa réserve est vraiment basse.
            int want = !playing ? 30 : gPlayer.buffered() < 3 ? 60 : lag > 0.1 ? 80 : 72;
            if (want != cpuLimit) {
                cpuLimit = want;
                APT_SetAppCpuTimeLimit(want);
            }
        }
        // Les émoticônes ne sont téléchargées que si la vidéo a de l'avance.
        gEmotes.loader.pause(watching && !gPlayer.failed() && !gPlayer.ended() && (!playing || gPlayer.buffered() < 8));
        if (chatAt > 0 && watching && (playing || gPlayer.failed() || now() > chatAt)) {
            chatAt = 0;
            gChat.start(channel.login, session.login, session.access);
            chatRenewed = false;
        }
    }

    void back() {
        chatAt = 0;
        info = false;
        typing = false;
        draft.clear();
        gChat.stop();
        gPlayer.stop();
        resetAudio();
        watching = paused = gPaused = false;
        seekTo = -1;
        gVideo.width = 0;
    }

    double position() { return seekTo >= 0 ? seekTo : gPlayer.position(gAudio.clock); }

    void togglePause() { paused = gPaused = !paused; }

    // Plusieurs appuis rapprochés ne relancent la lecture qu'une fois.
    void seek(double target) {
        double end = gPlayer.length() > 0 ? gPlayer.length() : vod.seconds;
        seekTo = std::max(0.0, std::min(target, std::max(0.0, end - 10)));
        seekAt = now() + 0.6;
    }

    // Reprend après un changement de mode ou une veille.
    void restart() { play(vodMode ? position() : 0); }

    void write() {
        if (chatAt > 0) return;
        if (!gChat.canSend()) {
            addChat({"", tr("Connectez-vous (onglet Compte) pour écrire", "Log in (Account tab) to write"), 0, {}});
            return;
        }
        typing = true;
        picking = false;
        frenchKeys = azerty();
        symbols = false;
        shift = 0;
        bottomDirty = true;
    }

    // --- Clavier du tchat ----------------------------------------------------
    // Le clavier de la console prend toute la machine et fige l'image : celui-ci est
    // dessiné par l'application, la vidéo continue pendant qu'on écrit.
    struct Key {
        Button box;
        std::string label, value;  // value vide : touche de commande
        int action;
    };
    enum { kType, kShift, kErase, kPage, kSend, kEmotes, kPrev, kNext };
    static const int kPerPage = 24;  // 8 colonnes, 3 lignes
    bool picking = false;           // grille des émoticônes à la place des lettres
    int emotePage = 0;
    std::vector<std::pair<std::string, std::string>> choices;  // relevées à l'ouverture
    bool typing = false, symbols = false;
    int shift = 0;  // 0 minuscules, 1 une majuscule, 2 verrouillé
    const Button kLayoutButton{224, 2, 92, 24};

    static bool azerty() {
        std::string saved = readFile(kLayoutFile);
        if (saved.compare(0, 6, "azerty") == 0) return true;
        if (saved.compare(0, 6, "qwerty") == 0) return false;
        return language() == kFrench;
    }
    bool frenchKeys = false;  // lu à l'ouverture du clavier : pas la carte SD à chaque image
    std::string draft;
    int pressed = -1;
    double pressedUntil = 0;

    std::vector<Key> keyboardKeys() const {
        const bool french = frenchKeys;
        std::string rows[3];
        if (symbols) {
            rows[0] = "1 2 3 4 5 6 7 8 9 0";
            rows[1] = shift ? "- _ / * + = & % < >" : "! ? ' \" : ; ( ) @ #";
            rows[2] = "é è ê à ç ù î";
        } else {
            rows[0] = french ? "a z e r t y u i o p" : "q w e r t y u i o p";
            rows[1] = french ? "q s d f g h j k l m" : "a s d f g h j k l '";
            rows[2] = french ? "w x c v b n '" : "z x c v b n m";
        }
        std::vector<Key> out;
        if (picking) {
            const int pages = std::max(1, int(choices.size() + kPerPage - 1) / kPerPage);
            for (int i = 0; i < kPerPage && emotePage * kPerPage + i < int(choices.size()); i++)
                out.push_back({{float(i % 8 * 40), float(114 + i / 8 * 31), 40, 31}, "", choices[emotePage * kPerPage + i].first, kType});
            out.push_back({{0, 207, 56, 31}, "abc", "", kEmotes});
            out.push_back({{56, 207, 48, 31}, "<<", "", kPrev});
            out.push_back({{104, 207, 64, 31}, std::to_string(emotePage + 1) + "/" + std::to_string(pages), "", kNext});
            out.push_back({{168, 207, 48, 31}, ">>", "", kNext});
            out.push_back({{216, 207, 48, 31}, "<-", "", kErase});
            out.push_back({{264, 207, 56, 31}, tr("Envoyer", "Send"), "", kSend});
            return out;
        }
        for (int r = 0; r < 3; r++) {
            float x = r == 2 ? 48 : 0, y = 114 + r * 31;
            for (size_t at = 0; at < rows[r].size();) {
                size_t end = std::min(rows[r].find(' ', at), rows[r].size());
                std::string c = rows[r].substr(at, end - at);
                if (!symbols && shift && c.size() == 1) c[0] = toupper(c[0]);
                out.push_back({{x, y, 32, 31}, c, c, kType});
                x += 32;
                at = end + 1;
            }
        }
        out.push_back({{0, 176, 48, 31}, symbols ? "#+=" : shift == 2 ? "MAJ" : "Maj", "", kShift});
        if (language() != kFrench && !out.empty()) out.back().label = symbols ? "#+=" : shift == 2 ? "CAPS" : "Shift";
        out.push_back({{272, 176, 48, 31}, "<-", "", kErase});
        out.push_back({{0, 207, 56, 31}, symbols ? "abc" : "123", "", kPage});
        out.push_back({{56, 207, 40, 31}, ":)", "", kEmotes});
        out.push_back({{96, 207, 32, 31}, ",", ",", kType});
        out.push_back({{128, 207, 104, 31}, tr("espace", "space"), " ", kType});
        out.push_back({{232, 207, 32, 31}, ".", ".", kType});
        out.push_back({{264, 207, 56, 31}, tr("Envoyer", "Send"), "", kSend});
        return out;
    }

    void eraseLast() {
        while (!draft.empty() && (static_cast<unsigned char>(draft.back()) & 0xc0) == 0x80) draft.pop_back();
        if (!draft.empty()) draft.pop_back();
        bottomDirty = true;
    }

    void sendDraft() {
        if (!trim(draft).empty()) gChat.send(draft);
        draft.clear();
        typing = false;
        chatScroll = 0;
        bottomDirty = true;
    }

    void keyTap(int x, int y) {
        if (kBackButton.hit(x, y)) { typing = false; bottomDirty = true; return; }  // le brouillon reste
        if (kLayoutButton.hit(x, y)) {
            frenchKeys = !frenchKeys;
            pressed = -1;
            if (FILE* f = fopen(kLayoutFile, "w")) {
                fputs(frenchKeys ? "azerty" : "qwerty", f);
                fclose(f);
            }
            bottomDirty = true;
            return;
        }
        const std::vector<Key> all = keyboardKeys();
        for (size_t i = 0; i < all.size(); i++) {
            const Key& k = all[i];
            if (!k.box.hit(x, y)) continue;
            pressed = int(i);
            pressedUntil = now() + 0.12;
            bottomDirty = true;
            if (k.action == kType && picking) {
                // Le nom d'une émoticône doit être un mot à part.
                std::string word = (draft.empty() || draft.back() == ' ' ? "" : " ") + k.value + " ";
                if (draft.size() + word.size() <= 500) draft += word;
            } else if (k.action == kEmotes) {
                picking = !picking;
                pressed = -1;
                if (picking) {
                    choices = gEmotes.loader.choices();
                    emotePage = 0;
                }
            } else if (k.action == kPrev || k.action == kNext) {
                const int pages = std::max(1, int(choices.size() + kPerPage - 1) / kPerPage);
                emotePage = (emotePage + (k.action == kNext ? 1 : pages - 1)) % pages;
                pressed = -1;
            } else if (k.action == kType) {
                if (draft.size() + k.value.size() <= 500) draft += k.value;
                if (shift == 1 && !symbols) shift = 0;
            } else if (k.action == kShift) shift = symbols ? !shift : (shift + 1) % 3;
            else if (k.action == kErase) eraseLast();
            else if (k.action == kPage) { symbols = !symbols; shift = 0; pressed = -1; }
            else sendDraft();
            return;
        }
    }

    void drawKeyboard() {
        kBackButton.draw("<", false, 0.55f);
        text("Message", 48, 6, 0.5f, kGrey);
        kLayoutButton.draw(frenchKeys ? "AZERTY" : "QWERTY");
        drawChatRows(4, 28);
        box(2, 92, 316, 20, kPanel);
        // La fin du message reste visible.
        std::string tail = draft + "|";
        while (tail.size() > 1 && textWidth(tail, 0.45f) > 306) {
            size_t n = 1;
            while (n < tail.size() && (static_cast<unsigned char>(tail[n]) & 0xc0) == 0x80) n++;
            tail.erase(0, n);
        }
        text(tail, 7, 95, 0.45f, kWhite);
        const std::vector<Key> all = keyboardKeys();
        for (size_t i = 0; i < all.size(); i++) {
            all[i].box.draw(all[i].label, (int(i) == pressed && now() < pressedUntil) || all[i].action == kSend,
                            all[i].action == kType && all[i].value != " " ? 0.55f : 0.42f);
            // Dans la grille, les touches sont dans le même ordre que la liste.
            if (picking && all[i].action == kType)
                gEmotes.draw(choices[emotePage * kPerPage + i].second, all[i].box.x + 6, all[i].box.y + 4, 30, 23);
        }
    }

    void drawChatRows(int count, float y) {
        int end = int(chat.size()) - chatScroll;
        for (int i = std::max(0, end - count); i < end; i++, y += 15.8f) {
            const Row& r = chat[i];
            if (!r.name.empty()) {
                // Les couleurs très sombres seraient illisibles sur ce fond.
                unsigned c = r.color, light = ((c >> 16) & 255) + ((c >> 8) & 255) + (c & 255);
                float x = 5;
                for (const std::string& badge : r.badges) {
                    gEmotes.draw(badge, x, y + 1, kBadgeRoom - 2);
                    x += kBadgeRoom;
                }
                text(r.name, x, y, 0.45f, light < 200 ? kAccent : c);
            }
            drawPieces(r, 0, y, 0.45f, r.color ? kWhite : kGrey);
        }
    }

    // Découpe un texte en lignes de la largeur voulue, images comprises.
    std::vector<Row> wrap(const std::string& name, unsigned color, const std::string& t,
                          const std::vector<Emote>& emotes, float scale, float right,
                          const std::vector<std::string>& badges = {}) {
        std::vector<Row> lines;
        float space = glyphWidth(" ") * scale;
        float x = 5 + (name.empty() ? 0 : cachedWidth(name, scale) + badges.size() * kBadgeRoom);
        Row row{name, color, {}, badges};
        std::string run;  // texte en cours d'assemblage
        float runX = x;
        auto flush = [&]() {
            if (!run.empty()) row.pieces.push_back({runX, run, ""});
            run.clear();
        };
        auto newLine = [&]() {
            flush();
            lines.push_back(row);
            row = Row{"", row.color, {}, {}};
            x = 5;
        };
        auto word = [&](std::string w) {
            while (!w.empty()) {
                float width = cachedWidth(w, scale);
                if (x + width <= right) {
                    if (run.empty()) runX = x;
                    run += w;
                    x += width;
                    break;
                }
                if (x > 5 && width <= right - 5) { newLine(); continue; }
                size_t n = fit(w, scale, std::max(right - x, 20.0f));  // mot trop long
                if (run.empty()) runX = x;
                run += w.substr(0, n);
                w.erase(0, n);
                newLine();
            }
        };
        size_t at = 0, emote = 0;
        while (at < t.size()) {
            if (emote < emotes.size() && emotes[emote].begin == at) {
                flush();
                float room = gEmotes.room(emotes[emote].id);
                if (x + room > right) newLine();
                row.pieces.push_back({x, "", emotes[emote].id, room});
                x += room;
                at = emotes[emote++].end;
                continue;
            }
            size_t limit = emote < emotes.size() ? emotes[emote].begin : t.size();
            if (t[at] == ' ') {
                if (!run.empty()) run += ' ';
                x += space;
                at++;
                continue;
            }
            size_t end = std::min(t.find(' ', at), limit);
            if (end == std::string::npos || end <= at) end = limit > at ? limit : t.size();
            word(t.substr(at, end - at));
            at = end;
        }
        if (!row.name.empty() || !row.pieces.empty() || !run.empty()) newLine();
        return lines;
    }

    void addChat(const ChatLine& line) {
        std::vector<Emote> emotes = line.emotes;
        emoji::annotate(line.text, emotes);
        std::string name = line.name.empty() ? "" : line.name + " : ";
        for (Row& row : wrap(name, line.name.empty() ? 0 : line.color, line.text, emotes, 0.45f, 316, line.badgeImages)) {
            chat.push_back(row);
            if (chatScroll) chatScroll++;
        }
        while (chat.size() > 120) chat.pop_front();
        bottomDirty = true;
    }

    const std::vector<Row>& title(const std::string& text, float scale, float right) {
        std::string key = std::to_string(int(right)) + '|' + std::to_string(int(scale * 100)) + '|' + text;
        auto found = wrapped.find(key);
        if (found != wrapped.end()) return found->second;
        if (wrapped.size() > 200) wrapped.clear();
        std::string clean = text;
        for (char& c : clean)
            if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        std::vector<Emote> emotes;
        emoji::annotate(clean, emotes);
        return wrapped[key] = wrap("", 1, clean, emotes, scale, right);
    }

    // Une ligne mise en page ; dx décale l'ensemble.
    void drawPieces(const Row& r, float dx, float y, float scale, unsigned color) {
        for (const Piece& p : r.pieces) {
            if (p.emote.empty()) text(p.text, p.x + dx, y, scale, color);
            else gEmotes.draw(p.emote, p.x + dx, y, p.room);
        }
    }

    // Première ligne seulement, avec « ... » si le titre continue.
    void drawTitleLine(const std::string& t, float x, float y, float scale, float width, unsigned color) {
        const std::vector<Row>& lines = title(t, scale, width);
        if (lines.empty()) return;
        drawPieces(lines[0], x - 5, y, scale, color);
        if (lines.size() > 1) text("...", x + width - 5, y, scale, color);
    }

    void drawInfo() {
        float y = 36;
        for (const Row& r : title(channel.title.empty() ? std::string(tr("Titre inconnu", "Unknown title")) : channel.title, 0.55f, 314)) {
            drawPieces(r, 0, y, 0.55f, kWhite);
            y += 19;
        }
        if (!channel.game.empty()) text(ellipsis(channel.game, 0.48f, 308), 6, y + 8, 0.48f, kAccent);
        if (channel.viewers > 0)
            text(std::to_string(channel.viewers) + tr(" spectateurs", " viewers"), 6, y + 28, 0.45f, kGrey);
        text(tr("Toucher pour revenir au tchat", "Tap to go back to the chat"), 6, 220, 0.42f, kGrey);
    }

    void login() {
        if (session.clientId.empty()) {
            message = tr("Saisissez d'abord l'identifiant d'application", "Enter the application ID first");
            return;
        }
        twitch::Session s = session;
        message = tr("Demande d'un code...", "Requesting a code...");
        gJobs.start([this, s]() -> std::function<void()> {
            http::Client h;
            twitch::DeviceCode c;
            std::string error;
            bool ok = twitch::deviceStart(h, s, c, error);
            return [this, c, error, ok] {
                if (!ok) { message = error; return; }
                code = c;
                loggingIn = true;
                message = tr("En attente de votre validation...", "Waiting for your approval...");
                nextPoll = now() + c.interval;
                codeExpiry = now() + c.expires;
            };
        });
    }

    void pollLogin() {
        if (!loggingIn || gJobs.busy || now() < nextPoll) return;
        if (now() > codeExpiry) {
            loggingIn = false;
            message = tr("Code expiré, recommencez", "Code expired, start again");
            return;
        }
        nextPoll = now() + code.interval;
        twitch::Session s = session;
        twitch::DeviceCode c = code;
        gJobs.start([this, s, c]() mutable -> std::function<void()> {
            http::Client h;
            std::string error;
            twitch::Poll r = twitch::devicePoll(h, s, c, error);
            // Un renouvellement tout de suite : une application « confidentielle » ne le
            // peut pas, et mieux vaut le dire maintenant que dans quelques heures.
            std::string why;
            if (r == twitch::Poll::Done && !twitch::refresh(h, s, why) && why.find("Public") != std::string::npos) {
                r = twitch::Poll::Failed;
                error = why;
            }
            return [this, s, r, error] {
                if (!loggingIn || r == twitch::Poll::Waiting) return;
                loggingIn = false;
                if (r == twitch::Poll::Failed) { message = error; return; }
                session = s;
                session.save(kSessionFile);
                message = "";
                show(kFollowed);
            };
        });
    }

    void logout() {
        session.clear();
        session.save(kSessionFile);
        list[kFollowed].clear();
        message = tr("Déconnecté", "Logged out");
    }

    void askClientId() {
        std::string id = trim(keyboard(tr("Identifiant d'application (Client ID)", "Application ID (Client ID)"), session.clientId, 40));
        if (id.empty() || id == session.clientId) return;
        session.clear();
        session.clientId = id;
        session.save(kSessionFile);
        message = tr("Identifiant enregistré", "ID saved");
    }

    // --- Entrées -----------------------------------------------------------
    static Button vodButton(float y) { return {264, y + 18, 50, 20}; }
    const Button kVodBack{0, 0, 44, 30};
    const Button kRewind{4, 172, 100, 34}, kPause{110, 172, 100, 34}, kForward{216, 172, 100, 34};
    const Button kLongRewind{4, 208, 100, 30}, kLongForward{216, 208, 100, 30};
    static Button tabButton(int i) { return {float(i * 80), 0, 80, 30}; }
    const Button kSearchButton{60, 34, 200, 28};
    const Button kIdButton{30, 84, 260, 34}, kLoginButton{30, 124, 260, 34};
    const Button kLangButton{30, 164, 260, 28};
    const Button kBackButton{0, 0, 44, 30}, kWriteButton{250, 0, 70, 30};
    float listTop() const { return tab == kSearch && !vodList ? 66 : 32; }
    size_t rows() const { return vodList ? vods.size() : list[tab].size(); }

    void tap(int x, int y) {
        if (watching && typing) { keyTap(x, y); return; }
        if (watching) {
            if (kBackButton.hit(x, y)) back();
            else if (!vodMode && y < 30 && x >= 44 && x < 250) info = !info;
            else if (!vodMode && info && y >= 30) info = false;
            else if (!vodMode) {
                if (kWriteButton.hit(x, y)) write();
            } else if (kRewind.hit(x, y)) seek(position() - 30);
            else if (kForward.hit(x, y)) seek(position() + 30);
            else if (kLongRewind.hit(x, y)) seek(position() - 300);
            else if (kLongForward.hit(x, y)) seek(position() + 300);
            else if (kPause.hit(x, y)) togglePause();
            else if (y >= 132 && y < 168) {  // barre de progression
                double end = gPlayer.length() > 0 ? gPlayer.length() : vod.seconds;
                seek(end * std::max(0, std::min(x - 10, 300)) / 300.0);
            }
            return;
        }
        for (int i = 0; i < kTabs && !vodList; i++)
            if (tabButton(i).hit(x, y)) {
                if (!loggingIn) show(Tab(i));
                return;
            }
        if (tab == kAccount) {
            if (loggingIn) {
                if (kLoginButton.hit(x, 140) && y > 190) { loggingIn = false; message = ""; }
            } else if (kLangButton.hit(x, y)) {
                toggleLanguage();
            } else if (session.loggedIn()) {
                if (kLoginButton.hit(x, y)) logout();
            } else if (kIdButton.hit(x, y)) {
                askClientId();
            } else if (kLoginButton.hit(x, y)) {
                login();
            }
            return;
        }
        if (vodList) {
            if (y < listTop()) {
                if (kVodBack.hit(x, y)) closeVods();
                return;
            }
        } else if (tab == kSearch && kSearchButton.hit(x, y)) {
            askSearch();
            return;
        }
        if (y < listTop()) return;
        int i = int((y - listTop() + scroll) / 42);
        if (i < 0 || i >= int(rows())) return;
        if (vodList) {
            watchVod(vods[i]);
            return;
        }
        twitch::Channel c = list[tab][i];
        // Hors ligne, il ne reste que les rediffusions.
        if (c.viewers < 0 || vodButton(listTop() - scroll + i * 42).hit(x, y)) showVods(c);
        else watch(c);
    }

    void drag(int dy) {
        if (watching && (vodMode || typing)) return;
        if (watching) {
            static int rest = 0;
            rest += dy;
            chatScroll += rest / 15;
            rest %= 15;
            chatScroll = std::max(0, std::min(chatScroll, std::max(0, int(chat.size()) - 13)));
        } else if (tab != kAccount || vodList) {
            float max = std::max(0.0f, rows() * 42 - (240 - listTop()));
            scroll = std::max(0.0f, std::min(scroll - dy, max));
        }
    }

    void keys(u32 down) {
        if (down & KEY_START) quit = true;
        if (down & KEY_SELECT) showMemory = !showMemory;
        if (watching && typing) {
            if (down & KEY_B) { typing = false; bottomDirty = true; }
            else if (down & KEY_X) eraseLast();
            else if (down & KEY_A) sendDraft();
        } else if (watching) {
            if (down & KEY_B) back();
            else if (vodMode) {
                if (down & KEY_A) togglePause();
                if (down & KEY_DLEFT) seek(position() - 30);
                if (down & KEY_DRIGHT) seek(position() + 30);
                if (down & KEY_L) seek(position() - 300);
                if (down & KEY_R) seek(position() + 300);
            } else if (down & KEY_Y) write();
            else if (down & KEY_A) { chatScroll = 0; play(); }  // revenir au direct
        } else if (vodList) {
            if (down & KEY_B) closeVods();
            if (down & KEY_L) show(Tab((tab + kTabs - 1) % kTabs));
            if (down & KEY_R) show(Tab((tab + 1) % kTabs));
        } else {
            if (down & KEY_L) show(Tab((tab + kTabs - 1) % kTabs));
            if (down & KEY_R) show(Tab((tab + 1) % kTabs));
            if ((down & KEY_B) && loggingIn) { loggingIn = false; message = ""; }
        }
    }

    void update() {
        gJobs.poll();
        if (reload && !gJobs.busy) {
            reload = false;
            if (!watching && !loggingIn && !vodList) show(tab);
        }
        pollLogin();
        balance();
        if (!watching) return;
        loops++;
        if (seekTo >= 0 && now() >= seekAt) play(seekTo);
        // Jeton refusé par le tchat : on le renouvelle, une fois, puis on se reconnecte.
        if (!chatRenewed && !gJobs.busy && gChat.takeAuthFailure()) renewChat();
        std::vector<ChatLine> lines;
        gChat.drain(lines);
        gEmotes.loader.channel(gChat.roomId());
        for (ChatLine& l : lines) {
            gEmotes.loader.annotate(l);
            addChat(l);
        }
        // Le décodeur ne suit pas : on saute plutôt que de laisser le son prendre de l'avance.
        if (!paused && lag > 1.2 && now() - skippedAt > 4 && gPlayer.catchUp(gAudio.clock)) {
            logf("image en retard de %.1f s : reprise a l'image cle suivante", lag);
            skippedAt = now();
            lag = 0;
        }
        if (now() >= reportAt) {
            reportAt = now() + 20;
            if (shownFrames) logf("affichage : %d images en 20 s, retard %.2f s, coeur %d %%", shownFrames, lag, cpuLimit);
            // Différences depuis la mesure précédente (les compteurs repartent à chaque lecture).
            int decoded = gPlayer.decodedFrames(), dropped = gPlayer.droppedFrames(),
                skipped = gPlayer.skippedPackets(), busy = gPlayer.decodeBusyMs();
            auto since = [](int now, int before) { return now >= before ? now - before : now; };
            if (shownFrames)
                logf("mesure : decodees %d, en retard jetees %d, sautees %d, decodeur %d ms, boucle %d, file %d",
                     since(decoded, seen[0]), since(dropped, seen[1]), since(skipped, seen[2]), since(busy, seen[3]),
                     loops, gPlayer.queuedFrames());
            int sent = gPlayer.sentFrames(), free = gPlayer.disposableFrames();
            if (shownFrames) logf("sautables sans degat : %d images sur %d", since(free, seen[5]), since(sent, seen[4]));
            seen[4] = sent; seen[5] = free;
            seen[0] = decoded; seen[1] = dropped; seen[2] = skipped; seen[3] = busy;
            loops = 0;
            shownFrames = 0;
        }
        AVFrame* f = nullptr;
        double clock = gAudio.clock;
        if (clock >= 0) f = gPlayer.takeFrame(clock);
        if (f) {
            gVideo.convert(f);
            topDirty = true;
            shownFrames++;
            double late = clock - f->pts / 1000000.0;
            if (late > -5 && late < 5) {
                lag = late;
                gPlayer.setLag(late);
            }
            av_frame_free(&f);
        }
    }

    // --- Affichage ---------------------------------------------------------
    // Affiché avec SELECT, et d'office quand la mémoire vient à manquer.
    void drawMemory() {
        static double next = 0;
        static unsigned used = 0, total = 0, low = 0;
        if (now() >= next) {
            next = now() + 0.5;
            struct mallinfo m = mallinfo();
            total = envGetHeapSize() / 1024;
            used = unsigned(m.uordblks) / 1024;
            if (!low || total - used < low) low = total - used;
        }
        if (!showMemory && total - used > 3 * 1024) return;
        char line[128];
        snprintf(line, sizeof line, tr("Memoire : %u / %u Ko (libre mini %u) - lineaire libre %lu Ko", "Memory: %u / %u KB (min free %u) - linear free %lu KB"), used, total, low,
                 (unsigned long)(linearSpaceFree() / 1024));
        box(0, 0, 400, 18, 0x000000);
        text(line, 4, 2, 0.42f, total - used > 3 * 1024 ? kWhite : 0xff6b6b);
    }

    void drawTop() {
        drawScreen();
        drawMemory();
    }

    void drawScreen() {
        if (!watching) {
            text("Twitch3DS", 130, 90, 1.1f, kAccent);
            std::string who = session.loggedIn() ? std::string(tr("Connecté : ", "Logged in: ")) + session.login : tr("Non connecté", "Not logged in");
            text(who, 200 - textWidth(who, 0.5f) / 2, 130, 0.5f, kGrey);
            return;
        }
        gVideo.draw();
        std::string status = gPlayer.status();
        if (status.empty() && !gPlayer.ready()) status = gPlayer.ended() ? tr("Fin de la vidéo", "End of the video") : tr("Mise en mémoire...", "Buffering...");
        if (paused) status = "Pause";
        static double waiting = 0;
        if (status.empty() || gPlayer.ready() || paused) waiting = now();
        if (showMemory || now() - waiting > 8) {
            box(0, 192, 400, 18, 0x000000);
            text(gPlayer.details(), 8, 194, 0.42f, kGrey);
        }
        if (!status.empty()) {
            box(0, 210, 400, 30, 0x000000);
            text(ellipsis(status, 0.55f, 388), 8, 216, 0.55f, kWhite);
        }
    }

    void drawVods() {
        float y = listTop() - scroll;
        for (const twitch::Vod& v : vods) {
            if (y > -42 && y < 240) {
                box(2, y + 1, 316, 40, kPanel);
                drawTitleLine(v.title, 8, y + 3, 0.48f, 300, kWhite);
                std::string sub = v.date + "  " + twitch::duration(v.seconds) + "  " + v.game;
                text(ellipsis(sub, 0.4f, 304), 8, y + 22, 0.4f, kGrey);
            }
            y += 42;
        }
    }

    void drawVodControls() {
        const std::vector<Row>& lines = title(vod.title, 0.45f, 314);
        for (size_t i = 0; i < lines.size() && i < 4; i++) drawPieces(lines[i], 0, 34 + i * 15.5f, 0.45f, kWhite);
        text(ellipsis(vod.date + "  " + vod.game, 0.42f, 308), 6, 98, 0.42f, kGrey);
        double end = gPlayer.length() > 0 ? gPlayer.length() : vod.seconds;
        double at = position();
        std::string times = twitch::duration(int(at)) + " / " + twitch::duration(int(end));
        text(times, 160 - textWidth(times, 0.55f) / 2, 118, 0.55f, kWhite);
        box(10, 144, 300, 8, kPanel);
        float done = end > 0 ? float(std::min(1.0, at / end)) * 300 : 0;
        box(10, 144, done, 8, kAccent);
        box(10 + done - 3, 140, 6, 16, kWhite);
        kRewind.draw("-30 s");
        kPause.draw(paused ? tr("Lecture", "Play") : "Pause", paused);
        kForward.draw("+30 s");
        kLongRewind.draw("-5 min");
        kLongForward.draw("+5 min");
    }

    // « Chargement... » et erreurs : au milieu d'une liste vide, sinon dans un bandeau en
    // bas, pour ne rien écrire par-dessus les noms.
    void drawNotice() {
        if (message.empty()) return;
        float y = listTop() + 40;
        if (rows()) {
            box(0, 222, 320, 18, kBack);
            y = 224;
        }
        text(ellipsis(message, 0.45f, 300), 12, y, 0.45f, kWhite);
    }

    void drawList() {
        const std::vector<twitch::Channel>& items = list[tab];
        float y = listTop() - scroll;
        for (const twitch::Channel& c : items) {
            if (y > -42 && y < 240) {
                box(2, y + 1, 316, 40, kPanel);
                std::string count = c.viewers < 0 ? tr("hors ligne", "offline") : c.viewers > 0 ? std::to_string(c.viewers) : tr("en direct", "live");
                float cw = textWidth(count, 0.4f);
                text(count, 312 - cw, y + 5, 0.4f, c.viewers < 0 ? kGrey : 0xff6b6b);
                text(ellipsis(c.name, 0.5f, 296 - cw), 8, y + 3, 0.5f, kWhite);
                std::string sub = c.viewers < 0 && c.title.empty() ? tr("Toucher pour les rediffusions", "Tap for past broadcasts")
                                  : c.game.empty() ? c.title : c.game + " - " + c.title;
                drawTitleLine(sub, 8, y + 22, 0.4f, 250, kGrey);
                vodButton(y).draw("VOD", true, 0.4f);
            }
            y += 42;
        }
    }

    void toggleLanguage() {
        language() = language() == kEnglish ? kFrench : kEnglish;
        if (FILE* f = fopen(kLangFile, "w")) {
            fputs(language() == kEnglish ? "en" : "fr", f);
            fclose(f);
        }
        message = "";
    }

    void drawAccount() {
        if (loggingIn) {
            text(tr("Sur un téléphone ou un PC, ouvrez :", "On a phone or a PC, open:"), 12, 40, 0.5f, kGrey);
            std::string url = code.url.substr(0, code.url.find('?'));
            text(ellipsis(url, 0.55f, 300), 12, 60, 0.55f, kWhite);
            text(tr("et saisissez ce code :", "and enter this code:"), 12, 90, 0.5f, kGrey);
            text(code.user, 160 - textWidth(code.user, 1.3f) / 2, 112, 1.3f, kAccent);
            text(message, 12, 170, 0.45f, kGrey);
            Button{30, 196, 260, 34}.draw(tr("Annuler (B)", "Cancel (B)"));
            return;
        }
        if (session.loggedIn()) {
            text(std::string(tr("Connecté : ", "Logged in: ")) + session.login, 30, 60, 0.6f, kWhite);
            kLoginButton.draw(tr("Se déconnecter", "Log out"));
        } else {
            text(session.clientId.empty() ? tr("Aucun identifiant d'application", "No application ID") : tr("Identifiant d'application enregistré", "Application ID saved"),
                 30, 52, 0.45f, kGrey);
            kIdButton.draw(tr("Saisir l'identifiant", "Enter the ID"));
            kLoginButton.draw(tr("Se connecter", "Log in"), !session.clientId.empty());
        }
        kLangButton.draw(language() == kEnglish ? "Language: English" : "Langue : Français");
        text(ellipsis(message, 0.45f, 300), 12, 226, 0.45f, kWhite);
    }

    void drawBottom() {
        if (watching && vodMode) {
            drawVodControls();
            kBackButton.draw("<", false, 0.55f);
            text(ellipsis(channel.name.empty() ? channel.login : channel.name, 0.5f, 260), 50, 7, 0.5f, kWhite);
            return;
        }
        if (watching) {
            if (typing) { drawKeyboard(); return; }
            if (info) drawInfo();
            else {
                drawChatRows(13, 33);
            }
            box(0, 0, 320, 30, kBack);
            kBackButton.draw("<", false, 0.55f);
            text(ellipsis(channel.name.empty() ? channel.login : channel.name, 0.5f, 170), 48, 7, 0.5f, kWhite);
            Button{226, 4, 20, 22}.draw("i", info);
            kWriteButton.draw(tr("Écrire", "Write"), gChat.canSend());
            return;
        }
        if (vodList) {
            drawVods();
            box(0, 0, 320, listTop(), kBack);
            kVodBack.draw("<", false, 0.55f);
            text(ellipsis(std::string(tr("VOD de ", "VODs of ")) + (channel.name.empty() ? channel.login : channel.name), 0.5f, 260), 52, 7, 0.5f, kWhite);
            drawNotice();
            return;
        }
        if (tab == kAccount) {
            drawAccount();
        } else {
            drawList();
            box(0, 0, 320, listTop(), kBack);
            if (tab == kSearch) kSearchButton.draw(session.loggedIn() ? tr("Chercher...", "Search...") : tr("Ouvrir une chaîne...", "Open a channel..."), true);
            drawNotice();
        }
        const char* names[kTabs] = {tr("Suivis", "Followed"), tr("En direct", "Live"), tr("Chercher", "Search"), tr("Compte", "Account")};
        for (int i = 0; i < kTabs; i++) tabButton(i).draw(names[i], i == tab);
    }
};
}

int main() {
    gfxInitDefault();
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);
    C2D_Init(C2D_DEFAULT_MAX_OBJECTS);
    C2D_Prepare();
    C3D_RenderTarget* top = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    C3D_RenderTarget* bottom = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);
    gText = C2D_TextBufNew(8192);
    gMeasure = C2D_TextBufNew(1024);
    gVideo.init();
    gVideo.y2r = R_SUCCEEDED(y2rInit());
    if (gVideo.y2r) {
        Y2RU_SetTransferEndInterrupt(true);
        Y2RU_GetTransferEndEvent(&gVideo.done);
    }
    romfsInit();
    mkdir("sdmc:/3ds", 0777);
    mkdir(kDir, 0777);
    const u32 kSocSize = 0x100000;
    u32* soc = static_cast<u32*>(memalign(0x1000, kSocSize));
    bool network = soc && R_SUCCEEDED(socInit(soc, kSocSize));
    sslcInit(0);  // source d'aléa de mbedTLS
    APT_SetAppCpuTimeLimit(30);
    http::init("romfs:/cacert.pem");
    av_log_set_level(AV_LOG_QUIET);

    gAudio.dsp = R_SUCCEEDED(ndspInit());
    if (gAudio.dsp) {
        gAudio.data = static_cast<s16*>(linearAlloc(kBuffers * Player::kMaxSamples * 4));
        ndspSetOutputMode(NDSP_OUTPUT_STEREO);
        ndspChnReset(0);
        ndspChnSetRate(0, Player::kRate * kSpeed);
        ndspChnSetFormat(0, NDSP_FORMAT_STEREO_PCM16);
        for (int i = 0; i < kBuffers; i++) {
            gAudio.wave[i] = ndspWaveBuf();
            gAudio.wave[i].data_pcm16 = gAudio.data + i * Player::kMaxSamples * 2;
        }
    }
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    gAudio.thread = threadCreate(audioThread, nullptr, 64 * 1024, prio - 1, -2, false);

    logOpen(std::string(kDir) + "/log.txt");
    logf("demarrage : memoire %lu Ko, lineaire libre %lu Ko, DSP %d", (unsigned long)(envGetHeapSize() / 1024),
         (unsigned long)(linearSpaceFree() / 1024), gAudio.dsp);
    gEmotes.loader.start();

    if (readFile(kLangFile).compare(0, 2, "fr") == 0) language() = kFrench;

    static App app;
    app.session.load(kSessionFile);
    std::string fileId = readFile(kClientFile);
    if (app.session.clientId.empty()) app.session.clientId = fileId;
    if (!network) app.message = tr("Pas de réseau", "No network");
    else app.show(app.session.loggedIn() ? kFollowed : kTop);
    if (!gAudio.dsp) app.message = tr("Pas de son : dspfirm.cdc absent (menu Rosalina)", "No sound: dspfirm.cdc missing (Rosalina menu)");

    touchPosition last{}, start{};
    bool touching = false, moved = false;
    gLastLoop = now();
    while (aptMainLoop() && !app.quit) {
        double t = now();
        // Retour de veille : on reprend au direct.
        if (app.watching && t - gLastLoop > 3) app.restart();
        gLastLoop = t;

        hidScanInput();
        u32 down = hidKeysDown(), held = hidKeysHeld(), up = hidKeysUp();
        app.keys(down);
        if (held & KEY_TOUCH) {
            touchPosition p;
            hidTouchRead(&p);
            if (!touching) {
                touching = true;
                moved = false;
                start = last = p;
            } else {
                if (abs(p.px - start.px) > 8 || abs(p.py - start.py) > 8) moved = true;
                if (moved) {
                    app.drag(int(p.py) - int(last.py));
                    last = p;
                }
            }
        } else if (touching && (up & KEY_TOUCH)) {
            touching = false;
            if (!moved) app.tap(start.px, start.py);
        }
        app.update();

        // Pendant la lecture, dessiner le tchat 60 fois par seconde prendrait le temps du
        // décodeur : chaque écran n'est refait que s'il a changé, et au moins 4 fois par seconde.
        static double refreshAt = 0;
        bool all = !app.watching || down || held || up || t >= refreshAt || gEmotes.loader.hasNext();
        if (all) refreshAt = t + 0.25;
        bool drawTop = all || app.topDirty, drawBottom = all || app.bottomDirty;
        app.topDirty = app.bottomDirty = false;
        if (!drawTop && !drawBottom) {
            svcSleepThread(4000000);
            continue;
        }
        C2D_TextBufClear(gText);
        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
        gEmotes.update();
        if (drawTop) {
            C2D_TargetClear(top, rgb(0x000000));
            C2D_SceneBegin(top);
            app.drawTop();
        }
        if (drawBottom) {
            C2D_TargetClear(bottom, rgb(kBack));
            C2D_SceneBegin(bottom);
            app.drawBottom();
        }
        C3D_FrameEnd(0);
    }

    gAudio.quit = true;
    if (gAudio.thread) {
        threadJoin(gAudio.thread, U64_MAX);
        threadFree(gAudio.thread);
    }
    gChat.stop();
    gPlayer.stop();
    gEmotes.loader.stop();
    gEmotes.clear();
    while (gJobs.busy) {
        gJobs.poll();
        svcSleepThread(10000000);
    }
    if (gAudio.dsp) {
        ndspExit();
        linearFree(gAudio.data);
    }
    http::shutdown();
    sslcExit();
    if (network) socExit();
    free(soc);
    romfsExit();
    if (gVideo.y2r) {
        svcCloseHandle(gVideo.done);
        y2rExit();
    }
    if (gVideo.texW)
        for (C3D_Tex& t : gVideo.tex) C3D_TexDelete(&t);
    C2D_TextBufDelete(gText);
    C2D_TextBufDelete(gMeasure);
    C2D_Fini();
    C3D_Fini();
    gfxExit();
    return 0;
}
