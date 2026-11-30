#include "framework.h"
#include "Decoder.h"
#include <thread>
#include <cassert>
#include <cmath>

extern "C" {
#pragma comment(lib, "avfilter.lib")
}

Decoder::Decoder() = default;

Decoder::~Decoder() {
	close();
}

// 코덱이 D3D11VA를 지원하면 하드웨어 디코더를 구성
bool Decoder::initHwDecoder(const AVCodec* codec) {
	const AVHWDeviceType type = AV_HWDEVICE_TYPE_D3D11VA;

	// 코덱이 지원하는 하드웨어 픽셀 포맷 탐색
	AVPixelFormat hwFmt = AV_PIX_FMT_NONE;
	for (int i = 0;; ++i) {
		const AVCodecHWConfig* cfg = avcodec_get_hw_config(codec, i);
		if (!cfg) break;
		if ((cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) &&
			cfg->device_type == type) {
			hwFmt = cfg->pix_fmt;
			break;
		}
	}
	if (hwFmt == AV_PIX_FMT_NONE) return false;   // 이 코덱은 D3D11VA 미지원 → 소프트웨어

	if (av_hwdevice_ctx_create(&m_hwDeviceCtx, type, nullptr, nullptr, 0) < 0) {
		m_hwDeviceCtx = nullptr;
		return false;
	}

	m_hwPixFmt = hwFmt;
	m_videoCtx->hw_device_ctx = av_buffer_ref(m_hwDeviceCtx);
	m_videoCtx->opaque = this;
	m_videoCtx->get_format = &Decoder::getHwFormat;
	m_useHw = true;
	return true;
}

// 디코더가 제시하는 포맷 목록에서 하드웨어 포맷을 선택 (없으면 소프트웨어 폴백)
enum AVPixelFormat Decoder::getHwFormat(AVCodecContext* ctx,
	const enum AVPixelFormat* fmts) {
	Decoder* self = static_cast<Decoder*>(ctx->opaque);
	for (const enum AVPixelFormat* p = fmts; *p != AV_PIX_FMT_NONE; ++p)
		if (*p == self->m_hwPixFmt)
			return *p;
	self->m_useHw = false;   // 하드웨어 포맷 미제공 → 소프트웨어로
	return fmts[0];
}

// 비디오 스트림의 display matrix에서 회전 각도(0/90/180/270)를 읽음
static int ReadStreamRotation(AVStream* st) {
	if (!st || !st->codecpar) return 0;
	const AVPacketSideData* sd = av_packet_side_data_get(
		st->codecpar->coded_side_data,
		st->codecpar->nb_coded_side_data,
		AV_PKT_DATA_DISPLAYMATRIX);
	if (!sd || !sd->data) return 0;
	double deg = -av_display_rotation_get(
		reinterpret_cast<const int32_t*>(sd->data));
	if (deg != deg) return 0;              // NaN(잘못된 행렬) 방어
	int r = (int)std::lround(deg);
	r = ((r % 360) + 360) % 360;           // 0~359 정규화
	r = ((r + 45) / 90 % 4) * 90;          // 가장 가까운 90° 단위로 스냅
	return r;
}

// 앱 시작 시 사용 가능한 tempo 필터를 출력 창에 표시
static void logAvailableTempoFilters() {
	const char* names[] = { "rubberband", "scaletempo2", "atempo", nullptr };
	char msg[256];
	snprintf(msg, sizeof(msg), "[Decoder] Available tempo filters:");
	OutputDebugStringA(msg);
	for (int i = 0; names[i]; ++i) {
		bool found = (avfilter_get_by_name(names[i]) != nullptr);
		snprintf(msg, sizeof(msg), "  %-16s : %s", names[i], found ? "OK" : "없음");
		OutputDebugStringA(msg);
	}
	// 우선순위: rubberband > scaletempo2 > atempo
	const char* best = nullptr;
	for (int i = 0; names[i]; ++i) {
		if (avfilter_get_by_name(names[i])) { best = names[i]; break; }
	}
	snprintf(msg, sizeof(msg), "[Decoder] => 배속 재생 시 사용될 필터: %s", best ? best : "(없음 — 배속 불가)");
	OutputDebugStringA(msg);
}

