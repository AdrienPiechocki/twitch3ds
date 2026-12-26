#include "lang.hpp"
#include "player.hpp"
#include "http.hpp"
#include "log.hpp"
#include "twitch.hpp"
#include <chrono>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>

namespace {
const size_t kMaxFrames = 6;           // images décodées en attente
const double kMaxBuffered = 20.0;       // secondes de paquets en mémoire
const double kStartBuffered = 6.0;      // avant de lancer la lecture
const double kResumeBuffered = 10.0;    // après une coupure : repartir avec plus d'avance
const double kMaxAudio = 30.0;         // au-delà, la vidéo ne suit plus : on jette du son

void sleepMs(int ms) {
#ifdef __3DS__
    svcSleepThread(ms * 1000000LL);
#else
    struct timespec t{ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&t, nullptr);
#endif
}

struct Memory {
    const std::string* data;
    size_t at;
};
int64_t seekMemory(void* opaque, int64_t offset, int whence) {
    Memory* m = static_cast<Memory*>(opaque);
    int64_t size = int64_t(m->data->size());
    if (whence == AVSEEK_SIZE) return size;
    if (whence == SEEK_CUR) offset += int64_t(m->at);
    else if (whence == SEEK_END) offset += size;
    if (offset < 0 || offset > size) return AVERROR(EINVAL);
    m->at = size_t(offset);
    return offset;
}
int readMemory(void* opaque, uint8_t* buf, int size) {
    Memory* m = static_cast<Memory*>(opaque);
    size_t n = std::min(size_t(size), m->data->size() - m->at);
    if (!n) return AVERROR_EOF;
    memcpy(buf, m->data->data() + m->at, n);
    m->at += n;
    return int(n);
}

AVCodecContext* openCodec(AVCodecID id, int threads) {
    const AVCodec* codec = avcodec_find_decoder(id);
    AVCodecContext* c = codec ? avcodec_alloc_context3(codec) : nullptr;
    if (!c) return nullptr;
    c->thread_count = threads;
    c->thread_type = FF_THREAD_FRAME;
    if (id == AV_CODEC_ID_H264) {
        c->skip_loop_filter = AVDISCARD_ALL;  // indispensable à la cadence sur 2DS
        c->flags2 |= AV_CODEC_FLAG2_FAST;
    }
    if (avcodec_open2(c, codec, nullptr) < 0) avcodec_free_context(&c);
    return c;
}
}

void Player::start(const std::string& target, bool audioOnly, bool vod, double offset) {
    stop();
    target_ = target;
    vod_ = vod;
    offset_ = offset > 0 ? offset : 0;
    base_ = -1;
    basePts_ = 0;
    length_ = 0;
    audioOnly_ = audioOnly;
    initUrl_.clear();
    initData_.clear();
    quit_ = failed_ = ended_ = false;
    dropped_ = segments_ = decoded_ = decodeErrors_ = underruns_ = 0;
    skipped_ = busyMs_ = 0;
    sent_ = free_ = 0;
    lighten_ = false;
    logf("lecture %s %s%s depuis %.0f s", vod ? "vod" : "direct", target.c_str(), audioOnly ? " (son seul)" : "", offset);
    ready_ = false;
    lastAudioPts_ = 0;
    nextPts_[0] = nextPts_[1] = 0;
    setStatus(tr("Connexion...", "Connecting..."));
    {
        Lock lock(audioMutex_);
        audioContext_ = openCodec(AV_CODEC_ID_AAC, 1);
        audioFrame_ = av_frame_alloc();
    }
    running_ = true;
    if (!audioContext_ || !audioFrame_ || !net_.start([this] { network(); }, true) ||
        (!audioOnly_ && !video_.start([this] { videoDecode(); })))
        setStatus(tr("Mémoire insuffisante", "Out of memory"), true);
}

