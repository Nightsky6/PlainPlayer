// Dolby Vision 프로파일 5 테스트 영상 생성기 (PlainPlayer 검증용)
//
// 같은 그림(색 막대 7개 + 회색 램프)을 담은 6초짜리 1280x720 영상 3개를 만든다.
//   ref.mkv      : 일반 HDR10 (BT.2020 PQ, 전체 범위 YCbCr) — 정답 기준
//   p5.mkv       : DV 프로파일 5. 기본 레이어 = 재구성 곡선의 역함수를 적용한 값,
//                  RPU = 정방향 재구성 곡선 + BT.2020 YCC→RGB + (고정 LMS→RGB)의 역행렬.
//                  재구성이 올바르면 ref.mkv와 같은 화면이 나와야 한다.
//                  L1 최대 밝기: 0~89프레임 4000nits, 90~179프레임 300nits (장면 전환 테스트)
//   p5_nol1.mkv  : p5.mkv와 같되 L1 없음 → 톤매핑 기준이 ref.mkv와 같아(1000nits)
//                  SDR 톤매핑 화면에서 ref.mkv와 픽셀 단위로 비교할 수 있다.
//
// 재구성 곡선은 플레이어의 모든 경로를 거치도록 골랐다:
//   Y  : 두 구간 (2차 다항식 + 1차 다항식) → 구간 선택과 x² 항
//   Cb : MMR 1차 → MMR 계수 위치
//   Cr : MMR 2차 → 차수별 계수 위치
// RPU는 FFmpeg 공식 생성기(libx265 dolbyvision 옵션)가 만든다.
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
#include <libavutil/dovi_meta.h>
#include <libavutil/frame.h>
}
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdio>
#include <cmath>
#include <string>
#include <vector>
#include <functional>
#include <algorithm>

static const int W = 1280, H = 720, N = 180, FPS = 30;
static bool g_writeL1 = true; // false: no L1 block (tone-mapping basis = source_max_pq)

static double nitsToPq(double n) {
    const double m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
    double l = std::pow(std::max(n, 0.0) / 10000.0, m1);
    return std::pow((c1 + c2 * l) / (1 + c3 * l), m2);
}

// forward reshaping (must match the RPU written below), x = v / 1024
static double fwdY(double x)  { x = std::clamp(x, 0.0, 1023.0 / 1024); return std::clamp(x < 0.5 ? 0.8 * x + 0.2 * x * x : -0.1 + 1.1 * x, 0.0, 1.0); }
static double fwdCb(double x) { x = std::clamp(x, 0.0, 1023.0 / 1024); return std::clamp(0.05 + 0.9 * x, 0.0, 1.0); }
static double fwdCr(double x) { x = std::clamp(x, 0.0, 1023.0 / 1024); return std::clamp(0.05 + 0.8 * x + 0.2 * x * x, 0.0, 1.0); }

static int invert(const std::function<double(double)>& f, double t) {
    int best = 0; double bestErr = 1e9;
    for (int v = 0; v < 1024; v++) { double e = std::fabs(f(v / 1024.0) - t); if (e < bestErr) { bestErr = e; best = v; } }
    return best;
}

// target picture in full-range YCbCr (normalized), from PQ R'G'B'
static void pixel(int x, int y, double& Y, double& Cb, double& Cr) {
    double r, g, b;
    if (y < H * 3 / 4) {
        const double hi = 0.58, lo = 0.10;               // ~203 nit / ~0.3 nit
        static const double bars[7][3] = { {hi,hi,hi},{hi,hi,lo},{lo,hi,hi},{lo,hi,lo},{hi,lo,hi},{hi,lo,lo},{lo,lo,hi} };
        int i = std::min(6, x * 7 / W);
        r = bars[i][0]; g = bars[i][1]; b = bars[i][2];
    } else {
        r = g = b = 0.75 * x / (W - 1);                  // gray ramp up to ~1000 nit
    }
    Y  = 0.2627 * r + 0.6780 * g + 0.0593 * b;
    Cb = (b - Y) / 1.8814 + 0.5;
    Cr = (r - Y) / 1.4746 + 0.5;
}

