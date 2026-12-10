#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <mutex>
#include <string>
#include <unistd.h>
#include <unordered_set>

#include <wels/codec_api.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
#include <libavutil/version.h>
}

namespace {

void log_line(const char* msg) {
    char comm[64] = "?";
    if (FILE* cf = std::fopen("/proc/self/comm", "r")) {
        if (std::fgets(comm, sizeof(comm), cf)) {
            comm[std::strcspn(comm, "\r\n")] = '\0';
        }
        std::fclose(cf);
    }
    std::time_t now = std::time(nullptr);
    char ts[32] = "";
    std::strftime(ts, sizeof(ts), "%H:%M:%S", std::localtime(&now));
    if (FILE* f = std::fopen("/tmp/discord-openh264-shim.log", "a")) {
        std::fprintf(f, "[%s pid=%ld comm=%s] %s\n",
                     ts, static_cast<long>(getpid()), comm, msg);
        std::fclose(f);
    }
}

__attribute__((constructor))
static void shim_on_load() {
    log_line("CONSTRUCTOR: shim dlopen succeeded");
}

struct CiscoApi {
    bool ok = false;
    void* handle = nullptr;
    int (*CreateSVCEncoder)(ISVCEncoder**) = nullptr;
    void (*DestroySVCEncoder)(ISVCEncoder*) = nullptr;
    int (*GetDecoderCapability)(SDecoderCapability*) = nullptr;
    long (*CreateDecoder)(ISVCDecoder**) = nullptr;
    void (*DestroyDecoder)(ISVCDecoder*) = nullptr;
    OpenH264Version (*GetCodecVersion)(void) = nullptr;
    void (*GetCodecVersionEx)(OpenH264Version*) = nullptr;

    static CiscoApi& get() {
        static CiscoApi api;
        static std::once_flag once;
        std::call_once(once, []() {
            const char* home = std::getenv("HOME");
            if (!home) {
                log_line("ERROR: HOME unset");
                return;
            }
            std::string orig = std::string(home) +
                "/.local/share/discord-openh264-shim/libopenh264-2.7.0-linux64.8.so.orig";
            api.handle = dlopen(orig.c_str(), RTLD_LAZY | RTLD_LOCAL);
            if (!api.handle) {
                const char* e = dlerror();
                log_line((std::string("ERROR: dlopen(orig): ") + (e ? e : "null")).c_str());
                return;
            }
            api.CreateSVCEncoder = reinterpret_cast<decltype(api.CreateSVCEncoder)>(dlsym(api.handle, "WelsCreateSVCEncoder"));
            api.DestroySVCEncoder = reinterpret_cast<decltype(api.DestroySVCEncoder)>(dlsym(api.handle, "WelsDestroySVCEncoder"));
            api.GetDecoderCapability = reinterpret_cast<decltype(api.GetDecoderCapability)>(dlsym(api.handle, "WelsGetDecoderCapability"));
            api.CreateDecoder = reinterpret_cast<decltype(api.CreateDecoder)>(dlsym(api.handle, "WelsCreateDecoder"));
            api.DestroyDecoder = reinterpret_cast<decltype(api.DestroyDecoder)>(dlsym(api.handle, "WelsDestroyDecoder"));
            api.GetCodecVersion = reinterpret_cast<decltype(api.GetCodecVersion)>(dlsym(api.handle, "WelsGetCodecVersion"));
            api.GetCodecVersionEx = reinterpret_cast<decltype(api.GetCodecVersionEx)>(dlsym(api.handle, "WelsGetCodecVersionEx"));
            api.ok = api.CreateSVCEncoder && api.DestroySVCEncoder && api.CreateDecoder &&
                     api.DestroyDecoder && api.GetCodecVersion && api.GetCodecVersionEx;
            if (!api.ok) log_line("ERROR: missing symbols in orig Cisco library");
        });
        return api;
    }
};

struct FfmpegApi {
    bool ok = false;
    void* avc = nullptr;
    void* avu = nullptr;