void Player::stop() {
    quit_ = true;
    net_.join();
    video_.join();
    flush();
    Lock lock(audioMutex_);
    avcodec_free_context(&audioContext_);
    av_frame_free(&audioFrame_);
    running_ = false;
}

void Player::flush() {
    Lock lock(mutex_);
    for (Packet& p : videoPackets_) av_packet_free(&p.packet);
    for (Packet& p : audioPackets_) av_packet_free(&p.packet);
    for (AVFrame*& f : frames_) av_frame_free(&f);
    videoPackets_.clear();
    audioPackets_.clear();
    frames_.clear();
}

void Player::setStatus(const std::string& s, bool fatal) {
    Lock lock(mutex_);
    // Une erreur définitive ne doit pas être effacée par la suite.
    if (failed_ && !fatal) return;
    if (status_ != s && !s.empty()) logf("etat : %s", s.c_str());
    status_ = s;
    if (fatal) failed_ = true;
}

std::string Player::status() {
    http::Client* client = downloading_;
    size_t received = client && !segments_ ? client->received() : 0;
    Lock lock(mutex_);
    if (received && !failed_) return status_ + " " + std::to_string(received / 1024) + " Ko";
    return status_;
}

std::string Player::details() {
    Lock lock(mutex_);
    char out[160];
    snprintf(out, sizeof out, "segments %d  image %.1f s  son %.1f s  decodees %d  erreurs %d  %d Ko/s", segments_.load(),
             seconds(videoPackets_), seconds(audioPackets_), decoded_.load(), decodeErrors_.load(), rate_.load());
    return out;
}

double Player::buffered() {
    Lock lock(mutex_);
    return seconds(audioOnly_ ? audioPackets_ : videoPackets_);
}

double Player::primaryBuffered() {
    Lock lock(mutex_);
    while (!audioOnly_ && seconds(audioPackets_) > kMaxAudio) {
        av_packet_free(&audioPackets_.front().packet);
        audioPackets_.pop_front();
    }
    return seconds(audioOnly_ ? audioPackets_ : videoPackets_);
}

// Un transfert figé est repris là où il s'est arrêté plutôt que recommencé.
http::Response Player::download(http::Client& client, const std::string& url) {
    // Avant le premier segment, l'écran montre la progression.
    if (!segments_) {
        setStatus(tr("Segment vidéo...", "Video segment..."));
        downloading_ = &client;
    }
    std::string data;
    http::Response r;
    for (int attempt = 0; attempt < 4 && !quit_; attempt++) {
        std::vector<std::string> headers;
        if (!data.empty()) headers.push_back("Range: bytes=" + std::to_string(data.size()) + "-");
        r = client.request(url, headers, "", &quit_, 5);
        logf("segment : http %ld, +%u Ko en %d ms (dns %d, tcp %d, tls %d) %s", r.status,
             unsigned(r.body.size() / 1024), r.totalMs, r.dnsMs, r.tcpMs, r.connectMs, r.error.c_str());
        if (r.totalMs > 0 && !r.body.empty()) rate_ = int(r.body.size() / 1.024 / r.totalMs);
        if (r.status == 206) data += r.body;
        else if (r.status == 200) data = r.body;  // reprise refusée : tout est renvoyé
        else if (r.status != 0) break;            // refus du serveur
        if (r.ok()) break;
    }
    downloading_ = nullptr;
    if (r.ok()) r.body = std::move(data);
    return r;
}

double Player::seconds(std::deque<Packet>& q) {
    if (q.size() < 2) return 0;
    double d = q.back().pts - q.front().pts;
    // Les horodatages sautent autour des publicités : on compte alors les paquets.
    if (d < 0 || d > 60) d = q.size() / (&q == &videoPackets_ ? 30.0 : 46.9);
    return d;
}