static AVDOVIMetadata* makeDovi(size_t& size, int l1MaxPq) {
    AVDOVIMetadata* m = av_dovi_metadata_alloc(&size);
    AVDOVIRpuDataHeader* h = av_dovi_get_header(m);
    h->rpu_type = 2; h->rpu_format = 18; h->vdr_rpu_profile = 1; h->vdr_rpu_level = 0;
    h->chroma_resampling_explicit_filter_flag = 0;
    h->coef_data_type = 0; h->coef_log2_denom = 23;
    h->vdr_rpu_normalized_idc = 1; h->bl_video_full_range_flag = 1;
    h->bl_bit_depth = 10; h->el_bit_depth = 10; h->vdr_bit_depth = 12;
    h->spatial_resampling_filter_flag = 0; h->el_spatial_resampling_filter_flag = 0;
    h->disable_residual_flag = 1;

    auto fx = [](double v) { return (int64_t)std::llround(v * (1 << 23)); };
    AVDOVIDataMapping* mp = av_dovi_get_mapping(m);
    mp->vdr_rpu_id = 0; mp->mapping_color_space = 0; mp->mapping_chroma_format_idc = 0;
    mp->nlq_method_idc = AV_DOVI_NLQ_NONE; mp->num_x_partitions = 1; mp->num_y_partitions = 1;
    // Y: 2 pieces - quadratic then linear
    AVDOVIReshapingCurve& cy = mp->curves[0];
    cy.num_pivots = 3; cy.pivots[0] = 0; cy.pivots[1] = 512; cy.pivots[2] = 1023;
    cy.mapping_idc[0] = AV_DOVI_MAPPING_POLYNOMIAL; cy.poly_order[0] = 2;
    cy.poly_coef[0][0] = fx(0.0); cy.poly_coef[0][1] = fx(0.8); cy.poly_coef[0][2] = fx(0.2);
    cy.mapping_idc[1] = AV_DOVI_MAPPING_POLYNOMIAL; cy.poly_order[1] = 1;
    cy.poly_coef[1][0] = fx(-0.1); cy.poly_coef[1][1] = fx(1.1);
    // Cb: MMR order 1, own channel (index 1 = y component of [x,y,z,...])
    AVDOVIReshapingCurve& cb = mp->curves[1];
    cb.num_pivots = 2; cb.pivots[0] = 0; cb.pivots[1] = 1023;
    cb.mapping_idc[0] = AV_DOVI_MAPPING_MMR; cb.mmr_order[0] = 1;
    cb.mmr_constant[0] = fx(0.05); cb.mmr_coef[0][0][1] = fx(0.9);
    // Cr: MMR order 2, own channel (index 2 = z), linear + square terms
    AVDOVIReshapingCurve& cr = mp->curves[2];
    cr.num_pivots = 2; cr.pivots[0] = 0; cr.pivots[1] = 1023;
    cr.mapping_idc[0] = AV_DOVI_MAPPING_MMR; cr.mmr_order[0] = 2;
    cr.mmr_constant[0] = fx(0.05); cr.mmr_coef[0][0][2] = fx(0.8); cr.mmr_coef[0][1][2] = fx(0.2);

    AVDOVIColorMetadata* c = av_dovi_get_color(m);
    c->dm_metadata_id = 0; c->scene_refresh_flag = 1;
    const double ycc[9] = { 1.0, 0.0, 1.4746,  1.0, -0.164553, -0.571353,  1.0, 1.8814, 0.0 };
    for (int i = 0; i < 9; i++) c->ycc_to_rgb_matrix[i] = av_make_q((int)std::lround(ycc[i] * 8192), 8192);
    c->ycc_to_rgb_offset[0] = av_make_q(0, 1 << 28);
    c->ycc_to_rgb_offset[1] = av_make_q(1 << 27, 1 << 28);
    c->ycc_to_rgb_offset[2] = av_make_q(1 << 27, 1 << 28);
    // rgb_to_lms = inverse(libplacebo fixed LMS->RGB) so that lms2rgb * rgb_to_lms = I
    const double L[3][3] = {
        {  3.064396767855625,    -2.165961226711146,    0.1015574148869036   },
        { -0.65613130540261551,   1.7855694129834121,  -0.12943951030147041  },
        {  0.017360633500538487, -0.047244531564539943, 1.0298894699757705   } };
    double det = L[0][0]*(L[1][1]*L[2][2]-L[1][2]*L[2][1]) - L[0][1]*(L[1][0]*L[2][2]-L[1][2]*L[2][0]) + L[0][2]*(L[1][0]*L[2][1]-L[1][1]*L[2][0]);
    double inv[3][3] = {
        { (L[1][1]*L[2][2]-L[1][2]*L[2][1])/det, (L[0][2]*L[2][1]-L[0][1]*L[2][2])/det, (L[0][1]*L[1][2]-L[0][2]*L[1][1])/det },
        { (L[1][2]*L[2][0]-L[1][0]*L[2][2])/det, (L[0][0]*L[2][2]-L[0][2]*L[2][0])/det, (L[0][2]*L[1][0]-L[0][0]*L[1][2])/det },
        { (L[1][0]*L[2][1]-L[1][1]*L[2][0])/det, (L[0][1]*L[2][0]-L[0][0]*L[2][1])/det, (L[0][0]*L[1][1]-L[0][1]*L[1][0])/det } };
    for (int i = 0; i < 9; i++) c->rgb_to_lms_matrix[i] = av_make_q((int)std::lround(inv[i / 3][i % 3] * 16384), 16384);
    c->signal_eotf = 65535; c->signal_bit_depth = 12; c->signal_color_space = 0;
    c->signal_chroma_format = 0; c->signal_full_range_flag = 1;
    c->source_min_pq = (uint16_t)std::lround(nitsToPq(0.005) * 4095);
    c->source_max_pq = (uint16_t)std::lround(nitsToPq(1000) * 4095);
    c->source_diagonal = 42;

    if (!g_writeL1) return m;
    m->num_ext_blocks = 1;
    AVDOVIDmData* e = av_dovi_get_ext(m, 0);
    e->level = 1;
    e->l1.min_pq = 0; e->l1.max_pq = (uint16_t)l1MaxPq; e->l1.avg_pq = (uint16_t)std::lround(nitsToPq(50) * 4095);
    return m;
}

