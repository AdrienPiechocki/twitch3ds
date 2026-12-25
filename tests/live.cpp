// Test sur PC contre le vrai Twitch : listes, lecture (segments, décodage) et tchat.
#include <cassert>
#include <cstdio>
#include <unistd.h>
#include "chat.hpp"
#include "emotes.hpp"
#include "log.hpp"
#include "http.hpp"
#include "player.hpp"
#include "twitch.hpp"

static void offline() {
    std::vector<twitch::Segment> s;
    bool ended;
    twitch::parseMedia("#EXTM3U\r\n#EXT-X-MEDIA-SEQUENCE:7\r\n#EXTINF:4.1,live\r\nhttps://a/1.ts\r\n#EXTINF:2,\nhttps://a/2.ts\n#EXT-X-ENDLIST\n", s, ended);
    assert(s.size() == 2 && s[0].sequence == 7 && s[1].sequence == 8 && s[0].url == "https://a/1.ts" && ended);
    std::string master = "#EXT-X-STREAM-INF:BANDWIDTH=900000,VIDEO=\"360p30\"\nhi\n#EXT-X-STREAM-INF:BANDWIDTH=230000,VIDEO=\"160p30\"\nlo\n#EXT-X-STREAM-INF:BANDWIDTH=160000,VIDEO=\"audio_only\"\nson\n";
    assert(twitch::pickVariant(master, false) == "lo" && twitch::pickVariant(master, true) == "son");
    assert(twitch::pickVariant("#EXT-X-STREAM-INF:BANDWIDTH=9,VIDEO=\"chunked\"\nx\n", false).empty());
    assert(twitch::resolve("https://a.net/x/index.m3u8?q=/y", "3.ts") == "https://a.net/x/3.ts");
    assert(twitch::resolve("https://a.net/x/i.m3u8", "/z/3.ts") == "https://a.net/z/3.ts");
    assert(twitch::resolve("https://a.net/x", "https://b/3.ts") == "https://b/3.ts");
    assert(twitch::duration(3723) == "1:02:03" && twitch::duration(65) == "1:05");
    assert(twitch::cleanLogin(" Foo_Bar/../9 ") == "foo_bar9");
    irc::Message m = irc::parse("@color=#FF0000;display-name=Zoé :zoe!zoe@zoe.tmi.twitch.tv PRIVMSG #x :salut : ça va");
    ChatLine l;
    assert(irc::display(m, l) && l.name == "Zoé" && l.text == "salut : ça va" && l.color == 0xff0000);
    m = irc::parse("@emotes=25:2-6,8-12/bad!:0-1 :a!a@a PRIVMSG #x :é Kappa Kappa");
    assert(irc::display(m, l) && l.emotes.size() == 2 && l.emotes[0].id == "25");
    assert(l.text.substr(l.emotes[0].begin, l.emotes[0].end - l.emotes[0].begin) == "Kappa" && l.emotes[1].begin == 9);
    m = irc::parse("@emotes=25:40-44 :a!a@a PRIVMSG #x :court");
    assert(irc::display(m, l) && l.emotes.empty());
    assert(irc::parse("PING :tmi.twitch.tv").command == "PING");
    assert(!irc::display(irc::parse(""), l));
    std::vector<twitch::Channel> live{{"b", "B", "", "", 5}}, off;
    std::string cursor;
    assert(twitch::parseFollows("{\"data\":[{\"broadcaster_login\":\"a\",\"broadcaster_name\":\"A\"},"
                                "{\"broadcaster_login\":\"b\",\"broadcaster_name\":\"B\"}],"
                                "\"pagination\":{\"cursor\":\"x\"}}", live, off, cursor));
    assert(off.size() == 1 && off[0].login == "a" && off[0].viewers == -1 && cursor == "x");
    assert(!twitch::parseFollows("{\"data\":[],\"pagination\":{}}", live, off, cursor));
    printf("hors ligne : OK\n");
}