bool Decoder::open(const std::wstring& path) {
	static bool s_logged = false;
	if (!s_logged) { s_logged = true; logAvailableTempoFilters(); }
	close();

	// wstring → UTF-8
	int len = WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, nullptr, 0, nullptr, nullptr);
	std::string utf8(len, '\0');
	WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, utf8.data(), len, nullptr, nullptr);

	if (avformat_open_input(&m_fmtCtx, utf8.c_str(), nullptr, nullptr) < 0)
		return false;
	if (avformat_find_stream_info(m_fmtCtx, nullptr) < 0)
		return false;

	m_duration = 0.0;
	// 컨테이너 duration을 기본값으로
	if (m_fmtCtx->duration != AV_NOPTS_VALUE)
		m_duration = (double)m_fmtCtx->duration / AV_TIME_BASE;

	// 비디오 스트림
	const AVCodec* vCodec = nullptr;
	m_videoStreamIdx = av_find_best_stream(m_fmtCtx, AVMEDIA_TYPE_VIDEO, -1, -1, &vCodec, 0);
	if (m_videoStreamIdx >= 0 && vCodec) {
		m_videoCtx = avcodec_alloc_context3(vCodec);
		if (avcodec_parameters_to_context(m_videoCtx,
			m_fmtCtx->streams[m_videoStreamIdx]->codecpar) < 0) {
			avcodec_free_context(&m_videoCtx);
			m_videoStreamIdx = -1;
		} else {
			initHwDecoder(vCodec);
			m_videoCtx->thread_count = 0; // 자동
			if (avcodec_open2(m_videoCtx, vCodec, nullptr) < 0) {
				avcodec_free_context(&m_videoCtx);
				m_videoStreamIdx = -1;
			} else {
				m_videoWidth  = m_videoCtx->width;
				m_videoHeight = m_videoCtx->height;
				m_videoRotation = ReadStreamRotation(         
					m_fmtCtx->streams[m_videoStreamIdx]);
				{
					const AVCodecParameters* cp = m_fmtCtx->streams[m_videoStreamIdx]->codecpar;
					if (auto* sd = av_packet_side_data_get(cp->coded_side_data, cp->nb_coded_side_data,
							AV_PKT_DATA_MASTERING_DISPLAY_METADATA);
						sd && sd->size >= sizeof(AVMasteringDisplayMetadata)) {
						memcpy(&m_streamMastering, sd->data, sizeof(m_streamMastering));
						m_hasStreamMastering = true;
					}
					if (auto* sd = av_packet_side_data_get(cp->coded_side_data, cp->nb_coded_side_data,
							AV_PKT_DATA_DOVI_CONF);
						sd && sd->size >= sizeof(AVDOVIDecoderConfigurationRecord)) {
						auto* cfg = reinterpret_cast<const AVDOVIDecoderConfigurationRecord*>(sd->data);
						m_doviProfile  = cfg->dv_profile;
						m_doviCompatId = cfg->dv_bl_signal_compatibility_id;
						char msg[128];
						snprintf(msg, sizeof(msg), "[Decoder] Dolby Vision profile %d (BL compat %d)\n",
							m_doviProfile, m_doviCompatId);
						OutputDebugStringA(msg);
					}
					if (auto* sd = av_packet_side_data_get(cp->coded_side_data, cp->nb_coded_side_data,
							AV_PKT_DATA_CONTENT_LIGHT_LEVEL);
						sd && sd->size >= sizeof(AVContentLightMetadata)) {
						memcpy(&m_streamCll, sd->data, sizeof(m_streamCll));
						m_hasStreamCll = true;
					}
				}

				// 스트림 duration이 있으면 컨테이너 값보다 정확
				AVStream* vs = m_fmtCtx->streams[m_videoStreamIdx];
				if (vs->duration != AV_NOPTS_VALUE && vs->time_base.den > 0)
					m_duration = (double)vs->duration * av_q2d(vs->time_base);

				// 평균 프레임 간격 계산
				AVRational fr = vs->avg_frame_rate;
				if (fr.num > 0 && fr.den > 0)
					m_frameDuration = (double)fr.den / fr.num;
				else
					m_frameDuration = 1.0 / 30.0;

				// 색공간 변환은 셰이더가 담당. sws는 렌더러가 직접 받지 못하는
				// 특수 포맷일 때만 디코드 스레드에서 지연 생성한다.
			}
		}
	}

	// 오디오 스트림
	const AVCodec* aCodec = nullptr;
	m_audioStreamIdx = av_find_best_stream(m_fmtCtx, AVMEDIA_TYPE_AUDIO, -1, -1, &aCodec, 0);
	if (m_audioStreamIdx >= 0 && aCodec) {
		m_audioCtx = avcodec_alloc_context3(aCodec);
		if (avcodec_parameters_to_context(m_audioCtx,
			m_fmtCtx->streams[m_audioStreamIdx]->codecpar) < 0) {
			avcodec_free_context(&m_audioCtx);
			m_audioStreamIdx = -1;
		} else if (avcodec_open2(m_audioCtx, aCodec, nullptr) < 0) {
			avcodec_free_context(&m_audioCtx);
			m_audioStreamIdx = -1;
		} else {
			m_audioSampleRate = m_audioCtx->sample_rate;
			m_audioChannels   = m_audioCtx->ch_layout.nb_channels;
			av_channel_layout_uninit(&m_outChLayout);
			av_channel_layout_copy(&m_outChLayout, &m_audioCtx->ch_layout);

			// swresample: 입력 포맷 → float32 인터리브(FLT) — planes 중간 버퍼 불필요
			if (swr_alloc_set_opts2(&m_swrCtx,
				&m_audioCtx->ch_layout,  AV_SAMPLE_FMT_FLT, m_audioSampleRate,
				&m_audioCtx->ch_layout,  m_audioCtx->sample_fmt, m_audioSampleRate,
				0, nullptr) < 0 || swr_init(m_swrCtx) < 0) {
				swr_free(&m_swrCtx);
				avcodec_free_context(&m_audioCtx);
				m_audioStreamIdx = -1;
			}
		}
	}

	// 자막 스트림 목록 수집
	m_subtitleStreamIndices.clear();
	m_subtitleTracks.clear();
	auto tagW = [](AVDictionary* md, const char* key) {
		std::wstring w;
		AVDictionaryEntry* t = av_dict_get(md, key, nullptr, 0);
		if (t && t->value) {
			int n = MultiByteToWideChar(CP_UTF8, 0, t->value, -1, nullptr, 0);
			if (n > 1) { w.resize(n - 1); MultiByteToWideChar(CP_UTF8, 0, t->value, -1, w.data(), n); }
		}
		return w;
	};
	for (unsigned i = 0; i < m_fmtCtx->nb_streams; ++i) {
		AVStream* st = m_fmtCtx->streams[i];
		if (st->codecpar->codec_type != AVMEDIA_TYPE_SUBTITLE) continue;
		m_subtitleStreamIndices.push_back((int)i);
		SubtitleTrackInfo ti;
		ti.streamIndex = (int)i;
		ti.language    = tagW(st->metadata, "language");
		if (ti.language == L"und") ti.language.clear();
		ti.title       = tagW(st->metadata, "title");
		ti.isDefault   = (st->disposition & AV_DISPOSITION_DEFAULT) != 0;
		ti.isForced    = (st->disposition & AV_DISPOSITION_FORCED) != 0;
		switch (st->codecpar->codec_id) {
		case AV_CODEC_ID_SUBRIP: case AV_CODEC_ID_TEXT: ti.codec = L"SRT"; break;
		case AV_CODEC_ID_ASS:    case AV_CODEC_ID_SSA:  ti.codec = L"ASS"; break;
		case AV_CODEC_ID_MOV_TEXT:                      ti.codec = L"TX3G"; break;
		case AV_CODEC_ID_WEBVTT:                        ti.codec = L"WebVTT"; break;
		case AV_CODEC_ID_HDMV_PGS_SUBTITLE:             ti.codec = L"PGS"; break;
		case AV_CODEC_ID_DVD_SUBTITLE:                  ti.codec = L"VobSub"; break;
		case AV_CODEC_ID_DVB_SUBTITLE:                  ti.codec = L"DVB"; break;
		default: {
			const char* n = avcodec_get_name(st->codecpar->codec_id);
			ti.codec.assign(n, n + strlen(n));
		}
		}
		const AVCodecDescriptor* desc = avcodec_descriptor_get(st->codecpar->codec_id);
		ti.isText = !(desc && (desc->props & AV_CODEC_PROP_BITMAP_SUB));
		m_subtitleTracks.push_back(std::move(ti));
	}

	// 챕터 목록 수집
	m_chapters.clear();
	for (unsigned i = 0; i < m_fmtCtx->nb_chapters; ++i) {
		AVChapter* ch = m_fmtCtx->chapters[i];
		ChapterInfo ci;
		ci.startSec = ch->start * av_q2d(ch->time_base);
		ci.endSec   = ch->end   * av_q2d(ch->time_base);
		// 제목 태그 읽기
		AVDictionaryEntry* tag = av_dict_get(ch->metadata, "title", nullptr, 0);
		if (tag && tag->value) {
			int wlen = MultiByteToWideChar(CP_UTF8, 0, tag->value, -1, nullptr, 0);
			if (wlen > 0) {
				ci.title.resize(wlen - 1);
				MultiByteToWideChar(CP_UTF8, 0, tag->value, -1, ci.title.data(), wlen);
			}
		}
		if (ci.title.empty()) {
			ci.title = L"Chapter " + std::to_wstring(i + 1);
		}
		m_chapters.push_back(std::move(ci));
	}

	return m_videoStreamIdx >= 0 || m_audioStreamIdx >= 0;
}

