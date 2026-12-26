#include "lang.hpp"
#include "chat.hpp"
#include "log.hpp"
#include "http.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <curl/curl.h>

namespace irc {
std::string Message::tag(const std::string& key) const {
    size_t at = 0;
    while (at < tags.size()) {
        size_t end = tags.find(';', at);
        if (end == std::string::npos) end = tags.size();
        size_t eq = tags.find('=', at);
        if (eq < end && tags.compare(at, eq - at, key) == 0) return tags.substr(eq + 1, end - eq - 1);
        at = end + 1;
    }
    return "";
}

Message parse(const std::string& line) {
    Message m;
    size_t at = 0;
    auto word = [&]() {
        size_t end = line.find(' ', at);
        if (end == std::string::npos) end = line.size();
        std::string w = line.substr(at, end - at);
        at = end + 1;
        return w;
    };
    if (at < line.size() && line[at] == '@') m.tags = word().substr(1);
    if (at < line.size() && line[at] == ':') m.prefix = word().substr(1);
    if (at < line.size()) m.command = word();
    while (at < line.size()) {
        if (line[at] == ':') { m.params.push_back(line.substr(at + 1)); break; }
        m.params.push_back(word());
    }
    return m;
}

// Tag « emotes » : id:début-fin,début-fin/id:... (positions en caractères).
static void parseEmotes(const std::string& tag, const std::string& text, std::vector<Emote>& out) {
    std::vector<size_t> at;  // octet de début de chaque caractère
    for (size_t i = 0; i < text.size(); i++)
        if ((text[i] & 0xc0) != 0x80) at.push_back(i);
    at.push_back(text.size());
    size_t group = 0;
    while (group < tag.size()) {
        size_t next = tag.find('/', group);
        if (next == std::string::npos) next = tag.size();
        size_t colon = tag.find(':', group);
        if (colon < next) {
            std::string id = tag.substr(group, colon - group);
            bool safe = !id.empty() && id.size() < 64 &&
                        std::all_of(id.begin(), id.end(), [](char c) { return isalnum((unsigned char)c) || c == '_'; });
            for (size_t p = colon + 1; safe && p < next;) {
                char* rest = nullptr;
                unsigned long a = strtoul(tag.c_str() + p, &rest, 10);
                if (*rest != '-') break;
                unsigned long b = strtoul(rest + 1, &rest, 10);
                if (a <= b && b + 1 < at.size()) out.push_back({at[a], at[b + 1], id});
                p = size_t(rest - tag.c_str()) + 1;
            }
        }
        group = next + 1;
    }
    std::sort(out.begin(), out.end(), [](const Emote& a, const Emote& b) { return a.begin < b.begin; });
}

bool display(const Message& m, ChatLine& out) {
    out.emotes.clear();
    out.badges.clear();
    out.badgeImages.clear();
    if (m.command == "NOTICE" && m.params.size() > 1) { out = {"", m.params.back(), 0, {}}; return true; }
    if (m.command != "PRIVMSG" || m.params.size() < 2) return false;
    out.name = m.tag("display-name");
    if (out.name.empty()) out.name = m.prefix.substr(0, m.prefix.find('!'));
    out.text = m.params[1];
    if (out.text.compare(0, 8, "\x01" "ACTION ") == 0) out.text = out.text.substr(8, out.text.size() - 9);
    parseEmotes(m.tag("emotes"), out.text, out.emotes);
    out.badges = m.tag("badges");
    std::string color = m.tag("color");
    out.color = color.size() == 7 ? unsigned(strtoul(color.c_str() + 1, nullptr, 16)) : 0x9146ff;
    if (!out.color) out.color = 0x9146ff;
    return true;
}
}

void Chat::start(const std::string& channel, const std::string& login, const std::string& token) {
    stop();
    channel_ = channel;
    login_ = login;
    token_ = login.empty() ? "" : token;
    incoming_.clear();
    outgoing_.clear();
    room_.clear();
    quit_ = false;
    authFailed_ = false;
    if (!worker_.start([this] { run(); })) system(tr("Tchat : mémoire insuffisante", "Chat: out of memory"));
}

void Chat::stop() {
    quit_ = true;
    worker_.join();
}

bool Chat::send(const std::string& text) {
    if (!canSend()) return false;
    std::string clean;
    for (char c : text) if (c != '\r' && c != '\n') clean += c;
    if (clean.empty()) return true;
    {
        Lock lock(mutex_);
        outgoing_.push_back(clean.substr(0, 500));
    }
    return true;
}

std::string Chat::roomId() {
    Lock lock(mutex_);
    return room_;
}

void Chat::drain(std::vector<ChatLine>& out) {
    Lock lock(mutex_);
    out.swap(incoming_);
    incoming_.clear();
}

void Chat::post(const ChatLine& line) {
    Lock lock(mutex_);
    if (incoming_.size() < 60) incoming_.push_back(line);
}

