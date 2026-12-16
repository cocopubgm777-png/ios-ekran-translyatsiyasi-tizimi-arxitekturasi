/*
 * iphone-mirror receiver for Windows.
 *
 *   network thread: usbmuxd tunnel -> MRP/1 frames -> FFmpeg (D3D11VA) decode
 *   main thread:    newest decoded frame -> SDL2 (Direct3D 11) -> screen
 *
 * Only the newest frame is ever shown; nothing queues, so latency cannot pile up.
 *
 * Usage: iphone-mirror.exe [--tcp HOST[:PORT]] [--port N] [--sw]
 * Keys:  F / F11 / double-click = fullscreen, R = rotate 90, Esc = leave
 *        fullscreen, Q = quit.
 */
#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>

#include <stdio.h>
#include <string.h>

#include "usbmux.h"

#define MRP_PORT 47800
#define HEADER_SIZE 24
#define MAX_PAYLOAD (16 * 1024 * 1024)

typedef struct {
    /* settings */
    const char *tcp_host;
    int tcp_port;
    int device_port;
    int force_software;

    /* shared between threads (guarded by lock) */
    SDL_mutex *lock;
    AVFrame *latest;      /* newest decoded frame, CPU memory */
    int has_new;
    int orientation;      /* clockwise quarter turns from the phone */
    char status[128];
    double decode_ms;
    double mbps;
    int fps_in;

    volatile int running;
} App;

static void set_status(App *app, const char *msg) {
    SDL_LockMutex(app->lock);
    snprintf(app->status, sizeof app->status, "%s", msg);
    SDL_UnlockMutex(app->lock);
    printf("%s\n", msg);
    fflush(stdout);
}

/* ---------------------------------------------------------------- decoder */

typedef struct {
    AVCodecContext *ctx;
    AVBufferRef *hw_device;
    int codec_byte;
    int hw;
} Decoder;

static enum AVPixelFormat pick_format(AVCodecContext *ctx, const enum AVPixelFormat *fmts) {
    for (const enum AVPixelFormat *p = fmts; *p != AV_PIX_FMT_NONE; p++)
        if (*p == AV_PIX_FMT_D3D11 && ctx->hw_device_ctx) return *p;
    for (const enum AVPixelFormat *p = fmts; *p != AV_PIX_FMT_NONE; p++)
        if (*p == AV_PIX_FMT_NV12 || *p == AV_PIX_FMT_YUV420P || *p == AV_PIX_FMT_YUVJ420P) return *p;
    return fmts[0];
}

static void decoder_close(Decoder *d) {
    avcodec_free_context(&d->ctx);
    av_buffer_unref(&d->hw_device);
    d->codec_byte = -1;
}

static int decoder_open(Decoder *d, int codec_byte, int force_software) {
    decoder_close(d);
    enum AVCodecID id = codec_byte == 1 ? AV_CODEC_ID_H264 : AV_CODEC_ID_HEVC;
    const AVCodec *codec = avcodec_find_decoder(id);
    if (!codec) return -1;
    d->ctx = avcodec_alloc_context3(codec);
    if (!d->ctx) return -1;
    d->ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
    d->ctx->flags2 |= AV_CODEC_FLAG2_FAST;
    d->ctx->get_format = pick_format;
    d->hw = 0;
    if (!force_software &&
        av_hwdevice_ctx_create(&d->hw_device, AV_HWDEVICE_TYPE_D3D11VA, NULL, NULL, 0) == 0) {
        d->ctx->hw_device_ctx = av_buffer_ref(d->hw_device);
        d->ctx->thread_count = 1;
        d->hw = 1;
    } else {
        /* Slice threads only: frame threads would add whole frames of delay. */
        d->ctx->thread_type = FF_THREAD_SLICE;
        d->ctx->thread_count = 0;
    }
    if (avcodec_open2(d->ctx, codec, NULL) < 0) {
        decoder_close(d);
        return -1;
    }
    d->codec_byte = codec_byte;
    printf("Dekoder: %s, %s\n", codec->name, d->hw ? "GPU (D3D11VA)" : "CPU");
    return 0;
}