void Decoder::close() {
	stopDecoding();
	freeAtempoGraph();
	m_videoQueue.flush();
	m_audioQueue.flush();
	sws_freeContext(m_swsCtx);  m_swsCtx = nullptr;
	swr_free(&m_swrCtx);
	avcodec_free_context(&m_videoCtx);
	avcodec_free_context(&m_audioCtx);
	av_channel_layout_uninit(&m_outChLayout);
	if (m_hwDeviceCtx) av_buffer_unref(&m_hwDeviceCtx);
	m_hwPixFmt = AV_PIX_FMT_NONE;
	m_swsSrcFmt = AV_PIX_FMT_NONE;
	m_useHw = false;
	if (m_fmtCtx) { avformat_close_input(&m_fmtCtx); m_fmtCtx = nullptr; }
	m_videoStreamIdx = m_audioStreamIdx = -1;
	m_hasStreamMastering = false;
	m_hasStreamCll       = false;
	m_doviProfile        = 0;
	m_doviCompatId       = -1;
	m_videoPktQueue.flush();
	m_audioPktQueue.flush();
	m_videoDecEof = false;
	m_audioDecEof = false;
	m_speed.store(1.0);
	m_rebuildFilter.store(false);
}

void Decoder::setSpeed(double speed) {
	speed = std::max(0.25, std::min(speed, 4.0));
	m_speed.store(speed);
	m_rebuildFilter.store(true); // audioDecodeLoop에서 다음 패킷 처리 전 재구성
}

