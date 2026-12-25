// Exécute le chargement et le décodage du prototype sous qemu-arm, mémoire limitée.
#include <cstring>
#include "../source/media.hpp"
extern "C" long emu_peak;

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    av_log_set_level(AV_LOG_ERROR);
    Clip clip;
    if (!clip.load("file:romfs/clip160.ts")) { printf("ECHEC %s\n", clip.error); return 1; }
    printf("charge : %d images, %u paquets, %u Ko\n", clip.videoPackets, unsigned(clip.packets.size()), unsigned(clip.bytes / 1024));
    int status = 0;
    for (int fast = 0; fast < 2; fast++) {
        AVCodecContext* video = clip.openDecoder(clip.video, 1, fast);
        AVCodecContext* audio = clip.openDecoder(clip.audio, 1, false);
        AVFrame* frame = av_frame_alloc();
        if (!video || !audio || !frame) { printf("ECHEC ouverture des decodeurs\n"); return 1; }
        int images = 0, sounds = 0, errors = 0;
        unsigned sum = 0;
        auto drain = [&](AVCodecContext* c) {
            while (avcodec_receive_frame(c, frame) == 0) {
                if (c == audio) { sounds++; continue; }
                for (int y = 0; y < frame->height; y++)
                    for (int x = 0; x < frame->width; x++) sum = sum * 31 + frame->data[0][y * frame->linesize[0] + x];
                images++;
            }
        };
        for (AVPacket* p : clip.packets) {
            AVCodecContext* c = p->stream_index == clip.video ? video : audio;
            if (avcodec_send_packet(c, p) < 0) errors++;
            drain(c);
        }
        avcodec_send_packet(video, nullptr);
        drain(video);
        printf("%s : %d images, %d blocs son, %d erreurs, somme %08x\n", fast ? "allege " : "complet", images, sounds, errors, sum);
        if (images != clip.videoPackets || errors) status = 1;
        av_frame_free(&frame);
        avcodec_free_context(&video);
        avcodec_free_context(&audio);
    }
    printf("pic memoire : %ld Ko\n", emu_peak / 1024);
    clip.close();
    return status;
}