bool Player::ready() {
    Lock lock(mutex_);
    std::deque<Packet>& q = audioOnly_ ? audioPackets_ : videoPackets_;
    double buffered = seconds(q);
    double wanted = underruns_ ? kResumeBuffered : kStartBuffered;
    if (!ready_ && (buffered >= wanted || (ended_ && !q.empty()))) ready_ = true;
    else if (ready_ && q.empty() && (audioOnly_ || frames_.empty())) {
        ready_ = false;
        if (!ended_ && !quit_) {
            underruns_++;
            logf("file vide : mise en memoire (%d segments recus, %d Ko/s)", segments_.load(), rate_.load());
        }
    }
    return ready_;
}

void Player::network() {
    http::Client client;
    if (vod_) { vodNetwork(client); return; }
    std::string url, error;
    setStatus(tr("Adresse du stream...", "Stream address..."));
    if (!twitch::playlistUrl(client, target_, audioOnly_, url, error)) { setStatus(error, true); return; }
    setStatus(tr("Liste des segments...", "Segment list..."));
    long long next = -1;
    int failures = 0;
    time_t lastData = time(nullptr);
    std::vector<twitch::Segment> segments;
    while (!quit_) {
        http::Response list = client.request(url, {}, "", &quit_);
        if (quit_) break;
        bool ended = false;
        if (list.ok()) twitch::parseMedia(list.body, segments, ended);
        if (!list.ok() || segments.empty()) {
            if (list.status == 404) { setStatus(tr("Le stream est terminé", "The stream has ended"), true); ended_ = true; return; }
            if (++failures > 5) { setStatus(std::string(tr("Réseau : ", "Network: ")) + list.why(), true); return; }
            for (int i = 0; i < 20 && !quit_; i++) sleepMs(100);
            continue;
        }
        // Au départ, ou après un long retard : on reprend près du direct.
        if (next < 0 || next < segments.front().sequence || next > segments.back().sequence + 3)
            {
            double ahead = 0;
            size_t i = segments.size();
            while (i > 0 && ahead < 18) ahead += segments[--i].duration;
            next = segments[i].sequence;
        }
        for (const twitch::Segment& s : segments) {
            if (quit_ || s.sequence < next) continue;
            while (!quit_ && primaryBuffered() >= kMaxBuffered) sleepMs(100);
            if (quit_) break;
            http::Response seg = download(client, twitch::resolve(url, s.url));
            if (quit_) break;
            if (!seg.ok()) {
                if (++failures > 5) { setStatus(std::string(tr("Réseau : ", "Network: ")) + seg.why(), true); return; }
                break;
            }
            failures = 0;
            next = s.sequence + 1;
            lastData = time(nullptr);
            if (!s.init.empty() && !addHeader(client, twitch::resolve(url, s.init), seg.body)) break;
            if (!demux(seg.body, !s.init.empty(), quit_)) { setStatus(tr("Vidéo illisible", "Unreadable video"), true); return; }
            segments_++;
            setStatus("");
        }
        if (ended) { ended_ = true; return; }
        if (time(nullptr) - lastData > 40) { setStatus(tr("Le stream est terminé", "The stream has ended"), true); ended_ = true; return; }
        // Quand la réserve est basse, la liste est relue sans attendre.
        int pause = primaryBuffered() > 8 ? 15 : 3;
        for (int i = 0; i < pause && !quit_; i++) sleepMs(100);
    }
}