bool Decoder::reinitResamplerForOutput(int outSampleRate, int outChannels) {
	if (!m_audioCtx) return false;
	if (outSampleRate == m_audioCtx->sample_rate &&
		outChannels   == m_audioCtx->ch_layout.nb_channels) {
		// 변경 없음 — 기존 swr 유지
		return true;
	}

	// 출력 ch_layout 구성
	AVChannelLayout outLayout{};
	av_channel_layout_default(&outLayout, outChannels);

	SwrContext* newSwr = nullptr;
	int ret = swr_alloc_set_opts2(&newSwr,
		&outLayout,              AV_SAMPLE_FMT_FLT, outSampleRate,
		&m_audioCtx->ch_layout,  m_audioCtx->sample_fmt, m_audioCtx->sample_rate,
		0, nullptr);

	if (ret < 0 || swr_init(newSwr) < 0) {
		swr_free(&newSwr);
		av_channel_layout_uninit(&outLayout);
		return false;
	}

	// 필터 그래프가 실제 PCM 채널 구성과 일치하도록 출력 레이아웃 보관
	av_channel_layout_uninit(&m_outChLayout);
	av_channel_layout_copy(&m_outChLayout, &outLayout);
	av_channel_layout_uninit(&outLayout);

	swr_free(&m_swrCtx);
	m_swrCtx          = newSwr;
	m_audioSampleRate = outSampleRate;
	m_audioChannels   = outChannels;

	// 이미 구성된 필터 그래프도 무효화해 다음 프레임에서 재구성하도록 요청
	freeAtempoGraph();
	if (m_speed.load() != 1.0)
		m_rebuildFilter.store(true);

	return true;
}

void Decoder::freeAtempoGraph() {
	std::lock_guard<std::mutex> lk(m_filterMutex);
	if (m_filterGraph) {
		avfilter_graph_free(&m_filterGraph);
		m_filterGraph = nullptr;
		m_bufSrcCtx   = nullptr;
		m_bufSinkCtx  = nullptr;
	}
}