static int encode(const char* path, bool dv) {
    const AVCodec* codec = avcodec_find_encoder_by_name("libx265");
    if (!codec) { printf("no libx265\n"); return 1; }
    AVFormatContext* oc = nullptr;
    if (avformat_alloc_output_context2(&oc, nullptr, "matroska", path) < 0 || !oc) {
        printf("cannot create output context\n"); return 1;
    }
    AVStream* st = avformat_new_stream(oc, nullptr);
    AVCodecContext* ctx = avcodec_alloc_context3(codec);
    ctx->width = W; ctx->height = H; ctx->pix_fmt = AV_PIX_FMT_YUV420P10;
    ctx->time_base = { 1, FPS }; ctx->framerate = { FPS, 1 };
    ctx->color_range = AVCOL_RANGE_JPEG;
    // DV profile 5: VUI colour description unspecified (like real P5 streams);
    // FFmpeg picks profile 5 when colorspace and transfer are both unspecified.
    ctx->color_primaries = dv ? AVCOL_PRI_UNSPECIFIED : AVCOL_PRI_BT2020;
    ctx->color_trc       = dv ? AVCOL_TRC_UNSPECIFIED : AVCOL_TRC_SMPTE2084;
    ctx->colorspace      = dv ? AVCOL_SPC_UNSPECIFIED : AVCOL_SPC_BT2020_NCL;
    if (oc->oformat->flags & AVFMT_GLOBALHEADER) ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    av_opt_set(ctx->priv_data, "crf", "10", 0);
    av_opt_set(ctx->priv_data, "x265-params",
        dv ? "log-level=error:keyint=30:vbv-maxrate=40000:vbv-bufsize=40000"
           : "log-level=error:keyint=30", 0);
    if (dv) av_opt_set(ctx->priv_data, "dolbyvision", "1", 0);
    int ret = avcodec_open2(ctx, codec, nullptr);
    if (ret < 0) { char e[128]; av_strerror(ret, e, sizeof e); printf("open failed: %s\n", e); return 1; }
    avcodec_parameters_from_context(st->codecpar, ctx);
    st->time_base = ctx->time_base;
    if ((ret = avio_open(&oc->pb, path, AVIO_FLAG_WRITE)) < 0) {
        char e[128]; av_strerror(ret, e, sizeof e); printf("cannot open %s: %s\n", path, e); return 1;
    }
    if ((ret = avformat_write_header(oc, nullptr)) < 0) { char e[128]; av_strerror(ret, e, sizeof e); printf("header failed: %s\n", e); return 1; }

    // precompute target picture & base-layer code values
    std::vector<uint16_t> Yp(W * H), Up(W / 2 * H / 2), Vp(W / 2 * H / 2);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            double Yv, Cb, Cr; pixel(x, y, Yv, Cb, Cr);
            Yp[y * W + x] = (uint16_t)(dv ? invert(fwdY, Yv) : std::lround(Yv * 1023));
            if (!(x & 1) && !(y & 1)) {
                Up[(y / 2) * (W / 2) + x / 2] = (uint16_t)(dv ? invert(fwdCb, Cb) : std::lround(Cb * 1023));
                Vp[(y / 2) * (W / 2) + x / 2] = (uint16_t)(dv ? invert(fwdCr, Cr) : std::lround(Cr * 1023));
            }
        }

    AVPacket* pkt = av_packet_alloc();
    auto drain = [&]() {
        while (avcodec_receive_packet(ctx, pkt) >= 0) {
            av_packet_rescale_ts(pkt, ctx->time_base, st->time_base);
            pkt->stream_index = st->index;
            av_interleaved_write_frame(oc, pkt);
        }
    };
    for (int i = 0; i < N; i++) {
        AVFrame* f = av_frame_alloc();
        f->format = ctx->pix_fmt; f->width = W; f->height = H;
        av_frame_get_buffer(f, 0);
        f->color_range = ctx->color_range; f->color_primaries = ctx->color_primaries;
        f->color_trc = ctx->color_trc; f->colorspace = ctx->colorspace;
        for (int y = 0; y < H; y++) memcpy(f->data[0] + y * f->linesize[0], &Yp[y * W], W * 2);
        for (int y = 0; y < H / 2; y++) {
            memcpy(f->data[1] + y * f->linesize[1], &Up[y * (W / 2)], W);
            memcpy(f->data[2] + y * f->linesize[2], &Vp[y * (W / 2)], W);
        }
        f->pts = i;
        if (dv) {
            size_t sz = 0;
            int l1 = (int)std::lround(nitsToPq(i < 90 ? 4000 : 300) * 4095);
            AVDOVIMetadata* m = makeDovi(sz, l1);
            AVFrameSideData* sd = av_frame_new_side_data(f, AV_FRAME_DATA_DOVI_METADATA, sz);
            memcpy(sd->data, m, sz);
            av_free(m);
        }
        if ((ret = avcodec_send_frame(ctx, f)) < 0) { char e[128]; av_strerror(ret, e, sizeof e); printf("send failed: %s\n", e); return 1; }
        av_frame_free(&f);
        drain();
    }
    avcodec_send_frame(ctx, nullptr);
    drain();
    av_write_trailer(oc);
    avio_closep(&oc->pb);
    printf("%s written (dv=%d)\n", path, (int)dv);
    av_packet_free(&pkt); avcodec_free_context(&ctx); avformat_free_context(oc);
    return 0;
}

// FFmpeg은 Windows에서 파일 경로를 UTF-8로 받는다. 일반 main()의 argv는 ANSI(CP949)라
// 한글 경로가 깨져 파일을 열지 못하므로, 와이드 문자 인수를 받아 UTF-8로 변환한다.
static std::string ToUtf8(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

// 사용법: dvgen [출력 폴더]   (기본: 현재 폴더)
//   → <폴더>\ref.mkv, <폴더>\p5.mkv, <폴더>\p5_nol1.mkv
int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::string dir = (argc > 1) ? ToUtf8(argv[1]) : std::string(".");
    if (!dir.empty() && dir.back() != '\\' && dir.back() != '/') dir += '\\';
    const std::string ref = dir + "ref.mkv", p5 = dir + "p5.mkv", p5nol1 = dir + "p5_nol1.mkv";

    if (encode(ref.c_str(), false)) return 1;
    g_writeL1 = true;
    if (encode(p5.c_str(), true)) return 1;
    g_writeL1 = false;
    return encode(p5nol1.c_str(), true);
}