int main(int argc, char** argv) {
    offline();
    if (argc < 2) return 0;
    http::init(argv[1]);
    logOpen("live.log");
    {
        EmoteLoader loader;
        loader.start();
        for (const char* id : {"25", "354", "emotesv2_dcd06b30a5c24f6eb871e8f5edbd44f7"}) loader.request(id);
        EmoteImage image;
        for (int i = 0, got = 0; i < 400 && got < 3; i++) {
            if (loader.next(image)) { got++; printf("emoticone %s : %dx%d\n", image.id.c_str(), image.width, image.height); }
            usleep(50000);
        }
    }
    http::Client h;
    std::vector<twitch::Channel> top;
    std::string error;
    if (!twitch::topStreams(h, top, error)) { printf("top : %s\n", error.c_str()); return 1; }
    printf("top : %zu chaines, 1re : %s (%d)\n", top.size(), top[0].login.c_str(), top[0].viewers);
    twitch::Channel c;
    if (!twitch::lookup(h, top[0].login, c, error)) { printf("lookup : %s\n", error.c_str()); return 1; }
    printf("lookup : %s en direct=%d\n", c.name.c_str(), c.viewers >= 0);
    if (twitch::lookup(h, "zz_personne_9q8w7e6r5t", c, error)) printf("lookup inconnu : trouve ?\n");
    else printf("lookup inconnu : %s\n", error.c_str());
    twitch::Session s;
    s.clientId = "identifiant_faux";
    twitch::DeviceCode code;
    if (!twitch::deviceStart(h, s, code, error)) printf("connexion avec faux identifiant : %s\n", error.c_str());

    Chat chat;
    chat.start(c.login.empty() ? top[0].login : top[0].login, "", "");
    for (int mode = 0; mode < 2; mode++) {
        Player p;
        p.start(top[0].login, mode == 1);
        int frames = 0, blocks = 0;
        double clock = -1, first = -1, played = 0;
        int jumps = 0;
        short pcm[Player::kMaxSamples * 2];
        for (int i = 0; i < 2500 && !p.failed(); i++) {  // ~15 s, au rythme du son
            if (p.ready()) {
                double pts;
                int n = p.decodeAudio(pcm, pts);
                if (n) {
                    if (blocks++ && (pts - clock < 0 || pts - clock > 0.1)) jumps++;
                    clock = pts;
                    if (first < 0) first = pts;
                    played += n / 48000.0;
                }
                while (clock >= 0) {
                    AVFrame* f = p.takeFrame(clock);
                    if (!f) break;
                    if (!frames++) printf("image %dx%d format %d\n", f->width, f->height, f->format);
                    av_frame_free(&f);
                }
                usleep(21000);
            } else usleep(10000);
            if (played > 12) break;
        }
        printf("%s : %d images, %d blocs son, %.1f s joues, %d sautees, %d sauts d'horloge, etat '%s'\n", mode ? "son seul" : "video",
               frames, blocks, played, p.droppedFrames(), jumps, p.status().c_str());
    }
    // VOD : liste, lecture depuis le milieu, position.
    std::vector<twitch::Vod> vods;
    if (!twitch::vods(h, "rtainjapan", vods, error)) printf("vods : %s\n", error.c_str());
    printf("vods : %zu", vods.size());
    if (!vods.empty()) {
        const twitch::Vod& v = vods.back();
        printf(", derniere : %s %s %s\n", v.id.c_str(), v.date.c_str(), twitch::duration(v.seconds).c_str());
        for (double offset : {0.0, v.seconds / 2.0}) {
            Player p;
            p.start(v.id, false, true, offset);
            short pcm[Player::kMaxSamples * 2];
            double clock = -1, played = 0;
            int frames = 0;
            for (int i = 0; i < 2500 && !p.failed() && played < 14; i++) {
                if (!p.ready()) { usleep(10000); continue; }
                double pts;
                int n = p.decodeAudio(pcm, pts);
                if (n) { clock = pts; played += n / 48000.0; }
                while (AVFrame* f = clock >= 0 ? p.takeFrame(clock) : nullptr) { frames++; av_frame_free(&f); }
                usleep(21000);
            }
            printf("vod depuis %.0f s : %d images, %.1f s, position %.1f / %.0f, etat '%s'\n", offset, frames, played,
                   p.position(clock), p.length(), p.status().c_str());
        }
    } else printf("\n");

    std::vector<ChatLine> lines;
    chat.drain(lines);
    printf("tchat : %zu lignes", lines.size());
    if (!lines.empty()) printf(", 1re : %s%s", lines[0].name.c_str(), lines[0].text.c_str());
    printf("\n");
    chat.stop();
    http::shutdown();
}