/* Decodes one access unit; on a new picture hands it to the render thread. */
static int decode_packet(App *app, Decoder *d, uint8_t *data, int size, int orientation) {
    AVPacket *pkt = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    AVFrame *sw = av_frame_alloc();
    int ok = -1;
    if (!pkt || !frame || !sw) goto done;
    pkt->data = data;
    pkt->size = size;
    if (avcodec_send_packet(d->ctx, pkt) < 0) goto done;
    ok = 0;
    while (avcodec_receive_frame(d->ctx, frame) == 0) {
        AVFrame *out = frame;
        if (frame->format == AV_PIX_FMT_D3D11) {
            /* GPU -> CPU copy of the NV12 picture (about 1 ms for 3.5 MP). */
            if (av_hwframe_transfer_data(sw, frame, 0) < 0) {
                av_frame_unref(frame);
                continue;
            }
            out = sw;
        }
        SDL_LockMutex(app->lock);
        av_frame_unref(app->latest);
        av_frame_move_ref(app->latest, out);
        app->has_new = 1;
        app->orientation = orientation;
        SDL_UnlockMutex(app->lock);
        av_frame_unref(frame);
        av_frame_unref(sw);
    }
done:
    av_packet_free(&pkt);
    av_frame_free(&frame);
    av_frame_free(&sw);
    return ok;
}

/* ---------------------------------------------------------------- network */

static SOCKET open_stream(App *app) {
    if (app->tcp_host) return tcp_connect(app->tcp_host, app->tcp_port);
    int ids[8];
    int n = usbmux_list_devices(ids, 8);
    if (n < 0) {
        set_status(app, "Apple Mobile Device Service topilmadi (iTunes o'rnatilganmi?)");
        return INVALID_SOCKET;
    }
    if (n == 0) {
        set_status(app, "iPhone topilmadi: USB kabelni ulang va \"Trust\" ni bosing");
        return INVALID_SOCKET;
    }
    for (int i = 0; i < n; i++) {
        SOCKET s = usbmux_connect(ids[i], app->device_port);
        if (s != INVALID_SOCKET) return s;
    }
    set_status(app, "iPhone ulangan. Ilovada \"Start Broadcast\" ni bosing...");
    return INVALID_SOCKET;
}

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static int network_thread(void *arg) {
    App *app = (App *)arg;
    Decoder dec = {0};
    dec.codec_byte = -1;
    uint8_t *payload = (uint8_t *)av_malloc(MAX_PAYLOAD + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!payload) return 1;

    while (app->running) {
        SOCKET s = open_stream(app);
        if (s == INVALID_SOCKET) {
            SDL_Delay(700);
            continue;
        }
        set_status(app, "Ulandi, kadr kutilmoqda...");
        int need_key = 1;
        Uint64 window_start = SDL_GetPerformanceCounter();
        int frames = 0;
        double bytes = 0, decode_total = 0;
        const double freq = (double)SDL_GetPerformanceFrequency();

        while (app->running) {
            uint8_t h[HEADER_SIZE];
            if (recv_all(s, h, HEADER_SIZE) != 0) break;
            if (memcmp(h, "MRP1", 4) != 0 || h[4] != 1) {
                set_status(app, "Noto'g'ri protokol, qayta ulanmoqda");
                break;
            }
            int codec = h[5], is_key = h[6] & 1, orientation = h[7] & 3;
            uint32_t len = rd32(h + 20);
            if (len > MAX_PAYLOAD) break;
            if (recv_all(s, payload, (int)len) != 0) break;
            memset(payload + len, 0, AV_INPUT_BUFFER_PADDING_SIZE);

            if (codec != dec.codec_byte) {
                if (decoder_open(&dec, codec, app->force_software) != 0) {
                    set_status(app, "Dekoderni ochib bo'lmadi");
                    break;
                }
                need_key = 1;
            }
            if (need_key && !is_key) continue;   /* wait for a clean start */
            need_key = 0;

            Uint64 t0 = SDL_GetPerformanceCounter();
            if (decode_packet(app, &dec, payload, (int)len, orientation) != 0) need_key = 1;
            decode_total += (SDL_GetPerformanceCounter() - t0) * 1000.0 / freq;
            frames++;
            bytes += len;

            double elapsed = (SDL_GetPerformanceCounter() - window_start) / freq;
            if (elapsed >= 1.0) {
                SDL_LockMutex(app->lock);
                app->fps_in = (int)(frames / elapsed + 0.5);
                app->mbps = bytes * 8 / elapsed / 1e6;
                app->decode_ms = frames ? decode_total / frames : 0;
                snprintf(app->status, sizeof app->status, "Translyatsiya");
                SDL_UnlockMutex(app->lock);
                window_start = SDL_GetPerformanceCounter();
                frames = 0;
                bytes = decode_total = 0;
            }
        }
        closesocket(s);
        if (dec.ctx) avcodec_flush_buffers(dec.ctx);
        set_status(app, "Aloqa uzildi, qayta ulanmoqda...");
        SDL_Delay(300);
    }
    decoder_close(&dec);
    av_free(payload);
    return 0;
}