void Player::vodNetwork(http::Client& client) {
    std::string url, error;
    if (!twitch::vodPlaylistUrl(client, target_, audioOnly_, url, error)) { setStatus(error, true); return; }
    setStatus(tr("Liste des segments...", "Segment list..."));
    std::vector<twitch::Segment> segments;
    for (int attempt = 0; segments.empty() && !quit_; attempt++) {
        http::Response list = client.request(url, {}, "", &quit_);
        bool ended;
        if (list.ok()) twitch::parseMedia(list.body, segments, ended);
        if (segments.empty()) {
            if (attempt >= 3) { setStatus(std::string(tr("Réseau : ", "Network: ")) + list.why(), true); return; }
            sleepMs(1000);
        }
    }
    if (quit_) return;
    double total = 0;
    for (const twitch::Segment& s : segments) total += s.duration;
    // Segment contenant la position demandée.
    size_t i = 0;
    double start = 0;
    while (i + 1 < segments.size() && start + segments[i].duration <= offset_) start += segments[i++].duration;
    {
        Lock lock(mutex_);
        length_ = total;
    }
    int failures = 0;
    bool first = true;
    while (i < segments.size() && !quit_) {
        if (primaryBuffered() >= kMaxBuffered) { sleepMs(100); continue; }
        std::string address = twitch::resolve(url, segments[i].url);
        http::Response seg = download(client, address);
        // Passages coupés pour droits musicaux : la version muette porte un autre nom.
        size_t muted = address.rfind("-unmuted");
        if (seg.status == 403 && muted != std::string::npos)
            seg = download(client, address.replace(muted, 8, "-muted"));
        if (quit_) break;
        if (!seg.ok()) {
            if (++failures > 5) { setStatus(std::string(tr("Réseau : ", "Network: ")) + seg.why(), true); return; }
            sleepMs(1000);
            continue;
        }
        failures = 0;
        if (first) {
            Lock lock(mutex_);
            base_ = start;
        }
        bool mp4 = !segments[i].init.empty();
        if (mp4 && !addHeader(client, twitch::resolve(url, segments[i].init), seg.body)) {
            if (++failures > 5) { setStatus(tr("Vidéo illisible", "Unreadable video"), true); return; }
            sleepMs(1000);
            continue;
        }
        if (!demux(seg.body, mp4, quit_)) { setStatus(tr("Vidéo illisible", "Unreadable video"), true); return; }
        first = false;
        segments_++;
        setStatus("");
        i++;
    }
    if (!quit_) ended_ = true;
}

double Player::position(double clock) {
    Lock lock(mutex_);
    if (clock < 0 || base_ < 0) return offset_;
    double p = base_ + clock - basePts_;
    return p < 0 ? 0 : (length_ > 0 && p > length_ ? length_ : p);
}

double Player::length() {
    Lock lock(mutex_);
    return length_;
}

bool Player::addHeader(http::Client& client, const std::string& url, std::string& segment) {
    if (url != initUrl_) {
        http::Response r = client.request(url, {}, "", &quit_);
        if (!r.ok()) {
            logf("en-tete mp4 : %s", r.why().c_str());
            return false;
        }
        initUrl_ = url;
        initData_ = std::move(r.body);
    }
    segment.insert(0, initData_);
    return true;
}