bool Decoder::buildAtempoGraph(double speed) {
	std::lock_guard<std::mutex> lk(m_filterMutex);

	{
		char msg[128];
		snprintf(msg, sizeof(msg), "[Decoder] buildAtempoGraph() called: speed=%.2fx", speed);
		OutputDebugStringA(msg);
	}

	if (m_filterGraph) {
		avfilter_graph_free(&m_filterGraph);
		m_filterGraph = nullptr;
	}

	if (!m_audioCtx) {
		OutputDebugStringA("[Decoder]   FAIL: m_audioCtx is null");
		return false;
	}

	m_filterGraph = avfilter_graph_alloc();
	if (!m_filterGraph) {
		OutputDebugStringA("[Decoder]   FAIL: avfilter_graph_alloc");
		return false;
	}

	const AVFilter* abuffer     = avfilter_get_by_name("abuffer");
	const AVFilter* abuffersink = avfilter_get_by_name("abuffersink");
	if (!abuffer || !abuffersink) {
		OutputDebugStringA("[Decoder]   FAIL: abuffer/abuffersink not found");
		avfilter_graph_free(&m_filterGraph); m_filterGraph = nullptr; return false;
	}

	char chLayoutStr[64] = {};
	av_channel_layout_describe(&m_outChLayout, chLayoutStr, sizeof(chLayoutStr));

	char abufArgs[256];
	snprintf(abufArgs, sizeof(abufArgs),
		"time_base=1/%d:sample_rate=%d:sample_fmt=%s:channel_layout=%s",
		m_audioSampleRate, m_audioSampleRate,
		av_get_sample_fmt_name(AV_SAMPLE_FMT_FLTP), chLayoutStr);

	if (avfilter_graph_create_filter(&m_bufSrcCtx, abuffer, "in",
		abufArgs, nullptr, m_filterGraph) < 0) {
		OutputDebugStringA("[Decoder]   FAIL: create abuffer");
		avfilter_graph_free(&m_filterGraph); m_filterGraph = nullptr; return false;
	}
	if (avfilter_graph_create_filter(&m_bufSinkCtx, abuffersink, "out",
		nullptr, nullptr, m_filterGraph) < 0) {
		OutputDebugStringA("[Decoder]   FAIL: create abuffersink");
		avfilter_graph_free(&m_filterGraph); m_filterGraph = nullptr; return false;
	}
	// FFmpeg 7.x(avfilter-11)에서는 abuffersink sample_fmts를 별도 설정하지 않아도
	// 그래프가 입력 포맷(FLTP)을 자동 협상함 — 설정 시도 시 오히려 실패함

	AVFilterContext* prevCtx = m_bufSrcCtx;

	auto addTempoFilter = [&](const AVFilter* filter, const char* args) -> bool {
		if (!filter) return false;
		AVFilterContext* ctx = nullptr;
		if (avfilter_graph_create_filter(&ctx, filter, nullptr, args, nullptr, m_filterGraph) < 0)
			return false;
		if (avfilter_link(prevCtx, 0, ctx, 0) < 0)
			return false;
		prevCtx = ctx;
		return true;
	};

	bool usedTempoFilter = false;
	// rubberband가 있으면 최우선 사용.
	// - phase=laminar   : 채널 간 위상 일관성 유지 → 에코/빗살 아티팩트 억제
	// - formant=shifted : 배속 변경 시 포먼트를 보정하지 않음 (preserved는 피치 이동용이라
	//                     순수 time-stretch에 사용하면 위상 경로가 달라져 에코 유발)
	// - window=standard : short/long 중간값 — 과도음 재현과 부드러움을 균형
	// - transients=crisp: 어택 타이밍 보존
	// - channels=apart  : 스테레오 채널을 독립 처리 → 위상 간섭 최소화
	{
		const AVFilter* rubberband = avfilter_get_by_name("rubberband");
		if (rubberband) {
			char args[256];
			snprintf(args, sizeof(args),
				"tempo=%.6f:transients=crisp:detector=compound:phase=laminar:window=standard:formant=shifted:pitchq=quality:channels=apart",
				speed);
			usedTempoFilter = addTempoFilter(rubberband, args);
			if (usedTempoFilter) m_activeTempoFilter = "rubberband";
			else OutputDebugStringA("[Decoder]   rubberband found but addTempoFilter failed");
		}
	}

	// scaletempo2
	if (!usedTempoFilter) {
		const AVFilter* f2 = avfilter_get_by_name("scaletempo2");
		if (f2) {
			char args[128];
			snprintf(args, sizeof(args), "speed=%.6f", speed);
			usedTempoFilter = addTempoFilter(f2, args);
			if (usedTempoFilter) m_activeTempoFilter = "scaletempo2";
			else OutputDebugStringA("[Decoder]   scaletempo2 found but addTempoFilter failed");
		}
	}

	if (!usedTempoFilter) {
		const AVFilter* atempo = avfilter_get_by_name("atempo");
		if (!atempo) {
			OutputDebugStringA("[Decoder]   FAIL: no tempo filter available (rubberband/scaletempo2/atempo all missing)");
			avfilter_graph_free(&m_filterGraph);
			m_filterGraph = nullptr;
			return false;
		}

		auto addAtempoStage = [&](double val) -> bool {
			char args[64];
			snprintf(args, sizeof(args), "tempo=%.6f", val);
			return addTempoFilter(atempo, args);
		};

		// atempo 허용 범위: 0.5 ~ 2.0 (단일 인스턴스 기준)
		// 스테이지를 최소화해야 WSOLA 아티팩트 누적을 줄일 수 있음.
		const double target = std::max(0.25, std::min(speed, 4.0));
		bool atempoOk = true;
		if (target > 1.0) {
			int stages = std::max(1, (int)std::ceil(std::log(target) / std::log(2.0)));
			double stageTempo = std::pow(target, 1.0 / stages);
			for (int i = 0; i < stages; ++i) {
				if (!addAtempoStage(stageTempo)) { atempoOk = false; break; }
			}
		} else if (target < 1.0) {
			int stages = std::max(1, (int)std::ceil(std::log(target) / std::log(0.5)));
			double stageTempo = std::pow(target, 1.0 / stages);
			for (int i = 0; i < stages; ++i) {
				if (!addAtempoStage(stageTempo)) { atempoOk = false; break; }
			}
		} else {
			atempoOk = addAtempoStage(1.0);
		}
		if (!atempoOk) {
			avfilter_graph_free(&m_filterGraph);
			m_filterGraph = nullptr;
			return false;
		}
		m_activeTempoFilter = "atempo";
	}

	// 고배속(1.5x 이상) 후처리: soxr 리샘플러로 WSOLA 아티팩트와 고주파 노이즈 감쇠
	// soxr이 없는 FFmpeg 빌드에서는 조용히 건너뜀
	if (speed >= 1.5) {
		const AVFilter* aresample = avfilter_get_by_name("aresample");
		if (aresample) {
			// resampler=soxr: SoX 고품질 리샘플러 사용
			// precision=28: 28비트 정밀도 (기본 20보다 높음, 아티팩트 감쇠 향상)
			AVFilterContext* resCtx = nullptr;
			const char* resArgs = "resampler=soxr:precision=28";
			if (avfilter_graph_create_filter(&resCtx, aresample, "aresample_out",
				resArgs, nullptr, m_filterGraph) == 0) {
				if (avfilter_link(prevCtx, 0, resCtx, 0) == 0)
					prevCtx = resCtx;
				// 링크 실패 시 resCtx는 그래프가 소유하므로 별도 해제 불필요
			}
		}
	}

	if (avfilter_link(prevCtx, 0, m_bufSinkCtx, 0) < 0) {
		OutputDebugStringA("[Decoder]   FAIL: final avfilter_link to sink");
		avfilter_graph_free(&m_filterGraph); m_filterGraph = nullptr; return false;
	}
	if (avfilter_graph_config(m_filterGraph, nullptr) < 0) {
		OutputDebugStringA("[Decoder]   FAIL: avfilter_graph_config");
		avfilter_graph_free(&m_filterGraph); m_filterGraph = nullptr; return false;
	}

	{
		char msg[128];
		snprintf(msg, sizeof(msg), "[Decoder]   SUCCESS: filter=%s speed=%.2fx",
			m_activeTempoFilter, speed);
		OutputDebugStringA(msg);
	}
	return true;
}

void Decoder::startDecoding() {
	m_running = true;
	m_videoDecEof = false;
	m_audioDecEof = false;
	m_videoQueue.reset();
	m_audioQueue.reset();
	m_videoPktQueue.reset();
	m_audioPktQueue.reset();
	m_readThread = std::thread(&Decoder::readLoop, this);
	if (m_videoCtx)
		m_videoDecThread = std::thread(&Decoder::videoDecodeLoop, this);
	if (m_audioCtx && m_swrCtx)
		m_audioDecThread = std::thread(&Decoder::audioDecodeLoop, this);
}

void Decoder::stopDecoding() {
	m_running = false;
	// 모든 큐를 flush해 push/pop에서 대기 중인 스레드를 깨운다
	m_videoPktQueue.flush();
	m_audioPktQueue.flush();
	m_videoQueue.flush();
	m_audioQueue.flush();
	if (m_readThread.joinable())     m_readThread.join();
	if (m_videoDecThread.joinable()) m_videoDecThread.join();
	if (m_audioDecThread.joinable()) m_audioDecThread.join();
}

