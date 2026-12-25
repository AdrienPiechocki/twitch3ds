// Test sur PC contre le vrai Twitch : listes, lecture (segments, décodage) et tchat.
#include <cassert>
#include <cstdio>
#include <unistd.h>
#include "chat.hpp"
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
    assert(twitch::cleanLogin(" Foo_Bar/../9 ") == "foo_bar9");
    irc::Message m = irc::parse("@color=#FF0000;display-name=Zoé :zoe!zoe@zoe.tmi.twitch.tv PRIVMSG #x :salut : ça va");
    ChatLine l;
    assert(irc::display(m, l) && l.name == "Zoé" && l.text == "salut : ça va" && l.color == 0xff0000);
    assert(irc::parse("PING :tmi.twitch.tv").command == "PING");
    assert(!irc::display(irc::parse(""), l));
    printf("hors ligne : OK\n");
}

int main(int argc, char** argv) {
    offline();
    if (argc < 2) return 0;
    http::init(argv[1]);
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
        double clock = -1, first = -1;
        short pcm[Player::kMaxSamples * 2];
        for (int i = 0; i < 2500 && !p.failed(); i++) {  // ~15 s, au rythme du son
            if (p.ready()) {
                double pts;
                if (p.decodeAudio(pcm, pts)) { blocks++; clock = pts; if (first < 0) first = pts; }
                while (clock >= 0) {
                    AVFrame* f = p.takeFrame(clock);
                    if (!f) break;
                    if (!frames++) printf("image %dx%d format %d\n", f->width, f->height, f->format);
                    av_frame_free(&f);
                }
                usleep(21000);
            } else usleep(10000);
            if (clock - first > 12) break;
        }
        printf("%s : %d images, %d blocs son, %.1f s joues, %d sautees, etat '%s'\n", mode ? "son seul" : "video",
               frames, blocks, clock - first, p.droppedFrames(), p.status().c_str());
    }
    std::vector<ChatLine> lines;
    chat.drain(lines);
    printf("tchat : %zu lignes", lines.size());
    if (!lines.empty()) printf(", 1re : %s%s", lines[0].name.c_str(), lines[0].text.c_str());
    printf("\n");
    chat.stop();
    http::shutdown();
}