    unsigned (*avcodec_version)(void) = nullptr;
    const AVCodec* (*avcodec_find_decoder)(enum AVCodecID) = nullptr;
    AVCodecContext* (*avcodec_alloc_context3)(const AVCodec*) = nullptr;
    int (*avcodec_open2)(AVCodecContext*, const AVCodec*, AVDictionary**) = nullptr;
    void (*avcodec_free_context)(AVCodecContext**) = nullptr;
    void (*avcodec_flush_buffers)(AVCodecContext*) = nullptr;
    int (*avcodec_send_packet)(AVCodecContext*, const AVPacket*) = nullptr;
    int (*avcodec_receive_frame)(AVCodecContext*, AVFrame*) = nullptr;
    AVPacket* (*av_packet_alloc)(void) = nullptr;
    void (*av_packet_free)(AVPacket**) = nullptr;
    int (*av_new_packet)(AVPacket*, int) = nullptr;
    void (*av_packet_unref)(AVPacket*) = nullptr;

    unsigned (*avutil_version)(void) = nullptr;
    AVFrame* (*av_frame_alloc)(void) = nullptr;
    void (*av_frame_free)(AVFrame**) = nullptr;
    void (*av_frame_unref)(AVFrame*) = nullptr;

    static FfmpegApi& get() {
        static FfmpegApi ff;
        static std::once_flag once;
        std::call_once(once, []() {
            ff.avc = dlmopen(LM_ID_NEWLM, "/usr/lib/libavcodec.so", RTLD_LAZY | RTLD_LOCAL);
            if (!ff.avc) {
                const char* e = dlerror();
                log_line((std::string("ERROR: dlmopen(libavcodec): ") + (e ? e : "null")).c_str());
                return;
            }
            Lmid_t lmid = 0;
            if (dlinfo(ff.avc, RTLD_DI_LMID, &lmid) != 0) {
                const char* e = dlerror();
                log_line((std::string("ERROR: dlinfo(RTLD_DI_LMID): ") + (e ? e : "null")).c_str());
                return;
            }
            ff.avu = dlmopen(lmid, "/usr/lib/libavutil.so", RTLD_LAZY | RTLD_LOCAL);
            if (!ff.avu) {
                const char* e = dlerror();
                log_line((std::string("ERROR: dlmopen(libavutil): ") + (e ? e : "null")).c_str());
                return;
            }

            #define LOAD_SYM(lib, name) ff.name = reinterpret_cast<decltype(ff.name)>(dlsym(ff.lib, #name))
            LOAD_SYM(avc, avcodec_version);
            LOAD_SYM(avc, avcodec_find_decoder);
            LOAD_SYM(avc, avcodec_alloc_context3);
            LOAD_SYM(avc, avcodec_open2);
            LOAD_SYM(avc, avcodec_free_context);
            LOAD_SYM(avc, avcodec_flush_buffers);
            LOAD_SYM(avc, avcodec_send_packet);
            LOAD_SYM(avc, avcodec_receive_frame);
            LOAD_SYM(avc, av_packet_alloc);
            LOAD_SYM(avc, av_packet_free);
            LOAD_SYM(avc, av_new_packet);
            LOAD_SYM(avc, av_packet_unref);
            LOAD_SYM(avu, avutil_version);
            LOAD_SYM(avu, av_frame_alloc);
            LOAD_SYM(avu, av_frame_free);
            LOAD_SYM(avu, av_frame_unref);
            #undef LOAD_SYM

            if (!ff.avcodec_version || !ff.avutil_version || !ff.avcodec_find_decoder ||
                !ff.avcodec_alloc_context3 || !ff.avcodec_open2 || !ff.avcodec_free_context ||
                !ff.avcodec_flush_buffers || !ff.avcodec_send_packet || !ff.avcodec_receive_frame ||
                !ff.av_packet_alloc || !ff.av_packet_free || !ff.av_new_packet ||
                !ff.av_packet_unref || !ff.av_frame_alloc || !ff.av_frame_free || !ff.av_frame_unref) {
                log_line("ERROR: missing FFmpeg symbols; falling back to Cisco");
                return;
            }

            unsigned c_maj = ff.avcodec_version() >> 16;
            unsigned u_maj = ff.avutil_version() >> 16;
            if (c_maj != LIBAVCODEC_VERSION_MAJOR || u_maj != LIBAVUTIL_VERSION_MAJOR) {
                log_line("WARN: system FFmpeg major version changed; recompile shim. Falling back to Cisco.");
                return;
            }

            ff.ok = true;
            log_line("OK: system FFmpeg H.264 decoder loaded in isolated namespace");
        });
        return ff;
    }
};

std::mutex g_decoders_mu;
std::unordered_set<ISVCDecoder*> g_shim_decoders;

class FfmpegOpenH264Decoder final : public ISVCDecoder {
public:
    FfmpegOpenH264Decoder() = default;
    ~FfmpegOpenH264Decoder() override { Uninitialize(); }