bool Player::demux(const std::string& data, bool mp4, const std::atomic<bool>& quit) {
    Memory memory{&data, 0};
    const int kBuffer = 16 * 1024;
    unsigned char* buffer = static_cast<unsigned char*>(av_malloc(kBuffer));
    AVIOContext* io = buffer ? avio_alloc_context(buffer, kBuffer, 0, &memory, readMemory, nullptr, seekMemory) : nullptr;
    AVFormatContext* fmt = io ? avformat_alloc_context() : nullptr;
    bool ok = false;
    if (fmt) {
        fmt->pb = io;
        AVDictionary* options = nullptr;
        // Sans cette limite, chaque image MPEG-TS réserverait 200 Ko.
        if (!mp4) av_dict_set_int(&options, "max_packet_size", 16 * 1024, 0);
        ok = avformat_open_input(&fmt, nullptr, av_find_input_format(mp4 ? "mov" : "mpegts"), &options) >= 0;
        av_dict_free(&options);
    }
    AVPacket* read = ok ? av_packet_alloc() : nullptr;
    // En MP4, l'image est préfixée par des longueurs et le son configuré à part : on
    // convertit l'image au format du MPEG-TS et on joint la configuration au son.
    AVBSFContext* annexb = nullptr;
    bool configured = false;
    while (read && !quit && av_read_frame(fmt, read) >= 0) {
        AVStream* stream = fmt->streams[read->stream_index];
        AVMediaType type = stream->codecpar->codec_type;
        bool video = type == AVMEDIA_TYPE_VIDEO;
        if (mp4 && video && !audioOnly_) {
            if (!annexb) {
                const AVBitStreamFilter* filter = av_bsf_get_by_name("h264_mp4toannexb");
                if (!filter || av_bsf_alloc(filter, &annexb) < 0 ||
                    avcodec_parameters_copy(annexb->par_in, stream->codecpar) < 0 || av_bsf_init(annexb) < 0)
                    ok = false;
            }
            if (!ok || av_bsf_send_packet(annexb, read) < 0 || av_bsf_receive_packet(annexb, read) < 0) {
                av_packet_unref(read);
                continue;
            }
        }
        if ((video && !audioOnly_) || type == AVMEDIA_TYPE_AUDIO) {
            AVPacket* copy = av_packet_alloc();
            if (copy && av_new_packet(copy, read->size) == 0) {
                memcpy(copy->data, read->data, read->size);
                const AVCodecParameters* par = stream->codecpar;
                if (mp4 && !video && !configured && par->extradata_size > 0) {
                    uint8_t* side = av_packet_new_side_data(copy, AV_PKT_DATA_NEW_EXTRADATA, par->extradata_size);
                    if (side) memcpy(side, par->extradata, par->extradata_size);
                    configured = side != nullptr;
                }
                int64_t ts = read->pts != AV_NOPTS_VALUE ? read->pts : read->dts;
                double pts = ts == AV_NOPTS_VALUE ? NAN : ts * av_q2d(stream->time_base);
                Lock lock(mutex_);
                std::deque<Packet>& q = video ? videoPackets_ : audioPackets_;
                // Un paquet sur plusieurs n'a pas d'horodatage : on le déduit du précédent.
                if (std::isnan(pts)) pts = nextPts_[video];
                if (!video && base_ >= 0 && basePts_ == 0) basePts_ = pts;
                nextPts_[video] = pts + (video ? 1 / 30.0 : 1024.0 / kRate);
                copy->pts = int64_t(pts * 1000000);
                copy->flags = read->flags;
                q.push_back({copy, pts});
            } else {
                av_packet_free(&copy);
            }
        }
        av_packet_unref(read);
    }
    av_packet_free(&read);
    av_bsf_free(&annexb);
    {
        Lock lock(mutex_);
        logf("demux %s %d : en file %u images, %u son", mp4 ? "mp4" : "ts", ok, unsigned(videoPackets_.size()), unsigned(audioPackets_.size()));
    }
    if (fmt) avformat_close_input(&fmt);
    if (io) {
        av_freep(&io->buffer);
        avio_context_free(&io);
    } else {
        av_free(buffer);
    }
    return ok;
}

void Player::videoDecode() {
    AVCodecContext* c = openCodec(AV_CODEC_ID_H264, 2);
    AVFrame* frame = av_frame_alloc();
    logf("decodeur video %s, %d fils", c ? "ouvert" : "REFUSE", c ? c->thread_count : 0);
    if (!c || !frame) setStatus(tr("Décodeur vidéo indisponible", "Video decoder unavailable"), true);
    int sent = 0;
    long long busy = 0;
    while (c && frame && !quit_) {
        AVPacket* packet = nullptr;
        {
            Lock lock(mutex_);
            if (frames_.size() < kMaxFrames && !videoPackets_.empty()) {
                packet = videoPackets_.front().packet;
                videoPackets_.pop_front();
            }
        }
        if (!packet) { sleepMs(4); continue; }
        auto began = std::chrono::steady_clock::now();
        c->skip_frame = lighten_ ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
        sent_++;
        if (disposableFrame(packet->data, packet->size)) free_++;
        int result = avcodec_send_packet(c, packet);
        if (result < 0 && !decodeErrors_++) logf("decodage video : erreur %d", result);
        if (++sent == 150 && !decoded_) setStatus(tr("Décodeur vidéo : aucune image", "Video decoder: no picture"), true);
        if (result == 0) {
            while (avcodec_receive_frame(c, frame) == 0) {
                if (!decoded_++) logf("premiere image %dx%d", frame->width, frame->height);
                AVFrame* out = av_frame_alloc();
                if (!out) break;
                av_frame_move_ref(out, frame);
                Lock lock(mutex_);
                frames_.push_back(out);
            }
        }
        av_packet_free(&packet);
        busy += std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - began).count();
        busyMs_ = int(busy / 1000);
    }
    av_frame_free(&frame);
    avcodec_free_context(&c);
}

