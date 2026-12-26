// Lecture d'un stream : téléchargement des segments, démultiplexage, décodage.
// L'affichage et la sortie son sont à la charge de l'appelant.
#pragma once
#include <atomic>
#include <deque>
#include <string>
#include "http.hpp"
#include "sync.hpp"
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavcodec/bsf.h>
#include <libavformat/avformat.h>
}

// Image H.264 (format Annex B) dont aucune autre ne dépend : la sauter ne corrompt rien.
inline bool disposableFrame(const uint8_t* d, size_t size) {
    for (size_t i = 0; i + 3 < size; i++) {
        if (d[i] || d[i + 1] || d[i + 2] != 1) continue;
        int type = d[i + 3] & 0x1f;
        if (type >= 1 && type <= 5) return (d[i + 3] & 0x60) == 0;  // première tranche d'image
        i += 2;
    }
    return false;
}

class Player {
public:
    static const int kRate = 48000, kMaxSamples = 2048;
    ~Player() { stop(); }
    // target : nom de chaîne (direct) ou identifiant de vidéo (vod), lue à partir de offset secondes.
    void start(const std::string& target, bool audioOnly, bool vod = false, double offset = 0);
    void stop();
    bool running() const { return running_; }
    bool audioOnly() const { return audioOnly_; }
    bool vod() const { return vod_; }
    bool ended() const { return ended_; }
    // VOD : position correspondant à l'horloge du son, et durée totale (0 si inconnue).
    double position(double clock);
    double length();

    // Assez de données pour jouer (avec hystérésis).
    bool ready();
    double buffered();      // secondes d'avance
    std::string status();   // vide quand tout va bien
    std::string details();  // état des files, pour le diagnostic
    bool failed() const { return failed_; }

    // Son : décode le paquet suivant en stéréo 16 bits. 0 s'il n'y a rien.
    int decodeAudio(short* out, double& pts);
    // Image suivante (à libérer avec av_frame_free) si son heure est venue.
    AVFrame* takeFrame(double clock);
    // Image trop en retard : saute à l'image clé la plus proche de l'horloge.
    bool catchUp(double clock);
    int droppedFrames() const { return dropped_; }
    // Mesures depuis le lancement, pour le journal : où se perdent les images.
    int decodedFrames() const { return decoded_; }
    int skippedPackets() const { return skipped_; }  // images sautées par catchUp
    int decodeBusyMs() const { return busyMs_; }     // temps passé dans le décodeur vidéo
    int queuedFrames();
    int sentFrames() const { return sent_; }        // images confiées au décodeur
    int disposableFrames() const { return free_; }  // dont : sautables sans dégât
    // Retard de l'image affichée sur le son : au-delà d'un seuil, le décodeur saute les
    // images dont aucune autre ne dépend, ce qui répartit les pertes au lieu de figer.
    void setLag(double lag) {
        if (lag > 0.25) lighten_ = true;
        else if (lag < 0.1) lighten_ = false;
    }

private:
    struct Packet {
        AVPacket* packet;
        double pts;
    };
    void network();
    void vodNetwork(http::Client& client);    void videoDecode();
    bool demux(const std::string& data, bool mp4, const std::atomic<bool>& quit);
    // Ajoute devant un segment MP4 son en-tête ; false s'il n'a pas pu être téléchargé.
    bool addHeader(http::Client& client, const std::string& url, std::string& segment);
    http::Response download(http::Client& client, const std::string& url);
    double primaryBuffered();
    void setStatus(const std::string& s, bool fatal = false);
    double seconds(std::deque<Packet>& q);
    void flush();
    void wait();

    Worker net_, video_;
    Mutex mutex_, audioMutex_;
    std::atomic<bool> quit_{false}, failed_{false}, running_{false}, ended_{false};
    std::atomic<int> skipped_{0}, busyMs_{0}, sent_{0}, free_{0};
    std::atomic<bool> lighten_{false};
    std::atomic<int> dropped_{0}, segments_{0}, decoded_{0}, decodeErrors_{0}, rate_{0}, underruns_{0};
    std::atomic<http::Client*> downloading_{nullptr};
    std::deque<Packet> videoPackets_, audioPackets_;
    std::deque<AVFrame*> frames_;
    std::string target_, status_, initUrl_, initData_;
    bool audioOnly_ = false, ready_ = false, vod_ = false;
    double offset_ = 0, length_ = 0;
    double base_ = -1, basePts_ = 0;  // VOD : position et horodatage du premier paquet
    AVCodecContext* audioContext_ = nullptr;
    AVFrame* audioFrame_ = nullptr;
    double lastAudioPts_ = 0;
    double nextPts_[2] = {0, 0};  // horodatage attendu : son, image
};
