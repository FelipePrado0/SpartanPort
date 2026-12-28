// SPDX-License-Identifier: GPL-2.0-or-later
#include "spartanport_png.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
}

namespace SpartanPng {

namespace {
constexpr int kMaxSide = 4096; // save icons are 228x128; anything far larger is not one

// A converter between RGBA and a JPEG's full range YUV, which FFmpeg also names YUVJ: it warns about
// that name on every use, so the plain format is given and the range set apart.
SwsContext* Converter(int from_w, int from_h, int from, int to_w, int to_h, int to, int filter) {
    const auto plain = [](int format) {
        return format == AV_PIX_FMT_YUVJ420P   ? AV_PIX_FMT_YUV420P
               : format == AV_PIX_FMT_YUVJ422P ? AV_PIX_FMT_YUV422P
               : format == AV_PIX_FMT_YUVJ444P ? AV_PIX_FMT_YUV444P
                                               : AVPixelFormat(format);
    };
    SwsContext* sws = sws_getContext(from_w, from_h, plain(from), to_w, to_h, plain(to), filter, nullptr, nullptr,
                                     nullptr);
    if (sws && (plain(from) != from || plain(to) != to)) {
        const int* matrix = sws_getCoefficients(SWS_CS_DEFAULT);
        sws_setColorspaceDetails(sws, matrix, 1, matrix, 1, 0, 1 << 16, 1 << 16);
    }
    return sws;
}
}

bool DecodeRgba(const unsigned char* data, size_t size, Image& out) {
    out = {};
    if (!data || !size || size > 64u << 20) {
        return false;
    }
    // A JPEG starts with FF D8 (the loading screen's backdrop); everything else is read as PNG.
    const bool jpeg = size > 2 && data[0] == 0xFF && data[1] == 0xD8;
    const AVCodec* codec = avcodec_find_decoder(jpeg ? AV_CODEC_ID_MJPEG : AV_CODEC_ID_PNG);
    AVCodecContext* context = codec ? avcodec_alloc_context3(codec) : nullptr;
    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    bool ok = context && packet && frame && avcodec_open2(context, codec, nullptr) == 0 &&
              av_new_packet(packet, int(size)) == 0;
    if (ok) {
        std::memcpy(packet->data, data, size);
        ok = avcodec_send_packet(context, packet) == 0 && avcodec_send_packet(context, nullptr) == 0 &&
             avcodec_receive_frame(context, frame) == 0 && frame->width > 0 && frame->height > 0 &&
             frame->width <= kMaxSide && frame->height <= kMaxSide;
    }
    if (ok) {
        SwsContext* sws = Converter(frame->width, frame->height, frame->format, frame->width, frame->height,
                                    AV_PIX_FMT_RGBA, SWS_POINT);
        ok = sws != nullptr;
        if (ok) {
            out.width = frame->width;
            out.height = frame->height;
            out.rgba.resize(size_t(out.width) * out.height * 4);
            uint8_t* planes[4] = {out.rgba.data(), nullptr, nullptr, nullptr};
            const int strides[4] = {out.width * 4, 0, 0, 0};
            ok = sws_scale(sws, frame->data, frame->linesize, 0, frame->height, planes, strides) ==
                 frame->height;
            sws_freeContext(sws);
            if (jpeg) { // no alpha in a JPEG: the scaler leaves that byte at 0
                for (size_t i = 3; i < out.rgba.size(); i += 4) out.rgba[i] = 255;
            }
        }
    }
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&context);
    if (!ok) {
        out = {};
    }
    return ok;
}

bool LoadRgba(const char* path, Image& out) {
    out = {};
    FILE* file = path ? std::fopen(path, "rb") : nullptr;
    if (!file) {
        return false;
    }
    std::vector<unsigned char> bytes;
    unsigned char chunk[65536];
    size_t n;
    while ((n = std::fread(chunk, 1, sizeof(chunk), file)) > 0 && bytes.size() <= (64u << 20)) {
        bytes.insert(bytes.end(), chunk, chunk + n);
    }
    std::fclose(file);
    return DecodeRgba(bytes.data(), bytes.size(), out);
}

bool EncodePhoto(const unsigned char* rgba, int width, int height, std::vector<unsigned char>& out) {
    out.clear();
    if (!rgba || width < 32 || height < 18) {
        return false;
    }
    const int crop_w = std::min(width, height * 16 / 9), crop_h = std::min(height, width * 9 / 16);
    const int w = std::min(crop_w, 1920) & ~1, h = std::min(crop_h, 1080) & ~1;
    const uint8_t* source[4] = {rgba + (size_t((height - crop_h) / 2) * width + (width - crop_w) / 2) * 4};
    const int stride[4] = {width * 4};

    const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_MJPEG);
    AVCodecContext* context = codec ? avcodec_alloc_context3(codec) : nullptr;
    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    SwsContext* sws = Converter(crop_w, crop_h, AV_PIX_FMT_RGBA, w, h, AV_PIX_FMT_YUVJ420P, SWS_AREA);
    bool ok = context && packet && frame && sws;
    if (ok) {
        context->width = frame->width = w;
        context->height = frame->height = h;
        context->pix_fmt = AV_PIX_FMT_YUVJ420P;
        frame->format = AV_PIX_FMT_YUVJ420P;
        context->color_range = frame->color_range = AVCOL_RANGE_JPEG;
        context->time_base = {1, 1};
        context->flags |= AV_CODEC_FLAG_QSCALE;
        context->global_quality = frame->quality = 3 * FF_QP2LAMBDA;
        ok = avcodec_open2(context, codec, nullptr) == 0 && av_frame_get_buffer(frame, 0) == 0 &&
             sws_scale(sws, source, stride, 0, crop_h, frame->data, frame->linesize) == h &&
             avcodec_send_frame(context, frame) == 0 && avcodec_send_frame(context, nullptr) == 0 &&
             avcodec_receive_packet(context, packet) == 0;
    }
    if (ok) {
        out.assign(packet->data, packet->data + packet->size);
    }
    sws_freeContext(sws);
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&context);
    return ok;
}

Image Enlarge(const Image& small) {
    Image out;
    const int scale = small.height > 0 ? 1080 / small.height : 0;
    if (scale < 2 || small.width * scale > kMaxSide || small.rgba.size() != size_t(small.width) * small.height * 4) {
        return out;
    }
    out.width = small.width * scale;
    out.height = small.height * scale;
    out.rgba.resize(size_t(out.width) * out.height * 4);
    SwsContext* sws = Converter(small.width, small.height, AV_PIX_FMT_RGBA, out.width, out.height, AV_PIX_FMT_RGBA,
                                SWS_LANCZOS | SWS_ACCURATE_RND);
    const uint8_t* source[4] = {small.rgba.data()};
    const int from[4] = {small.width * 4}, to[4] = {out.width * 4};
    uint8_t* planes[4] = {out.rgba.data()};
    if (!sws || sws_scale(sws, source, from, 0, small.height, planes, to) != out.height) {
        out = {};
    }
    sws_freeContext(sws);
    return out;
}

} // namespace SpartanPng