namespace {
void nap() {
#ifdef __3DS__
    svcSleepThread(100000000LL);
#else
    struct timespec t{0, 100000000};
    nanosleep(&t, nullptr);
#endif
}

bool sendAll(CURL* c, const std::string& data, const std::atomic<bool>& quit) {
    size_t done = 0;
    for (int stalls = 0; done < data.size() && stalls < 50 && !quit;) {
        size_t n = 0;
        CURLcode rc = curl_easy_send(c, data.data() + done, data.size() - done, &n);
        if (rc == CURLE_AGAIN) { stalls++; nap(); continue; }
        if (rc != CURLE_OK) return false;
        done += n;
    }
    return done == data.size();
}

int onProgress(void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return static_cast<std::atomic<bool>*>(user)->load() ? 1 : 0;
}
}

void Chat::run() {
    for (int attempt = 0; !quit_ && attempt < 5; attempt++) {
        CURL* c = curl_easy_init();
        if (!c) break;
        curl_easy_setopt(c, CURLOPT_URL, "https://irc.chat.twitch.tv:443");
        curl_easy_setopt(c, CURLOPT_CONNECT_ONLY, 1L);
        curl_easy_setopt(c, CURLOPT_SSL_ENABLE_ALPN, 0L);
        curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
        curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, onProgress);
        curl_easy_setopt(c, CURLOPT_XFERINFODATA, &quit_);
        if (!http::caFile().empty()) curl_easy_setopt(c, CURLOPT_CAINFO, http::caFile().c_str());

        bool ok = curl_easy_perform(c) == CURLE_OK;
        std::string nick = token_.empty() ? "justinfan" + std::to_string(10000 + time(nullptr) % 80000) : login_;
        if (ok) {
            std::string hello = "CAP REQ :twitch.tv/tags twitch.tv/commands\r\n";
            if (!token_.empty()) hello += "PASS oauth:" + token_ + "\r\n";
            hello += "NICK " + nick + "\r\nJOIN #" + channel_ + "\r\n";
            ok = sendAll(c, hello, quit_);
        }
        std::string pending;
        // Nos propres messages ne reviennent pas : on les affiche avec le nom (majuscules
        // comprises), la couleur et les badges que Twitch annonce pour nous.
        ChatLine me{login_, "", 0x9146ff, {}, "", {}};
        while (ok && !quit_) {
            std::vector<std::string> out;
            {
                Lock lock(mutex_);
                out.swap(outgoing_);
            }
            for (const std::string& text : out) {
                if (!sendAll(c, "PRIVMSG #" + channel_ + " :" + text + "\r\n", quit_)) { ok = false; break; }
                ChatLine own = me;
                own.text = text;
                post(own);
            }
            char buf[2048];
            size_t n = 0;
            CURLcode rc = curl_easy_recv(c, buf, sizeof buf, &n);
            if (rc == CURLE_AGAIN) { nap(); continue; }
            if (rc != CURLE_OK || n == 0) { ok = false; break; }
            pending.append(buf, n);
            size_t end;
            while ((end = pending.find("\r\n")) != std::string::npos) {
                irc::Message m = irc::parse(pending.substr(0, end));
                pending.erase(0, end + 2);
                ChatLine line;
                if (m.command == "PING") sendAll(c, "PONG :tmi.twitch.tv\r\n", quit_);
                else if (m.command == "366") { attempt = 0; system(tr("Connecté au tchat de ", "Connected to the chat of ") + channel_); }
                else if (m.command == "RECONNECT") ok = false;
                else if (m.command == "ROOMSTATE" && !m.tag("room-id").empty()) {
                    Lock lock(mutex_);
                    room_ = m.tag("room-id");
                }
                else if (m.command == "USERSTATE" || m.command == "GLOBALUSERSTATE") {
                    if (!m.tag("display-name").empty()) me.name = m.tag("display-name");
                    std::string color = m.tag("color");
                    if (color.size() == 7) me.color = unsigned(strtoul(color.c_str() + 1, nullptr, 16));
                    if (!me.color) me.color = 0x9146ff;
                    me.badges = m.tag("badges");
                }
                else if (m.command == "NOTICE" && !token_.empty() && !m.params.empty() &&
                         (m.params.back().find("authentication failed") != std::string::npos ||
                          m.params.back().find("Improperly formatted auth") != std::string::npos)) {
                    // En attendant un nouveau jeton, le tchat reste lisible sans compte.
                    logf("tchat : jeton refuse");
                    token_.clear();
                    authFailed_ = true;
                    ok = false;
                }
                else if (irc::display(m, line)) post(line);
            }
            if (pending.size() > 16384) pending.clear();
        }
        curl_easy_cleanup(c);
        if (quit_) break;
        system(tr("Tchat déconnecté, nouvel essai...", "Chat disconnected, retrying..."));
        for (int i = 0; i < 30 && !quit_; i++) nap();
    }
}
