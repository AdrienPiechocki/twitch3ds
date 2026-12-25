// Prototype : une ancienne 3DS/2DS peut-elle lire le 160p de Twitch ?
// Décode un extrait embarqué (H.264 + AAC en MPEG-TS) et mesure la cadence.
#include <3ds.h>
#include <citro2d.h>
#include <citro3d.h>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>
#include <malloc.h>

#include "media.hpp"

extern "C" {
u32 __stacksize__ = 256 * 1024;
}

// --- Placement des fils de FFmpeg -----------------------------------------
// libctru crée les threads POSIX sur le cœur 0 en priorité minimale, avec
// 32 Ko de pile. On intercepte leur création (option --wrap de l'éditeur de liens).
static bool gUseCore1 = false;
static int gThreadsMade = 0;
static int gCore1Threads = 0;

extern "C" int __wrap___syscall_thread_create(void** thread, void* (*func)(void*), void* arg,
                                              void* stackAddr, size_t stackSize) {
    if (stackAddr) return 22;
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    int core = gUseCore1 && (gThreadsMade++ & 1) ? 1 : 0;
    ThreadFunc entry = reinterpret_cast<ThreadFunc>(func);
    Thread t = threadCreate(entry, arg, 128 * 1024, prio + 1, core, false);
    if (t && core == 1) gCore1Threads++;
    if (!t && core == 1) t = threadCreate(entry, arg, 128 * 1024, prio + 1, 0, false);
    if (!t) return 12;
    *thread = t;
    return 0;
}

namespace {
const int kTexW = 512, kTexH = 256;

Clip gClip;

struct Screen {
    C3D_RenderTarget* top;
    C3D_Tex tex[2];
    Tex3DS_SubTexture sub;
    int shown = 0;  // texture contenant la dernière image convertie
    Handle done = 0;
    int width = 0, height = 0;
} gScreen;

double now() { return svcGetSystemTick() / double(SYSCLOCK_ARM11); }  // secondes

void say(FILE* log, const char* format, ...) {
    char line[200];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof line, format, args);
    va_end(args);
    printf("%s\n", line);
    if (log) { fprintf(log, "%s\n", line); fflush(log); }
    gfxFlushBuffers();
}

// Conversion YUV -> RGB565 par le circuit Y2R, directement en texture.
bool convert(const AVFrame* f) {
    int w = (f->width + 7) & ~7, h = f->height;
    if (w > kTexW || h > kTexH || f->linesize[0] < w || f->format != AV_PIX_FMT_YUV420P) return false;
    C3D_Tex& tex = gScreen.tex[gScreen.shown ^ 1];
    GSPGPU_FlushDataCache(f->data[0], f->linesize[0] * h);
    GSPGPU_FlushDataCache(f->data[1], f->linesize[1] * h / 2);
    GSPGPU_FlushDataCache(f->data[2], f->linesize[2] * h / 2);
    Y2RU_SetInputFormat(INPUT_YUV420_INDIV_8);
    Y2RU_SetOutputFormat(OUTPUT_RGB_16_565);
    Y2RU_SetRotation(ROTATION_NONE);
    Y2RU_SetBlockAlignment(BLOCK_8_BY_8);
    Y2RU_SetInputLineWidth(w);
    Y2RU_SetInputLines(h);
    Y2RU_SetStandardCoefficient(COEFFICIENT_ITU_R_BT_601_SCALING);
    Y2RU_SetSendingY(f->data[0], w * h, w, f->linesize[0] - w);
    Y2RU_SetSendingU(f->data[1], w * h / 4, w / 2, f->linesize[1] - w / 2);
    Y2RU_SetSendingV(f->data[2], w * h / 4, w / 2, f->linesize[2] - w / 2);
    Y2RU_SetReceiving(tex.data, w * h * 2, w * 8 * 2, (kTexW - w) * 8 * 2);
    Y2RU_StartConversion();
    svcWaitSynchronization(gScreen.done, 100000000LL);
    gScreen.width = f->width;
    gScreen.height = f->height;
    gScreen.shown ^= 1;
    return true;
}

void present(u32 flags) {
    if (!C3D_FrameBegin(flags)) return;  // GPU occupé : on n'attend pas
    C2D_TargetClear(gScreen.top, C2D_Color32(0, 0, 0, 255));
    C2D_SceneBegin(gScreen.top);
    float w = gScreen.width, h = gScreen.height;
    if (w > 0) {
        gScreen.sub = {u16(w), u16(h), 0.0f, 1.0f, w / kTexW, 1.0f - h / kTexH};
        C2D_Image image{&gScreen.tex[gScreen.shown], &gScreen.sub};
        float scale = std::min(400 / w, 240 / h);
        C2D_DrawImageAt(image, (400 - w * scale) / 2, (240 - h * scale) / 2, 0.5f, nullptr, scale, scale);
    }
    C3D_FrameEnd(0);
}

bool startPressed() {
    hidScanInput();
    return hidKeysDown() & KEY_START;
}

// --- Vitesse maximale -------------------------------------------------------
struct Measure { double fps = 0; int frames = 0, core1 = 0; bool ok = false; };