    long EXTAPI Initialize(const SDecodingParam*) override {
        std::lock_guard<std::mutex> lk(mu_);
        log_line("CALL: Initialize");
        cleanup_locked();
        auto& ff = FfmpegApi::get();
        if (!ff.ok) return cmInitParaError;

        const AVCodec* codec = ff.avcodec_find_decoder(AV_CODEC_ID_H264);
        if (!codec) {
            log_line("ERROR: avcodec_find_decoder(H264) returned null");
            return cmInitParaError;
        }

        ctx_ = ff.avcodec_alloc_context3(codec);
        pkt_ = ff.av_packet_alloc();
        frame_ = ff.av_frame_alloc();
        if (!ctx_ || !pkt_ || !frame_) {
            cleanup_locked();
            return cmMallocMemeError;
        }

        ctx_->thread_count = 1;
        ctx_->flags |= AV_CODEC_FLAG_LOW_DELAY;

        int rc = ff.avcodec_open2(ctx_, codec, nullptr);
        if (rc < 0) {
            log_line(("ERROR: avcodec_open2 failed rc=" + std::to_string(rc)).c_str());
            cleanup_locked();
            return cmInitParaError;
        }
        eos_ = false;
        flushed_ = false;
        log_line("OK: Initialize succeeded");
        return cmResultSuccess;
    }

    long EXTAPI Uninitialize() override {
        std::lock_guard<std::mutex> lk(mu_);
        cleanup_locked();
        return cmResultSuccess;
    }

    DECODING_STATE EXTAPI DecodeFrame(const unsigned char* pSrc, const int iSrcLen,
                                      unsigned char** ppDst, int* pStride,
                                      int& iWidth, int& iHeight) override {
        SBufferInfo info{};
        DECODING_STATE st = DecodeFrameNoDelay(pSrc, iSrcLen, ppDst, &info);
        if (st == dsErrorFree && info.iBufferStatus == 1) {
            if (pStride) {
                pStride[0] = info.UsrData.sSystemBuffer.iStride[0];
                pStride[1] = info.UsrData.sSystemBuffer.iStride[1];
            }
            iWidth = info.UsrData.sSystemBuffer.iWidth;
            iHeight = info.UsrData.sSystemBuffer.iHeight;
        }
        return st;
    }

    DECODING_STATE EXTAPI DecodeFrameNoDelay(const unsigned char* pSrc, const int iSrcLen,
                                             unsigned char** ppDst, SBufferInfo* pDstInfo) override {
        std::lock_guard<std::mutex> lk(mu_);
        auto& ff = FfmpegApi::get();
        if (!ctx_ || !ff.ok) return dsInvalidArgument;

        unsigned long long in_ts = pDstInfo ? pDstInfo->uiInBsTimeStamp : 0;
        if (pDstInfo) {
            std::memset(pDstInfo, 0, sizeof(*pDstInfo));
            pDstInfo->uiInBsTimeStamp = in_ts;
        }
        if (!pSrc || iSrcLen <= 0) {
            return flush_locked(ppDst, pDstInfo, in_ts);
        }

        if (flushed_) {
            ff.avcodec_flush_buffers(ctx_);
            flushed_ = false;
        }

        if (ff.av_new_packet(pkt_, iSrcLen) < 0) return dsOutOfMemory;
        std::memcpy(pkt_->data, pSrc, static_cast<size_t>(iSrcLen));
        pkt_->pts = static_cast<int64_t>(in_ts);
        pkt_->dts = pkt_->pts;

        int sret = ff.avcodec_send_packet(ctx_, pkt_);
        if (sret == AVERROR(EAGAIN)) {
            if (ff.avcodec_receive_frame(ctx_, frame_) == 0) {
                DECODING_STATE st = populate_output_locked(ppDst, pDstInfo, in_ts);
                ff.avcodec_send_packet(ctx_, pkt_);
                ff.av_packet_unref(pkt_);
                return st;
            }
        }
        ff.av_packet_unref(pkt_);

        int rret = ff.avcodec_receive_frame(ctx_, frame_);
        if (rret == 0) {
            return populate_output_locked(ppDst, pDstInfo, in_ts);
        }
        if (sret < 0 && sret != AVERROR(EAGAIN)) {
            return dsBitstreamError;
        }
        return dsErrorFree;
    }

