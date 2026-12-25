// Lecture d'un stream : téléchargement des segments, démultiplexage, décodage.
// L'affichage et la sortie son sont à la charge de l'appelant.
#pragma once
#include <atomic>
#include <deque>
#include <string>
#include "sync.hpp"
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

class Player {
public:
    static const int kRate = 48000, kMaxSamples = 2048;
    ~Player() { stop(); }
    void start(const std::string& login, bool audioOnly);
    void stop();
    bool running() const { return running_; }
    bool audioOnly() const { return audioOnly_; }

    // Assez de données pour jouer (avec hystérésis).
    bool ready();
    std::string status();   // vide quand tout va bien
    bool failed() const { return failed_; }

    // Son : décode le paquet suivant en stéréo 16 bits. 0 s'il n'y a rien.
    int decodeAudio(short* out, double& pts);
    // Image suivante (à libérer avec av_frame_free) si son heure est venue.
    AVFrame* takeFrame(double clock);
    int droppedFrames() const { return dropped_; }

private:
    struct Packet {
        AVPacket* packet;
        double pts;
    };
    void network();
    void videoDecode();
    bool demux(const std::string& data, const std::atomic<bool>& quit);
    void setStatus(const std::string& s, bool fatal = false);
    double seconds(std::deque<Packet>& q);
    void flush();
    void wait();

    Worker net_, video_;
    Mutex mutex_, audioMutex_;
    std::atomic<bool> quit_{false}, failed_{false}, running_{false}, ended_{false};
    std::atomic<int> dropped_{0};
    std::deque<Packet> videoPackets_, audioPackets_;
    std::deque<AVFrame*> frames_;
    std::string login_, status_;
    bool audioOnly_ = false, ready_ = false;
    AVCodecContext* audioContext_ = nullptr;
    AVFrame* audioFrame_ = nullptr;
    double lastAudioPts_ = 0;
};