int Player::queuedFrames() {
    Lock lock(mutex_);
    return int(frames_.size());
}

int Player::decodeAudio(short* out, double& pts) {
    Lock codec(audioMutex_);
    if (!audioContext_) return 0;
    for (;;) {
        if (avcodec_receive_frame(audioContext_, audioFrame_) == 0) {
            const AVFrame* f = audioFrame_;
            if (f->format != AV_SAMPLE_FMT_FLTP) continue;
            int n = std::min(f->nb_samples, int(kMaxSamples));
            const float* left = reinterpret_cast<const float*>(f->data[0]);
            const float* right = reinterpret_cast<const float*>(f->ch_layout.nb_channels > 1 ? f->data[1] : f->data[0]);
            for (int i = 0; i < n; i++) {
                out[i * 2] = short(std::max(-1.0f, std::min(left[i], 1.0f)) * 32767);
                out[i * 2 + 1] = short(std::max(-1.0f, std::min(right[i], 1.0f)) * 32767);
            }
            pts = f->pts == AV_NOPTS_VALUE ? lastAudioPts_ : f->pts / 1000000.0;
            lastAudioPts_ = pts + double(n) / kRate;
            return n;
        }
        AVPacket* packet = nullptr;
        {
            Lock lock(mutex_);
            if (audioPackets_.empty()) return 0;
            packet = audioPackets_.front().packet;
            audioPackets_.pop_front();
        }
        avcodec_send_packet(audioContext_, packet);
        av_packet_free(&packet);
    }
}

AVFrame* Player::takeFrame(double clock) {
    Lock lock(mutex_);
    while (!frames_.empty()) {
        AVFrame* f = frames_.front();
        double pts = f->pts / 1000000.0;
        double late = clock - pts;
        // Un écart énorme signale un saut d'horodatage, pas une avance ou un retard.
        bool jump = late > 5 || late < -5;
        if (!jump && late < -0.01) return nullptr;
        frames_.pop_front();
        // Une image déjà décodée ne coûte presque rien à afficher : la jeter pour un petit
        // retard ne le rattrape pas et saccade l'image.
        if (!jump && late > 0.5 && !frames_.empty()) {
            av_frame_free(&f);
            dropped_++;
            continue;
        }
        return f;
    }
    return nullptr;
}

bool Player::catchUp(double clock) {
    Lock lock(mutex_);
    for (size_t i = 1; i < videoPackets_.size(); i++) {
        const Packet& p = videoPackets_[i];
        if (!(p.packet->flags & AV_PKT_FLAG_KEY) || p.pts < clock - 0.3 || p.pts > clock + 3) continue;
        skipped_ += int(i + frames_.size());
        for (size_t k = 0; k < i; k++) av_packet_free(&videoPackets_[k].packet);
        videoPackets_.erase(videoPackets_.begin(), videoPackets_.begin() + i);
        for (AVFrame*& f : frames_) av_frame_free(&f);
        frames_.clear();
        return true;
    }
    return false;
}