    DECODING_STATE EXTAPI DecodeFrame2(const unsigned char* pSrc, const int iSrcLen,
                                       unsigned char** ppDst, SBufferInfo* pDstInfo) override {
        return DecodeFrameNoDelay(pSrc, iSrcLen, ppDst, pDstInfo);
    }

    DECODING_STATE EXTAPI FlushFrame(unsigned char** ppDst, SBufferInfo* pDstInfo) override {
        std::lock_guard<std::mutex> lk(mu_);
        unsigned long long in_ts = pDstInfo ? pDstInfo->uiInBsTimeStamp : 0;
        if (pDstInfo) {
            std::memset(pDstInfo, 0, sizeof(*pDstInfo));
            pDstInfo->uiInBsTimeStamp = in_ts;
        }
        return flush_locked(ppDst, pDstInfo, in_ts);
    }

    DECODING_STATE EXTAPI DecodeParser(const unsigned char*, const int, SParserBsInfo*) override {
        return dsErrorFree;
    }

    DECODING_STATE EXTAPI DecodeFrameEx(const unsigned char*, const int, unsigned char*,
                                        int, int&, int&, int&, int&) override {
        return dsInvalidArgument;
    }

    long EXTAPI SetOption(DECODER_OPTION eOptionId, void* pOption) override {
        std::lock_guard<std::mutex> lk(mu_);
        if (eOptionId == DECODER_OPTION_END_OF_STREAM && pOption) {
            eos_ = (*static_cast<int*>(pOption) != 0);
        }
        return cmResultSuccess;
    }

    long EXTAPI GetOption(DECODER_OPTION eOptionId, void* pOption) override {
        std::lock_guard<std::mutex> lk(mu_);
        if (!pOption) return cmInitParaError;
        switch (eOptionId) {
            case DECODER_OPTION_PROFILE:
                *static_cast<int*>(pOption) = (ctx_ && ctx_->profile >= 0) ? ctx_->profile : 66;
                return cmResultSuccess;
            case DECODER_OPTION_LEVEL:
                *static_cast<int*>(pOption) = (ctx_ && ctx_->level >= 0) ? ctx_->level : 31;
                return cmResultSuccess;
            case DECODER_OPTION_END_OF_STREAM:
                *static_cast<int*>(pOption) = eos_ ? 1 : 0;
                return cmResultSuccess;
            case DECODER_OPTION_NUM_OF_FRAMES_REMAINING_IN_BUFFER:
                *static_cast<int*>(pOption) = 0;
                return cmResultSuccess;
            default:
                return cmResultSuccess;
        }
    }

private:
    void cleanup_locked() {
        auto& ff = FfmpegApi::get();
        if (!ff.ok) return;
        if (frame_) ff.av_frame_free(&frame_);
        if (pkt_) ff.av_packet_free(&pkt_);
        if (ctx_) ff.avcodec_free_context(&ctx_);
    }

    DECODING_STATE flush_locked(unsigned char** ppDst, SBufferInfo* pDstInfo, unsigned long long in_ts) {
        auto& ff = FfmpegApi::get();
        if (!ctx_ || !ff.ok) return dsErrorFree;
        if (!flushed_) {
            ff.avcodec_send_packet(ctx_, nullptr);
            flushed_ = true;
        }
        if (ff.avcodec_receive_frame(ctx_, frame_) == 0) {
            return populate_output_locked(ppDst, pDstInfo, in_ts);
        }
        ff.avcodec_flush_buffers(ctx_);
        flushed_ = false;
        return dsErrorFree;
    }