Measure speed(int threads, bool fast) {
    Measure r;
    gUseCore1 = threads > 1;
    gThreadsMade = gCore1Threads = 0;
    AVCodecContext* video = gClip.openDecoder(gClip.video, threads, fast);
    AVCodecContext* audio = gClip.openDecoder(gClip.audio, 1, false);
    AVFrame* frame = av_frame_alloc();
    if (!video || !audio) { avcodec_free_context(&video); avcodec_free_context(&audio); av_frame_free(&frame); return r; }
    bool abort = false;
    double start = now();
    auto drain = [&](AVCodecContext* c, bool isVideo) {
        while (avcodec_receive_frame(c, frame) == 0) {
            if (isVideo && convert(frame)) {
                r.frames++;
                present(C3D_FRAME_NONBLOCK);
                if (r.frames % 30 == 0 && startPressed()) abort = true;
            }
        }
    };
    for (AVPacket* p : gClip.packets) {
        bool isVideo = p->stream_index == gClip.video;
        if (!isVideo && p->stream_index != gClip.audio) continue;
        AVCodecContext* c = isVideo ? video : audio;
        if (avcodec_send_packet(c, p) == 0) drain(c, isVideo);
        if (abort || !aptMainLoop()) break;
    }
    avcodec_send_packet(video, nullptr);
    drain(video, true);
    double elapsed = now() - start;
    r.core1 = gCore1Threads;
    r.fps = elapsed > 0 ? r.frames / elapsed : 0;
    r.ok = !abort && r.frames > 0;
    avcodec_free_context(&video);
    avcodec_free_context(&audio);
    av_frame_free(&frame);
    return r;
}

// --- Lecture en temps réel avec le son -------------------------------------
const int kBuffers = 12, kSamples = 1024;
struct Audio {
    ndspWaveBuf wave[kBuffers];
    s16* data = nullptr;
    bool ready = false;
    volatile bool stop = false;
} gAudio;

void audioThread(void*) {
    AVCodecContext* c = gClip.openDecoder(gClip.audio, 1, false);
    AVFrame* f = av_frame_alloc();
    int next = 0;
    for (AVPacket* p : gClip.packets) {
        if (gAudio.stop || !c) break;
        if (p->stream_index != gClip.audio || avcodec_send_packet(c, p) < 0) continue;
        while (avcodec_receive_frame(c, f) == 0) {
            ndspWaveBuf& w = gAudio.wave[next];
            while (!gAudio.stop && (w.status == NDSP_WBUF_QUEUED || w.status == NDSP_WBUF_PLAYING))
                svcSleepThread(4000000);
            if (gAudio.stop || f->format != AV_SAMPLE_FMT_FLTP) break;
            int n = std::min(f->nb_samples, kSamples);
            const float* left = reinterpret_cast<const float*>(f->data[0]);
            const float* right = reinterpret_cast<const float*>(f->ch_layout.nb_channels > 1 ? f->data[1] : f->data[0]);
            for (int i = 0; i < n; i++) {
                w.data_pcm16[i * 2] = s16(std::max(-1.0f, std::min(left[i], 1.0f)) * 32767);
                w.data_pcm16[i * 2 + 1] = s16(std::max(-1.0f, std::min(right[i], 1.0f)) * 32767);
            }
            w.nsamples = n;
            DSP_FlushDataCache(w.data_pcm16, n * 4);
            ndspChnWaveBufAdd(0, &w);
            next = (next + 1) % kBuffers;
        }
    }
    av_frame_free(&f);
    avcodec_free_context(&c);
}

void play(FILE* log) {
    say(log, "");
    say(log, "Lecture en temps reel (15 s)...");
    gUseCore1 = true;
    gThreadsMade = gCore1Threads = 0;
    AVCodecContext* video = gClip.openDecoder(gClip.video, 2, true);
    AVFrame* frame = av_frame_alloc();
    if (!video) { say(log, "Decodeur indisponible"); av_frame_free(&frame); return; }
    Thread sound = nullptr;
    if (gAudio.ready) {
        gAudio.stop = false;
        ndspChnReset(0);
        ndspChnSetRate(0, 48000);
        ndspChnSetFormat(0, NDSP_FORMAT_STEREO_PCM16);
        for (int i = 0; i < kBuffers; i++) {
            gAudio.wave[i] = ndspWaveBuf();
            gAudio.wave[i].data_pcm16 = gAudio.data + i * kSamples * 2;
        }
        s32 prio = 0x30;
        svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
        sound = threadCreate(audioThread, nullptr, 64 * 1024, prio - 1, 0, false);
    }
    int count = 0, shown = 0;
    bool abort = false;
    double start = now(), worst = 0;
    auto drain = [&]() {
        while (!abort && avcodec_receive_frame(video, frame) == 0) {
            double due = start + count++ / 30.0, late = now() - due;
            if (late > worst) worst = late;
            if (late < 0) svcSleepThread(s64(-late * 1e9));
            // En retard : l'image est décodée mais pas affichée.
            if ((late < 0.07 || count % 10 == 0) && convert(frame)) { present(C3D_FRAME_NONBLOCK); shown++; }
            if (startPressed()) abort = true;
        }
    };
    for (AVPacket* p : gClip.packets) {
        if (abort || !aptMainLoop()) break;
        if (p->stream_index == gClip.video && avcodec_send_packet(video, p) == 0) drain();
    }
    avcodec_send_packet(video, nullptr);
    drain();
    double elapsed = now() - start;
    if (sound) {
        gAudio.stop = true;
        threadJoin(sound, U64_MAX);
        threadFree(sound);
        ndspChnWaveBufClear(0);
    }
    say(log, "Affichees : %d / %d images", shown, count);
    say(log, "Duree : %.1f s (ideal %.1f)", elapsed, gClip.seconds);
    say(log, "Retard maximal : %.2f s", worst);
    avcodec_free_context(&video);
    av_frame_free(&frame);
}

