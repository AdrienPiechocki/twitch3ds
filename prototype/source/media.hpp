// Chargement de l'extrait et ouverture des décodeurs (aussi testé sous émulateur).
#pragma once
#include <cstdio>
#include <cstring>
#include <vector>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

struct Clip {
    AVFormatContext* fmt = nullptr;
    int video = -1, audio = -1;
    std::vector<AVPacket*> packets;
    int videoPackets = 0;
    size_t bytes = 0;
    double seconds = 0;
    char error[128] = "";

    bool fail(const char* step, int code) {
        char text[80] = "";
        if (code < 0) av_strerror(code, text, sizeof text);
        snprintf(error, sizeof error, "%s %s", step, text);
        return false;
    }

    bool load(const char* url) {
        // Par défaut, le démultiplexeur TS réserve 200 Ko par image vidéo :
        // la mémoire de la console n'y suffit pas.
        AVDictionary* options = nullptr;
        av_dict_set_int(&options, "max_packet_size", 16 * 1024, 0);
        int r = avformat_open_input(&fmt, url, nullptr, &options);
        av_dict_free(&options);
        if (r < 0) return fail("ouverture :", r);
        r = avformat_find_stream_info(fmt, nullptr);
        if (r < 0) return fail("analyse :", r);
        video = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        audio = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
        if (video < 0) return fail("piste video :", video);
        if (audio < 0) return fail("piste son :", audio);
        // Tout en mémoire : la lecture de la carte SD ne fausse pas la mesure.
        AVPacket* read = av_packet_alloc();
        while ((r = av_read_frame(fmt, read)) >= 0) {
            // Copie à la taille exacte, sans retenir les tampons du démultiplexeur.
            AVPacket* copy = av_packet_alloc();
            if (!copy || av_new_packet(copy, read->size) < 0) {
                av_packet_free(&copy);
                av_packet_free(&read);
                return fail("memoire insuffisante", 0);
            }
            memcpy(copy->data, read->data, read->size);
            av_packet_copy_props(copy, read);
            copy->stream_index = read->stream_index;
            if (copy->stream_index == video) videoPackets++;
            bytes += copy->size;
            packets.push_back(copy);
            av_packet_unref(read);
        }
        av_packet_free(&read);
        if (r != AVERROR_EOF) return fail("lecture :", r);
        seconds = videoPackets / 30.0;
        return videoPackets > 0 || fail("aucune image", 0);
    }

    AVCodecContext* openDecoder(int stream, int threads, bool fast) const {
        AVCodecParameters* par = fmt->streams[stream]->codecpar;
        const AVCodec* codec = avcodec_find_decoder(par->codec_id);
        if (!codec) return nullptr;
        AVCodecContext* c = avcodec_alloc_context3(codec);
        avcodec_parameters_to_context(c, par);
        c->thread_count = threads;
        c->thread_type = FF_THREAD_FRAME;
        if (fast) {
            c->skip_loop_filter = AVDISCARD_ALL;  // pas de filtre de déblocage
            c->flags2 |= AV_CODEC_FLAG2_FAST;
        }
        if (avcodec_open2(c, codec, nullptr) < 0) avcodec_free_context(&c);
        return c;
    }

    void close() {
        for (AVPacket* p : packets) av_packet_free(&p);
        packets.clear();
        if (fmt) avformat_close_input(&fmt);
    }
};