/* ---------------------------------------------------------------- render */

static void parse_args(App *app, int argc, char **argv) {
    app->device_port = MRP_PORT;
    app->tcp_port = MRP_PORT;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--tcp") && i + 1 < argc) {
            static char host[256];
            snprintf(host, sizeof host, "%s", argv[++i]);
            char *colon = strrchr(host, ':');
            if (colon) {
                *colon = 0;
                app->tcp_port = atoi(colon + 1);
            }
            app->tcp_host = host;
        } else if (!strcmp(argv[i], "--port") && i + 1 < argc) {
            app->device_port = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--sw")) {
            app->force_software = 1;
        }
    }
}

int main(int argc, char **argv) {
    App app = {0};
    parse_args(&app, argc, argv);
    if (net_init() != 0) {
        fprintf(stderr, "Winsock xatosi\n");
        return 1;
    }

    SDL_SetMainReady();
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "direct3d11");
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "SDL: %s\n", SDL_GetError());
        return 1;
    }
    SDL_SetYUVConversionMode(SDL_YUV_CONVERSION_BT709);

    SDL_Window *win = SDL_CreateWindow("iPhone Mirror", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                       480, 960, SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    /* No vsync: a frame is presented as soon as it is decoded. */
    SDL_Renderer *ren = win ? SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED) : NULL;
    if (!ren) {
        fprintf(stderr, "Oyna/renderer: %s\n", SDL_GetError());
        return 1;
    }

    app.lock = SDL_CreateMutex();
    app.latest = av_frame_alloc();
    AVFrame *shown = av_frame_alloc();
    app.running = 1;
    snprintf(app.status, sizeof app.status, "Ishga tushmoqda...");
    SDL_Thread *net = SDL_CreateThread(network_thread, "network", &app);

    SDL_Texture *tex = NULL;
    int tex_w = 0, tex_h = 0, tex_fmt = -1;
    int user_turns = 0, phone_turns = 0, fullscreen = 0, sized_window = 0;
    int shown_frames = 0;
    Uint32 last_title = 0;
    int dirty = 1;

    while (app.running) {
        SDL_Event ev;
        /* Wake at least every 2 ms to pick up new frames quickly. */
        if (SDL_WaitEventTimeout(&ev, 2)) {
            do {
                if (ev.type == SDL_QUIT) app.running = 0;
                else if (ev.type == SDL_WINDOWEVENT) dirty = 1;
                else if (ev.type == SDL_MOUSEBUTTONDOWN && ev.button.clicks == 2) {
                    fullscreen = !fullscreen;
                    SDL_SetWindowFullscreen(win, fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                } else if (ev.type == SDL_KEYDOWN) {
                    switch (ev.key.keysym.sym) {
                    case SDLK_q: app.running = 0; break;
                    case SDLK_f:
                    case SDLK_F11:
                        fullscreen = !fullscreen;
                        SDL_SetWindowFullscreen(win, fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                        break;
                    case SDLK_ESCAPE:
                        if (fullscreen) {
                            fullscreen = 0;
                            SDL_SetWindowFullscreen(win, 0);
                        }
                        break;
                    case SDLK_r: user_turns = (user_turns + 1) & 3; dirty = 1; break;
                    default: break;
                    }
                }
            } while (SDL_PollEvent(&ev));
        }

        SDL_LockMutex(app.lock);
        int got = app.has_new;
        if (got) {
            av_frame_unref(shown);
            av_frame_move_ref(shown, app.latest);
            app.has_new = 0;
            phone_turns = app.orientation;
        }
        SDL_UnlockMutex(app.lock);

        if (got) {
            int fmt = shown->format == AV_PIX_FMT_NV12 ? SDL_PIXELFORMAT_NV12 : SDL_PIXELFORMAT_IYUV;
            if (!tex || tex_w != shown->width || tex_h != shown->height || tex_fmt != fmt) {
                if (tex) SDL_DestroyTexture(tex);
                tex = SDL_CreateTexture(ren, fmt, SDL_TEXTUREACCESS_STREAMING, shown->width, shown->height);
                tex_w = shown->width;
                tex_h = shown->height;
                tex_fmt = fmt;
                if (!sized_window && !fullscreen) {
                    /* Fit the phone's aspect into ~85% of the screen height. */
                    SDL_DisplayMode dm;
                    if (SDL_GetDesktopDisplayMode(0, &dm) == 0) {
                        int h = dm.h * 85 / 100;
                        SDL_SetWindowSize(win, h * tex_w / tex_h, h);
                        SDL_SetWindowPosition(win, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
                    }
                    sized_window = 1;
                }
            }
            if (tex) {
                if (fmt == SDL_PIXELFORMAT_NV12)
                    SDL_UpdateNVTexture(tex, NULL, shown->data[0], shown->linesize[0],
                                        shown->data[1], shown->linesize[1]);
                else
                    SDL_UpdateYUVTexture(tex, NULL, shown->data[0], shown->linesize[0],
                                         shown->data[1], shown->linesize[1],
                                         shown->data[2], shown->linesize[2]);
            }
            shown_frames++;
            dirty = 1;
        }

        if (dirty) {
            int ww, wh;
            SDL_GetRendererOutputSize(ren, &ww, &wh);
            SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
            SDL_RenderClear(ren);
            if (tex) {
                int turns = (phone_turns + user_turns) & 3;
                double sw = turns & 1 ? tex_h : tex_w, sh = turns & 1 ? tex_w : tex_h;
                double scale = SDL_min(ww / sw, wh / sh);
                SDL_Rect dst;
                dst.w = (int)(tex_w * scale);
                dst.h = (int)(tex_h * scale);
                dst.x = (ww - dst.w) / 2;
                dst.y = (wh - dst.h) / 2;
                SDL_RenderCopyEx(ren, tex, NULL, &dst, turns * 90.0, NULL, SDL_FLIP_NONE);
            }
            SDL_RenderPresent(ren);
            dirty = 0;
        }

        Uint32 now = SDL_GetTicks();
        if (now - last_title >= 1000) {
            char title[256];
            SDL_LockMutex(app.lock);
            if (tex)
                snprintf(title, sizeof title, "iPhone Mirror - %s | %d FPS | %.1f Mbit/s | dekod %.1f ms | %dx%d",
                         app.status, shown_frames, app.mbps, app.decode_ms, tex_w, tex_h);
            else
                snprintf(title, sizeof title, "iPhone Mirror - %s", app.status);
            SDL_UnlockMutex(app.lock);
            SDL_SetWindowTitle(win, title);
            shown_frames = 0;
            last_title = now;
        }
    }

    /* The network thread may sit in a blocking recv(); the process exit ends it. */
    SDL_DetachThread(net);
    av_frame_free(&shown);
    av_frame_free(&app.latest);
    if (tex) SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    WSACleanup();
    return 0;
}