    DECODING_STATE populate_output_locked(unsigned char** ppDst, SBufferInfo* pDstInfo,
                                          unsigned long long in_ts) {
        if (frame_->format != AV_PIX_FMT_YUV420P && frame_->format != AV_PIX_FMT_YUVJ420P) {
            return dsBitstreamError;
        }
        if (ppDst) {
            ppDst[0] = frame_->data[0];
            ppDst[1] = frame_->data[1];
            ppDst[2] = frame_->data[2];
        }
        if (pDstInfo) {
            pDstInfo->iBufferStatus = 1;
            pDstInfo->uiOutYuvTimeStamp =
                (frame_->pts != AV_NOPTS_VALUE) ? static_cast<unsigned long long>(frame_->pts) : in_ts;
            pDstInfo->pDst[0] = frame_->data[0];
            pDstInfo->pDst[1] = frame_->data[1];
            pDstInfo->pDst[2] = frame_->data[2];
            pDstInfo->UsrData.sSystemBuffer.iWidth = frame_->width;
            pDstInfo->UsrData.sSystemBuffer.iHeight = frame_->height;
            pDstInfo->UsrData.sSystemBuffer.iFormat = videoFormatI420;
            pDstInfo->UsrData.sSystemBuffer.iStride[0] = frame_->linesize[0];
            pDstInfo->UsrData.sSystemBuffer.iStride[1] = frame_->linesize[1];
        }
        return dsErrorFree;
    }

    std::mutex mu_;
    AVCodecContext* ctx_ = nullptr;
    AVPacket* pkt_ = nullptr;
    AVFrame* frame_ = nullptr;
    bool eos_ = false;
    bool flushed_ = false;
};

}  // namespace

extern "C" {

int WelsCreateSVCEncoder(ISVCEncoder** ppEncoder) {
    auto& c = CiscoApi::get();
    return c.ok ? c.CreateSVCEncoder(ppEncoder) : 1;
}

void WelsDestroySVCEncoder(ISVCEncoder* pEncoder) {
    auto& c = CiscoApi::get();
    if (c.ok) c.DestroySVCEncoder(pEncoder);
}

int WelsGetDecoderCapability(SDecoderCapability* pDecCapability) {
    auto& c = CiscoApi::get();
    if (c.ok && c.GetDecoderCapability) return c.GetDecoderCapability(pDecCapability);
    return 0;
}

long WelsCreateDecoder(ISVCDecoder** ppDecoder) {
    log_line("CALL: WelsCreateDecoder");
    if (!ppDecoder) return cmInitParaError;
    if (FfmpegApi::get().ok) {
        auto* dec = new FfmpegOpenH264Decoder();
        {
            std::lock_guard<std::mutex> lk(g_decoders_mu);
            g_shim_decoders.insert(dec);
        }
        *ppDecoder = dec;
        return cmResultSuccess;
    }
    auto& c = CiscoApi::get();
    return c.ok ? c.CreateDecoder(ppDecoder) : static_cast<long>(cmInitParaError);
}

void WelsDestroyDecoder(ISVCDecoder* pDecoder) {
    if (!pDecoder) return;
    bool is_shim = false;
    {
        std::lock_guard<std::mutex> lk(g_decoders_mu);
        is_shim = (g_shim_decoders.erase(pDecoder) > 0);
    }
    if (is_shim) {
        delete pDecoder;
    } else {
        auto& c = CiscoApi::get();
        if (c.ok) c.DestroyDecoder(pDecoder);
    }
}

OpenH264Version WelsGetCodecVersion(void) {
    log_line("CALL: WelsGetCodecVersion");
    auto& c = CiscoApi::get();
    if (c.ok) return c.GetCodecVersion();
    return OpenH264Version{2, 7, 0, 0};
}

void WelsGetCodecVersionEx(OpenH264Version* pVersion) {
    log_line("CALL: WelsGetCodecVersionEx");
    auto& c = CiscoApi::get();
    if (c.ok) {
        c.GetCodecVersionEx(pVersion);
    } else if (pVersion) {
        *pVersion = OpenH264Version{2, 7, 0, 0};
    }
}

}  // extern "C"
