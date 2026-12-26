// Tchat Twitch (IRC sur TLS), dans son propre fil.
#pragma once
#include <atomic>
#include <string>
#include <vector>
#include "sync.hpp"

struct Emote {
    size_t begin, end;  // position en octets dans le texte
    std::string id;
};

struct ChatLine {
    std::string name, text;
    unsigned color = 0;  // 0xRRGGBB ; 0 : message du système
    std::vector<Emote> emotes;
    std::string badges;                   // étiquette « badges » : ensemble/version,...
    std::vector<std::string> badgeImages;  // adresses des images, une fois connues
};

namespace irc {
struct Message {
    std::string tags, prefix, command;
    std::vector<std::string> params;
    std::string tag(const std::string& key) const;
};
Message parse(const std::string& line);
// Ligne à afficher pour un message reçu ; false s'il n'y a rien à montrer.
bool display(const Message& m, ChatLine& out);
}

class Chat {
public:
    ~Chat() { stop(); }
    // login et token vides : lecture seule, anonyme.
    void start(const std::string& channel, const std::string& login, const std::string& token);
    void stop();
    bool send(const std::string& text);  // false en lecture seule
    bool canSend() const { return !token_.empty(); }
    void drain(std::vector<ChatLine>& out);
    // Twitch a refusé le jeton (expiré) : à signaler une fois, pour le renouveler.
    bool takeAuthFailure() { return authFailed_.exchange(false); }
    std::string roomId();  // identifiant Twitch de la chaîne, vide tant qu'il est inconnu
private:
    void run();
    void post(const ChatLine& line);
    void system(const std::string& text) { post({"", text, 0, {}}); }
    Worker worker_;
    Mutex mutex_;
    std::atomic<bool> quit_{false}, authFailed_{false};
    std::string channel_, login_, token_, room_;
    std::vector<ChatLine> incoming_;
    std::vector<std::string> outgoing_;
};
