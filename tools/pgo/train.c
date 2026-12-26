// Décode des extraits (sous qemu, appels système par « semihosting ») : sert à produire
// le profil de compilation et à vérifier que les images ne changent pas.
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <stdio.h>
#include <stdlib.h>
extern void initialise_monitor_handles(void);
#ifdef TRAIN
extern void __gcov_dump(void);
#endif
static void quit(void) {  // « semihosting » : fin du programme (SYS_EXIT)
    register int r0 __asm__("r0") = 0x18, r1 __asm__("r1") = 0x20026;
    __asm__ volatile("svc 0x123456" : : "r"(r0), "r"(r1) : "memory");
}
int main(int ignored, char** unused) {
    initialise_monitor_handles();
    static const char* names[] = {"clips/a.ts", "clips/b.ts", "clips/c.ts"};
    const char* dir = "";
    const char** argv = names - 1; int argc = 4;
    for (int k = 1; k < argc; k++) {
        AVFormatContext* f = 0;
        if (avformat_open_input(&f, argv[k], 0, 0) < 0) { printf("illisible %s\n", argv[k]); return 1; }
        int v = -1;
        AVPacket* p = av_packet_alloc(); AVFrame* fr = av_frame_alloc();
        AVCodecContext* c = avcodec_alloc_context3(avcodec_find_decoder(AV_CODEC_ID_H264));
        c->thread_count = 1; c->skip_loop_filter = AVDISCARD_ALL; c->flags2 |= AV_CODEC_FLAG2_FAST;
        avcodec_open2(c, 0, 0);
        unsigned sum = 2166136261u; int n = 0;
        while (av_read_frame(f, p) >= 0) {
            if (f->streams[p->stream_index]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
                avcodec_send_packet(c, p);
                while (!avcodec_receive_frame(c, fr)) {
                    n++;
                    for (int pl = 0; pl < 3; pl++)
                        for (int y = 0; y < (pl ? fr->height / 2 : fr->height); y++)
                            for (int x = 0; x < (pl ? fr->width / 2 : fr->width); x++)
                                sum = (sum ^ fr->data[pl][y * fr->linesize[pl] + x]) * 16777619u;
                }
            }
            av_packet_unref(p);
        }
        printf("%s : %d images, somme %08x\n", argv[k], n, sum);
    }
    fflush(stdout);
#ifdef TRAIN
    __gcov_dump();
#endif
    quit();
    return 0;
}