void benchmark() {
    FILE* log = fopen("sdmc:/3ds/twitch_bench.txt", "w");
    consoleClear();
    say(log, "Mesure en cours (1 a 2 min)");
    say(log, "START : interrompre");
    say(log, "");
    struct Config { const char* name; int threads; bool fast; };
    const Config configs[] = {{"Complet, 1 coeur", 1, false},
                              {"Allege, 1 coeur ", 1, true},
                              {"Allege, 2 coeurs", 2, true},
                              {"Complet,2 coeurs", 2, false}};
    double best = 0;
    for (const Config& c : configs) {
        say(log, "%s...", c.name);
        Measure r = speed(c.threads, c.fast);
        if (!r.ok) { say(log, "%s : echec/arret", c.name); continue; }
        say(log, "%s : %5.1f i/s%s", c.name, r.fps,
            c.threads > 1 && !r.core1 ? " (coeur 2 refuse)" : "");
        best = std::max(best, r.fps);
    }
    say(log, "");
    say(log, "Meilleur : %.1f i/s (il en faut 30,", best);
    say(log, "environ 36 avec le reseau)");
    if (aptMainLoop()) play(log);
    if (log) fclose(log);
    say(nullptr, "");
    say(nullptr, "Resultats : sdmc:/3ds/twitch_bench.txt");
    say(nullptr, "A : recommencer   START : quitter");
}
}

int main() {
    gfxInitDefault();
    consoleInit(GFX_BOTTOM, nullptr);
    romfsInit();
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);
    C2D_Init(C2D_DEFAULT_MAX_OBJECTS);
    C2D_Prepare();
    gScreen.top = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    for (C3D_Tex& t : gScreen.tex) {
        C3D_TexInit(&t, kTexW, kTexH, GPU_RGB565);
        C3D_TexSetFilter(&t, GPU_LINEAR, GPU_LINEAR);
    }
    bool y2r = R_SUCCEEDED(y2rInit());
    if (y2r) {
        Y2RU_SetTransferEndInterrupt(true);
        Y2RU_GetTransferEndEvent(&gScreen.done);
    }
    // Part du second cœur (« syscore ») accordée à l'application.
    Result limit = APT_SetAppCpuTimeLimit(80);
    gAudio.ready = R_SUCCEEDED(ndspInit());
    if (gAudio.ready) {
        gAudio.data = static_cast<s16*>(linearAlloc(kBuffers * kSamples * 4));
        ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    }

    printf("Prototype video 160p\n\n");
    // « file: » est nécessaire, sinon « romfs: » est pris pour un protocole.
    av_log_set_level(AV_LOG_QUIET);
    bool loaded = gClip.load("file:romfs:/clip160.ts");
    bool ok = y2r && loaded;
    if (!y2r) printf("Initialisation impossible : y2r\n");
    if (!loaded) printf("Initialisation impossible :\n%s\n", gClip.error);
    struct mallinfo memory = mallinfo();
    printf("Memoire : %u Ko utilises sur %lu Ko\n", unsigned(memory.uordblks / 1024),
           (unsigned long)(envGetHeapSize() / 1024));
    if (R_FAILED(limit)) printf("Second coeur indisponible.\n");
    if (!gAudio.ready) printf("Pas de son : dspfirm.cdc absent\n(Rosalina > Miscellaneous > Dump DSP)\n");
    printf("\nA : lancer la mesure\nSTART : quitter\n");
    gfxFlushBuffers();

    while (aptMainLoop()) {
        hidScanInput();
        u32 down = hidKeysDown();
        if (down & KEY_START) break;
        if ((down & KEY_A) && ok) benchmark();
        present(C3D_FRAME_SYNCDRAW);
        gspWaitForVBlank();
    }

    gClip.close();
    if (gAudio.ready) { ndspExit(); linearFree(gAudio.data); }
    if (y2r) { svcCloseHandle(gScreen.done); y2rExit(); }
    for (C3D_Tex& t : gScreen.tex) C3D_TexDelete(&t);
    C2D_Fini();
    C3D_Fini();
    romfsExit();
    gfxExit();
    return 0;
}