// seek 흐름 (serial로 이전 세대 데이터를 걸러냄):
//  1) [호출 스레드] serial 증가, 패킷/프레임 큐를 flush 상태로 → 이후 stale push는 모두 실패
//  2) [읽기 스레드] av_seek_frame 후 패킷 큐 reset, 각 큐에 Flush 표식(serial, 목표) 삽입
//  3) [디코드 스레드] Flush 표식 수신 → 코덱 flush, 자기 프레임 큐 reset, 목표 이전 프레임 스킵
// 프레임 큐의 flush 해제는 해당 디코드 스레드만 하므로, 표식 이전의 stale 프레임이
// 큐에 들어갈 틈이 없다.
void Decoder::seek(double seconds) {
	std::lock_guard<std::mutex> lk(m_seekMutex);
	m_seekTarget  = seconds;
	m_serial.fetch_add(1);
	m_seekRequest = true;
	m_videoPktQueue.flush();
	m_audioPktQueue.flush();
	m_videoQueue.flush();
	m_audioQueue.flush();
	m_videoDecEof = false;
	m_audioDecEof = false;
}

void Decoder::readLoop() {
	int  readSerial = m_serial.load();
	bool eofSent    = false;

	while (m_running) {
		if (m_seekRequest.load()) {
			// seek()와 같은 뮤텍스 안에서 처리해, 처리 도중 들어온 다음 seek의
			// flush 상태를 reset()으로 지워버리지 않도록 한다.
			std::lock_guard<std::mutex> lk(m_seekMutex);
			double target = m_seekTarget;
			readSerial    = m_serial.load();
			m_seekRequest = false;
			av_seek_frame(m_fmtCtx, -1, (int64_t)(target * AV_TIME_BASE), AVSEEK_FLAG_BACKWARD);
			m_videoPktQueue.reset();
			m_audioPktQueue.reset();
			// 큐가 방금 비었으므로 아래 push는 블로킹되지 않는다
			auto pushFlush = [&](FrameQueue<PacketItem>& q) {
				PacketItem it;
				it.kind       = PacketItem::Kind::Flush;
				it.serial     = readSerial;
				it.seekTarget = target;
				q.push(std::move(it));
			};
			if (m_videoCtx) pushFlush(m_videoPktQueue);
			if (m_audioCtx) pushFlush(m_audioPktQueue);
			eofSent = false;
		}

		AVPacketPtr pkt(av_packet_alloc());
		if (!pkt) break;
		int ret = av_read_frame(m_fmtCtx, pkt.get());
		if (ret == AVERROR_EOF || (ret < 0 && m_fmtCtx->pb && avio_feof(m_fmtCtx->pb))) {
			if (!eofSent) {
				// 디코더 내부에 남은 프레임(B-프레임 지연, 프레임 스레딩)을 drain하도록 알림
				auto pushEof = [&](FrameQueue<PacketItem>& q) {
					PacketItem it;
					it.kind   = PacketItem::Kind::Eof;
					it.serial = readSerial;
					q.push(std::move(it));
				};
				if (m_videoCtx) pushEof(m_videoPktQueue);
				if (m_audioCtx) pushEof(m_audioPktQueue);
				eofSent = true;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
			continue;
		}
		if (ret < 0) {
			if (ret != AVERROR(EAGAIN))
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
			continue;
		}

		PacketItem it;
		it.serial = readSerial;
		int idx = pkt->stream_index;
		it.pkt = std::move(pkt);
		if (idx == m_videoStreamIdx && m_videoCtx)
			m_videoPktQueue.push(std::move(it));   // 가득 차면 대기 (seek/정지 시 flush로 해제)
		else if (idx == m_audioStreamIdx && m_audioCtx)
			m_audioPktQueue.push(std::move(it));
		// 그 외 스트림(자막 등)은 버림 — it 소멸 시 패킷 해제
	}
}

// 코덱에 패킷(nullptr이면 drain)을 넣고 나오는 프레임을 모두 handler로 넘긴다
template<typename Fn>
static void sendAndReceive(AVCodecContext* ctx, const AVPacket* pkt, AVFrame* frame, Fn&& handler) {
	int ret = avcodec_send_packet(ctx, pkt);
	while (true) {
		int r = avcodec_receive_frame(ctx, frame);
		if (r < 0) break;
		handler(frame);
		av_frame_unref(frame);
	}
	// 출력 버퍼가 차서 입력을 거부했던 경우: 위에서 비웠으니 다시 넣는다
	if (ret == AVERROR(EAGAIN) && pkt) {
		if (avcodec_send_packet(ctx, pkt) >= 0) {
			while (avcodec_receive_frame(ctx, frame) >= 0) {
				handler(frame);
				av_frame_unref(frame);
			}
		}
	}
}

void Decoder::videoDecodeLoop() {
	AVFramePtr frame(av_frame_alloc());
	if (!frame) return;

	while (m_running) {
		PacketItem it;
		if (!m_videoPktQueue.pop(it)) {
			// flush 상태(seek 처리 대기/정지) → 잠깐 쉬고 재시도
			if (!m_running) break;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
			continue;
		}
		const int cur = m_serial.load();

		if (it.kind == PacketItem::Kind::Flush) {
			avcodec_flush_buffers(m_videoCtx);
			if (it.serial == cur) {
				m_seekSkipVideoUntil.store(it.seekTarget);
				m_videoDecEof = false;
				m_videoQueue.reset(); // 이 시점부터 새 세대 프레임만 들어감
			}
			continue;
		}
		if (it.serial != cur) continue; // 이전 seek 세대의 패킷

		if (it.kind == PacketItem::Kind::Eof) {
			sendAndReceive(m_videoCtx, nullptr, frame.get(),
				[&](AVFrame* f) { handleVideoFrame(f, it.serial); });
			// 목표 지점을 찾지 못한 채 EOF에 도달했으면 스킵 해제
			m_seekSkipVideoUntil.store(-1.0);
			if (it.serial == m_serial.load()) m_videoDecEof = true;
			continue;
		}

		sendAndReceive(m_videoCtx, it.pkt.get(), frame.get(),
			[&](AVFrame* f) { handleVideoFrame(f, it.serial); });
	}
}

static bool isRendererFormat(int fmt) {
	switch (fmt) {
	case AV_PIX_FMT_NV12:
	case AV_PIX_FMT_P010LE:
	case AV_PIX_FMT_YUV420P:
	case AV_PIX_FMT_YUVJ420P:
	case AV_PIX_FMT_YUV420P10LE:
		return true;
	default:
		return false;
	}
}

void Decoder::handleVideoFrame(AVFrame* frame, int serial) {
	if (serial != m_serial.load()) return;

	AVRational tb = m_fmtCtx->streams[m_videoStreamIdx]->time_base;
	int64_t rawPts = (frame->pts != AV_NOPTS_VALUE) ? frame->pts : frame->best_effort_timestamp;
	double framePts = (rawPts != AV_NOPTS_VALUE) ? rawPts * av_q2d(tb) : 0.0;

	// seek 직후 목표 지점 이전 프레임: 참조 복원을 위해 디코딩은 했지만
	// 표시되지 않으므로 하드웨어 전송 등 이후 처리를 건너뛴다.
	double skipUntil = m_seekSkipVideoUntil.load();
	if (skipUntil >= 0.0 && framePts + m_frameDuration < skipUntil) return;
	if (skipUntil >= 0.0) m_seekSkipVideoUntil.store(-1.0);

	AVFramePtr out(av_frame_alloc());
	if (!out) return;
	if (m_useHw && frame->format == m_hwPixFmt) {
		// GPU 표면 → CPU (NV12 / P010)
		if (av_hwframe_transfer_data(out.get(), frame, 0) < 0) return;
		av_frame_copy_props(out.get(), frame);
	} else {
		// 소프트웨어 디코딩: 픽셀 복사 없이 참조만 증가
		if (av_frame_ref(out.get(), frame) < 0) return;
	}

	if (!isRendererFormat(out->format)) {
		// 렌더러가 직접 못 받는 포맷(4:2:2, 4:4:4, RGB 등)만 YUV420P로 변환
		AVFramePtr conv(av_frame_alloc());
		if (!conv) return;
		conv->format = AV_PIX_FMT_YUV420P;
		conv->width  = out->width;
		conv->height = out->height;
		if (av_frame_get_buffer(conv.get(), 0) < 0) return;
		m_swsCtx = sws_getCachedContext(m_swsCtx,
			out->width, out->height, (AVPixelFormat)out->format,
			out->width, out->height, AV_PIX_FMT_YUV420P,
			SWS_BILINEAR, nullptr, nullptr, nullptr);
		if (!m_swsCtx) return;
		sws_scale(m_swsCtx, out->data, out->linesize, 0, out->height,
			conv->data, conv->linesize);
		av_frame_copy_props(conv.get(), out.get());
		out = std::move(conv);
	}

	VideoFrame vf;
	vf.width  = out->width;
	vf.height = out->height;
	vf.pts    = framePts;
	vf.frame  = std::move(out);
	m_videoQueue.push(std::move(vf)); // flush 상태면 실패 → 프레임 폐기
}

void Decoder::audioDecodeLoop() {
	AVFramePtr frame(av_frame_alloc());
	if (!frame) return;

	while (m_running) {
		// 속도가 바뀌었으면 필터 그래프 재구성 + 이전 속도로 처리된 프레임 제거
		if (m_rebuildFilter.exchange(false)) {
			double spd = m_speed.load();
			if (spd == 1.0) freeAtempoGraph();
			else            buildAtempoGraph(spd);
			// reset()이 아니라 clear(): 진행 중인 seek의 flush 상태를 지우면 안 됨
			m_audioQueue.clear();
			avcodec_flush_buffers(m_audioCtx);
		}

		PacketItem it;
		if (!m_audioPktQueue.pop(it)) {
			if (!m_running) break;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
			continue;
		}
		const int cur = m_serial.load();

		if (it.kind == PacketItem::Kind::Flush) {
			avcodec_flush_buffers(m_audioCtx);
			if (it.serial == cur) {
				// tempo 필터는 내부 버퍼를 가지므로 seek 시 재구성
				double spd = m_speed.load();
				if (spd != 1.0) buildAtempoGraph(spd);
				m_seekSkipAudioUntil.store(it.seekTarget);
				m_audioDecEof = false;
				m_audioQueue.reset();
			}
			continue;
		}
		if (it.serial != cur) continue;

		if (it.kind == PacketItem::Kind::Eof) {
			sendAndReceive(m_audioCtx, nullptr, frame.get(),
				[&](AVFrame* f) { handleAudioFrame(f, it.serial); });
			m_seekSkipAudioUntil.store(-1.0);
			if (it.serial == m_serial.load()) m_audioDecEof = true;
			continue;
		}

		sendAndReceive(m_audioCtx, it.pkt.get(), frame.get(),
			[&](AVFrame* f) { handleAudioFrame(f, it.serial); });
	}
}

void Decoder::handleAudioFrame(AVFrame* frame, int serial) {
	if (serial != m_serial.load()) return;
	// 속도 변경 요청이 있으면 이 프레임은 버리고 루프 상단에서 필터 재구성
	if (m_rebuildFilter.load()) return;

	// float32 인터리브(FLT)로 직접 변환.
	// swr 내부 지연 및 샘플레이트 변환으로 출력 샘플 수가 입력보다 많아질 수 있으므로
	// swr_get_delay + av_rescale_rnd로 필요한 출력 버퍼 크기를 계산해 할당한다.
	int inSamples = frame->nb_samples;
	int64_t delay = swr_get_delay(m_swrCtx, m_audioCtx->sample_rate);
	int dstSamples = (int)av_rescale_rnd(
		delay + inSamples, m_audioSampleRate, m_audioCtx->sample_rate, AV_ROUND_UP);
	dstSamples = std::max(dstSamples, inSamples);
	std::vector<float> pcm((size_t)dstSamples * m_audioChannels);
	uint8_t* dstPtr = reinterpret_cast<uint8_t*>(pcm.data());
	int outSamples = swr_convert(m_swrCtx, &dstPtr, dstSamples,
		(const uint8_t**)frame->data, inSamples);

	AVRational tb = m_fmtCtx->streams[m_audioStreamIdx]->time_base;
	int64_t rawPts = (frame->pts != AV_NOPTS_VALUE) ? frame->pts : frame->best_effort_timestamp;
	double pts = (rawPts != AV_NOPTS_VALUE) ? rawPts * av_q2d(tb) : 0.0;

	if (outSamples <= 0) return;
	pcm.resize((size_t)outSamples * m_audioChannels);

	// seek 직후 목표 지점 이전 프레임: swr 내부 상태 유지를 위해 변환은 했지만
	// tempo 필터 처리와 큐 push는 건너뛴다.
	{
		double skipUntil = m_seekSkipAudioUntil.load();
		double frameDur = (double)outSamples / m_audioSampleRate;
		if (skipUntil >= 0.0 && pts + frameDur < skipUntil) return;
		if (skipUntil >= 0.0) m_seekSkipAudioUntil.store(-1.0);
	}

	std::unique_lock<std::mutex> flk(m_filterMutex);
	if (!(m_filterGraph && m_bufSrcCtx && m_bufSinkCtx)) {
		// speed == 1.0: 필터 없이 직접 push
		flk.unlock();
		AudioFrame af;
		af.sampleRate  = m_audioSampleRate;
		af.channels    = m_audioChannels;
		af.sampleCount = outSamples;
		af.pts         = pts;
		af.data        = std::move(pcm);
		m_audioQueue.push(std::move(af));
		return;
	}

	// tempo 필터 적용 (planar float 입력)
	AVFrame* filt_in = av_frame_alloc();
	if (!filt_in) return;
	filt_in->format      = AV_SAMPLE_FMT_FLTP;
	filt_in->sample_rate = m_audioSampleRate;
	filt_in->nb_samples  = outSamples;
	filt_in->pts         = (int64_t)(pts * m_audioSampleRate);
	av_channel_layout_copy(&filt_in->ch_layout, &m_outChLayout);
	if (av_frame_get_buffer(filt_in, 0) < 0) { av_frame_free(&filt_in); return; }
	for (int i = 0; i < outSamples; i++)
		for (int c = 0; c < m_audioChannels; c++)
			reinterpret_cast<float*>(filt_in->data[c])[i] = pcm[(size_t)i * m_audioChannels + c];
	av_buffersrc_add_frame_flags(m_bufSrcCtx, filt_in, AV_BUFFERSRC_FLAG_KEEP_REF);
	av_frame_free(&filt_in);

	AVFrame* filt_out = av_frame_alloc();
	if (!filt_out) return;
	while (av_buffersink_get_frame(m_bufSinkCtx, filt_out) >= 0) {
		int n = filt_out->nb_samples;
		if (filt_out->format != AV_SAMPLE_FMT_FLTP || n <= 0) {
			av_frame_unref(filt_out);
			continue;
		}
		AudioFrame af;
		af.sampleRate  = m_audioSampleRate;
		af.channels    = m_audioChannels;
		af.sampleCount = n;
		af.pts         = (filt_out->pts != AV_NOPTS_VALUE)
			? (double)filt_out->pts / m_audioSampleRate : pts;
		af.data.resize((size_t)n * m_audioChannels);
		for (int i = 0; i < n; i++)
			for (int c = 0; c < m_audioChannels; c++)
				af.data[(size_t)i * m_audioChannels + c] =
					reinterpret_cast<float*>(filt_out->data[c])[i];
		av_frame_unref(filt_out);

		// push는 블로킹될 수 있으므로 필터 뮤텍스를 놓고 수행
		flk.unlock();
		if (m_rebuildFilter.load()) break;
		m_audioQueue.push(std::move(af));
		flk.lock();
		if (m_rebuildFilter.load() || !m_filterGraph) break;
	}
	av_frame_free(&filt_out);
}
