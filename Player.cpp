#include "framework.h"
#include "Player.h"
#include <chrono>
#include <thread>
#include <algorithm>
#include <cmath>
#include <cstdio>

Player::Player() = default;
Player::~Player() { close(); }

// PQ 신호 [0,1] → nits (SMPTE ST 2084)
static double PqToNits(double e) {
	const double m1 = 0.1593017578125, m2 = 78.84375;
	const double c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
	double p = std::pow(std::max(e, 0.0), 1.0 / m2);
	return 10000.0 * std::pow(std::max(p - c1, 0.0) / (c2 - c3 * p), 1.0 / m1);
}

// Dolby Vision RPU(FFmpeg가 파싱한 AVDOVIMetadata) → 렌더러 재구성 파라미터.
// 스케일 규칙은 libplacebo pl_map_dovi_metadata와 동일:
//   피벗 / 2^bl_bit_depth, 다항식·MMR 계수 / 2^coef_log2_denom
static bool MapDoviReshape(const AVDOVIMetadata* m, DoviParams& out) {
	const AVDOVIRpuDataHeader* hdr = av_dovi_get_header(m);
	const AVDOVIDataMapping*   map = av_dovi_get_mapping(m);
	const AVDOVIColorMetadata* col = av_dovi_get_color(m);
	// 향상 레이어 잔차(FEL)가 필요한 RPU는 기본 레이어만으로 재구성할 수 없음
	if (!hdr->disable_residual_flag) return false;
	if (hdr->bl_bit_depth < 8 || hdr->bl_bit_depth > 16) return false;

	const double pivScale  = 1.0 / (double)(1 << hdr->bl_bit_depth);
	const double coefScale = std::ldexp(1.0, -(int)hdr->coef_log2_denom);
	for (int c = 0; c < 3; c++) {
		const AVDOVIReshapingCurve& cv = map->curves[c];
		DoviParams::Comp& oc = out.comp[c];
		if (cv.num_pivots < 2 || cv.num_pivots > AV_DOVI_MAX_PIECES + 1) return false;
		oc.numPivots = cv.num_pivots;
		for (int i = 0; i < cv.num_pivots; i++)
			oc.pivots[i] = (float)(cv.pivots[i] * pivScale);
		for (int i = 0; i < cv.num_pivots - 1; i++) {
			if (cv.mapping_idc[i] == AV_DOVI_MAPPING_MMR) {
				oc.method[i]   = 1;
				oc.mmrOrder[i] = std::clamp((int)cv.mmr_order[i], 1, 3);
				oc.mmrConst[i] = (float)(cv.mmr_constant[i] * coefScale);
				for (int j = 0; j < oc.mmrOrder[i]; j++)
					for (int k = 0; k < 7; k++)
						oc.mmr[i][j][k] = (float)(cv.mmr_coef[i][j][k] * coefScale);
			} else {
				oc.method[i] = 0;
				for (int k = 0; k < 3; k++)
					oc.poly[i][k] = (k <= cv.poly_order[i]) ? (float)(cv.poly_coef[i][k] * coefScale) : 0.f;
			}
		}
	}
	for (int i = 0; i < 9; i++) {
		out.nonlinear[i] = (float)av_q2d(col->ycc_to_rgb_matrix[i]);
		out.linear[i]    = (float)av_q2d(col->rgb_to_lms_matrix[i]);
	}
	for (int i = 0; i < 3; i++)
		out.nonlinearOffset[i] = (float)av_q2d(col->ycc_to_rgb_offset[i]);
	out.enabled = true;
	return true;
}

// 디코더 프레임(AVFrame 참조) → 렌더러 평면 설명
static VideoPlanes ToPlanes(const VideoFrame& vf, const Decoder& dec,
	std::atomic<float>& dynScenePeak) {
	VideoPlanes p;
	const AVFrame* f = vf.frame.get();
	if (!f) return p;
	p.width  = f->width;
	p.height = f->height;
	switch (f->format) {
	case AV_PIX_FMT_NV12:
		p.layout = VideoPlanes::Layout::NV12; break;
	case AV_PIX_FMT_P010LE:   // 10비트가 16비트 상위에 정렬 → UNORM 그대로 사용
		p.layout = VideoPlanes::Layout::NV12; p.highBitDepth = true; break;
	case AV_PIX_FMT_YUV420P10LE: // 10비트가 16비트 하위에 정렬 → 배율 보정
		p.layout = VideoPlanes::Layout::I420; p.highBitDepth = true;
		p.sampleScale = 65535.0f / 1023.0f; break;
	default:                  // YUV420P / YUVJ420P
		p.layout = VideoPlanes::Layout::I420; break;
	}
	for (int i = 0; i < 3; i++) { p.data[i] = f->data[i]; p.pitch[i] = f->linesize[i]; }

	switch (f->colorspace) {
	case AVCOL_SPC_BT470BG:
	case AVCOL_SPC_SMPTE170M:
	case AVCOL_SPC_FCC:
		p.matrix = 601; break;
	case AVCOL_SPC_BT2020_NCL:
	case AVCOL_SPC_BT2020_CL:
		p.matrix = 2020; break;
	case AVCOL_SPC_BT709:
		p.matrix = 709; break;
	default: // 미지정: 관례상 HD 이상은 BT.709, SD는 BT.601
		p.matrix = (f->height >= 720) ? 709 : 601; break;
	}
	p.fullRange = (f->color_range == AVCOL_RANGE_JPEG) || (f->format == AV_PIX_FMT_YUVJ420P);

	// HDR 전달 특성 → 셰이더에서 SDR로 톤매핑
	if (f->color_trc == AVCOL_TRC_SMPTE2084)
		p.transfer = VideoPlanes::Transfer::PQ;
	else if (f->color_trc == AVCOL_TRC_ARIB_STD_B67)
		p.transfer = VideoPlanes::Transfer::HLG;

	// ── Dolby Vision RPU (FFmpeg가 프레임마다 AVDOVIMetadata로 붙여 줌) ──
	const AVDOVIMetadata* dovi = nullptr;
	if (auto* sd = av_frame_get_side_data(f, AV_FRAME_DATA_DOVI_METADATA))
		dovi = reinterpret_cast<const AVDOVIMetadata*>(sd->data);
	double doviSourceMaxNits = 0.0;
	if (dovi) {
		const AVDOVIColorMetadata* col = av_dovi_get_color(dovi);
		if (col->source_max_pq > 0) doviSourceMaxNits = PqToNits(col->source_max_pq / 4095.0);
	}
	// 프로파일 5: 기본 레이어가 IPTPQc2라 재구성 없이는 색이 초록·보라로 틀어짐
	if (dovi && dec.isDoviReshapeStream() && MapDoviReshape(dovi, p.dovi)) {
		p.transfer        = VideoPlanes::Transfer::PQ; // 재구성 결과는 BT.2020 PQ
		p.bt2020Primaries = true;
		// 재구성 곡선은 "BL 값 / 2^비트깊이" 기준 → 샘플 정규화를 그에 맞춤
		switch (f->format) {
		case AV_PIX_FMT_P010LE:      p.sampleScale *= 65535.0f / 65536.0f; break; // v·64/65535 → v/1024
		case AV_PIX_FMT_YUV420P10LE: p.sampleScale *= 1023.0f / 1024.0f;   break; // v/1023 → v/1024
		default:                     p.sampleScale *= 255.0f / 256.0f;     break; // 8비트
		}
	}

	if (p.transfer != VideoPlanes::Transfer::SDR) {
		p.bt2020Primaries = (f->color_primaries == AVCOL_PRI_BT2020) ||
		                    (f->color_primaries == AVCOL_PRI_UNSPECIFIED); // HDR은 사실상 항상 BT.2020
		// HDR10 정적 메타데이터: 프레임 side data 우선, 없으면 스트림 정보
		const AVMasteringDisplayMetadata* mdm = nullptr;
		const AVContentLightMetadata*     cll = nullptr;
		if (auto* sd = av_frame_get_side_data(f, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA))
			mdm = reinterpret_cast<const AVMasteringDisplayMetadata*>(sd->data);
		if (auto* sd = av_frame_get_side_data(f, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL))
			cll = reinterpret_cast<const AVContentLightMetadata*>(sd->data);
		if (!mdm) mdm = dec.streamMastering();
		if (!cll) cll = dec.streamContentLight();

		HdrMetadata& hm = p.hdrMeta;
		if (mdm && mdm->has_primaries) {
			hm.hasMastering = true;
			for (int i = 0; i < 3; i++)          // FFmpeg 순서: R, G, B
				for (int j = 0; j < 2; j++)
					hm.primaries[i][j] = (float)av_q2d(mdm->display_primaries[i][j]);
			hm.whitePoint[0] = (float)av_q2d(mdm->white_point[0]);
			hm.whitePoint[1] = (float)av_q2d(mdm->white_point[1]);
		}
		if (mdm && mdm->has_luminance) {
			if (mdm->max_luminance.den > 0) hm.maxLuminance = (float)av_q2d(mdm->max_luminance);
			if (mdm->min_luminance.den > 0) hm.minLuminance = (float)av_q2d(mdm->min_luminance);
		}
		if (cll) {
			hm.maxCll  = (float)cll->MaxCLL;
			hm.maxFall = (float)cll->MaxFALL;
		}

		// 톤매핑 기준 최대 밝기: MaxCLL → 마스터링 최대값 → 기본 1000nits
		double peak = 0.0;
		if (p.transfer == VideoPlanes::Transfer::HLG) {
			peak = 1000.0; // HLG는 BT.2100 공칭 1000nits 디스플레이 기준
		} else {
			if (hm.maxCll > 0.f)              peak = hm.maxCll;
			else if (hm.maxLuminance > 0.f)   peak = hm.maxLuminance;
			else if (doviSourceMaxNits > 0.0) peak = doviSourceMaxNits; // DV 마스터링 최대 밝기
			else                              peak = 1000.0;
		}
		// 잘못된 메타데이터(0, 50nits 등)로 화면이 과하게 밝아지거나 어두워지지 않도록 제한
		p.staticPeakNits = (float)std::clamp(peak, 400.0, 10000.0);
		p.peakNits       = p.staticPeakNits;

		// ── 장면별 동적 메타데이터 (HDR10+ / Dolby Vision L1) ──
		// 장면의 실제 최대 밝기를 톤매핑 기준으로 써서, 어두운 장면은
		// 영상 전체 MaxCLL 때문에 불필요하게 압축되지 않게 한다. (PQ 전용)
		// 장면 전환(1.5배 이상 변화)이면 즉시 반영, 같은 장면 안의
		// 작은 변동은 프레임당 10%씩 따라가 밝기 깜빡임을 막는다.
		auto updateScenePeak = [&](double sceneMax, const char* source) {
			const float target = (float)std::clamp(sceneMax, 100.0, 10000.0);
			const float prev   = dynScenePeak.load();
			const bool sceneCut = prev <= 0.f || target > prev * 1.5f || target < prev / 1.5f;
			const float next = sceneCut ? target : prev + (target - prev) * 0.1f;
			dynScenePeak.store(next);
			if (sceneCut) {
				char msg[128];
				snprintf(msg, sizeof(msg), "[Player] %s scene peak %.0f nits (pts %.3f)\n",
					source, next, vf.pts);
				OutputDebugStringA(msg);
			}
		};

		if (p.transfer == VideoPlanes::Transfer::PQ) {
			if (auto* sd = av_frame_get_side_data(f, AV_FRAME_DATA_DYNAMIC_HDR_PLUS)) {
				auto* d = reinterpret_cast<const AVDynamicHDRPlus*>(sd->data);
				if (d->num_windows >= 1) {
					// 창 0 = 화면 전체. maxscl은 R/G/B별 최대값, 1.0 = 10000nits
					const AVHDRPlusColorTransformParams& w = d->params[0];
					double sceneMax = 0.0;
					for (int i = 0; i < 3; i++)
						if (w.maxscl[i].den > 0)
							sceneMax = std::max(sceneMax, 10000.0 * av_q2d(w.maxscl[i]));
					if (sceneMax > 0.0) updateScenePeak(sceneMax, "HDR10+");
				}
			}
			// Dolby Vision L1: 프레임(장면)별 최대 밝기 (12비트 PQ 코드). HDR10+보다 우선.
			if (dovi) {
				if (const AVDOVIDmData* dm = av_dovi_find_level(dovi, 1)) {
					if (dm->l1.max_pq > 0)
						updateScenePeak(PqToNits(dm->l1.max_pq / 4095.0), "DV L1");
				}
			}
			// 이 프레임에 동적 메타데이터가 없어도 같은 스트림에서 받은 마지막 장면 값을 유지
			const float dyn = dynScenePeak.load();
			if (dyn > 0.f) p.peakNits = dyn;
		}
	}
	return p;
}

bool Player::open(const std::wstring& filePath, HWND videoHwnd) {
	close();
	m_videoHwnd = videoHwnd;

	if (!m_decoder.open(filePath)) return false;

	RECT rc{}; GetClientRect(videoHwnd, &rc);
	int w = rc.right  - rc.left;
	int h = rc.bottom - rc.top;
	if (w <= 0) w = m_decoder.videoWidth();
	if (h <= 0) h = m_decoder.videoHeight();

	if (!m_renderer.init(videoHwnd, w, h, m_decoder.isHdrStream())) return false;
	m_renderer.setRotation(m_decoder.videoRotation());

	m_audioReady = false;
	if (m_decoder.hasAudio()) {
		m_audioReady = m_audio.init(m_decoder.audioSampleRate(), m_decoder.audioChannels());
		// WASAPI fallback: 실제 초기화된 포맷이 decoder 포맷과 다르면 리샘플러 재구성
		if (m_audioReady) {
			int actualRate = m_audio.actualSampleRate();
			int actualCh   = m_audio.actualChannels();
			if (actualRate != m_decoder.audioSampleRate() ||
				actualCh   != m_decoder.audioChannels()) {
				m_decoder.reinitResamplerForOutput(actualRate, actualCh);
			}
		}
		// 오디오 초기화 실패해도 영상 재생은 계속 진행
	}

	// 이전 파일의 seek 목표가 남아 새 파일 앞부분이 잘려나가지 않도록 초기화
	m_seekTarget.store(0.0);
	m_audioTrimTarget.store(0.0);
	m_dynScenePeak.store(0.f);   // 이전 파일의 HDR10+ 장면 값이 남지 않도록
	m_holdAudio.store(false);

	m_decoder.startDecoding();
	if (m_decoder.hasAudio()) startAudioFeed(); // 오디오 장치가 없어도 큐는 비워야 디코더가 막히지 않음
	m_state = PlayerState::Paused;
	m_needPrebuffer = true;

	m_frameDuration = m_decoder.frameDuration();
	m_callbacksEnabled.store(true); // 콜백 활성화

	// open() 시점에 소프트웨어 클럭 기준점을 초기화
	// play() 첫 호출 전까지 position()이 0을 반환하도록 보장
	m_videoClock.store(0.0);
	m_videoClockBasePos.store(0.0);
	m_videoClockBaseNs.store(std::chrono::steady_clock::now().time_since_epoch().count());
	m_clockSyncPending.store(true); // 첫 재생 시 오디오 클럭을 첫 프레임 PTS에 맞춤

	return true;
}

void Player::close() {
	// stop() 이전에 콜백을 비활성화 — videoLoop의 onFinished가
	// close() 도중 또는 이후에 실행되어 이미 해제된 리소스를 건드리는 것을 방지
	m_callbacksEnabled.store(false);
	stop();
	m_decoder.close();
	m_audio.shutdown();
	m_audioReady = false;
	m_state = PlayerState::Idle;
	m_speed.store(1.0);
	m_needPrebuffer.store(false);
}

void Player::play() {
	if (m_state == PlayerState::Idle) return;

	// 정지 또는 종료 후 재생 시 디코더를 재시작
	if (m_state == PlayerState::Stopped || m_state == PlayerState::Finished) {
		// 이전 videoLoop 스레드가 아직 스레드를 보유할 수 있으므로 먼저 정리
		m_videoRunning = false;
		if (m_videoThread.joinable()) m_videoThread.join();
		stopAudioFeed();
		m_decoder.stopDecoding(); // 디코더 스레드가 남아 있으면 정리 (중복 호출 안전)
		m_decoder.startDecoding();
		if (m_decoder.hasAudio()) startAudioFeed();
	}

	m_state = PlayerState::Playing;
	// needPrebuffer 상태면 videoLoop의 프리버퍼 완료 후 audio.play() 호출
	// → WASAPI 시작 전에 링 버퍼를 채워 무음 프레임이 padding을 부풀리지 않도록 함
	// seek 직후(m_holdAudio)면 영상 첫 프레임이 준비된 뒤 videoLoop가 소리를 시작한다
	if (!m_needPrebuffer && !m_holdAudio) {
		m_audio.play();
	}

	if (!m_videoRunning) {
		m_videoRunning = true;
		m_videoThread = std::thread(&Player::videoLoop, this);
	}
}

void Player::pause() {
	if (m_state != PlayerState::Playing) return;
	m_state = PlayerState::Paused;
	m_audio.pause();
}

void Player::stop() {
	m_state = PlayerState::Stopped;
	m_videoRunning = false;
	m_holdAudio.store(false);
	m_audio.pause();
	stopAudioFeed();
	m_decoder.stopDecoding();
	if (m_videoThread.joinable()) m_videoThread.join();
	m_renderer.hideHdrSurface();
}

void Player::startAudioFeed() {
	stopAudioFeed();
	m_audioFeedRunning = true;
	m_audioFeedThread = std::thread(&Player::audioFeedLoop, this);
}

void Player::stopAudioFeed() {
	if (!m_audioFeedThread.joinable()) return;
	m_audioFeedRunning = false;
	m_audio.flushBuffers();             // feedSamples() 대기 해제
	m_decoder.audioQueue().flush();     // audioQueue().pop() 대기 해제
	m_audioFeedThread.join();
}

void Player::audioFeedLoop() {
	while (m_audioFeedRunning) {
		// flush 세대 번호는 반드시 pop *이전에* 읽는다.
		// seek가 [디코더 큐 flush → 오디오 flush] 순서로 진행되므로, 큐에서 꺼낸
		// stale 프레임은 항상 이전 세대 번호를 갖게 되어 feedSamples()에서 버려진다.
		uint64_t gen = m_audio.flushGeneration();
		AudioFrame af;
		if (!m_decoder.audioQueue().pop(af)) {
			// 큐가 flush 상태(seek 처리 중/정지) → 디코더가 reset할 때까지 잠깐 대기
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
			continue;
		}
		if (!m_audioFeedRunning) break;
		if (af.sampleCount <= 0 || af.sampleRate <= 0) continue;

		// seek 목표 이전 오디오는 버리고, 목표를 걸치는 프레임은 앞부분을 잘라낸다
		double trim = m_audioTrimTarget.load();
		double frameEnd = af.pts + (double)af.sampleCount / af.sampleRate;
		if (frameEnd <= trim) continue;
		int startSample = 0;
		if (af.pts < trim && m_speed.load() == 1.0) {
			startSample = (int)((trim - af.pts) * af.sampleRate + 0.5);
			startSample = std::max(0, std::min(startSample, af.sampleCount));
		}
		int count = af.sampleCount - startSample;
		if (count <= 0) continue;
		m_audio.feedSamples(af.data.data() + (size_t)startSample * af.channels, count,
			af.pts + (double)startSample / af.sampleRate, gen);
	}
}

void Player::seek(double seconds) {
	seconds = std::max(0.0, std::min(seconds, m_decoder.duration()));
	m_seekTarget.store(seconds);
	m_audioTrimTarget.store(seconds);
	m_seekPending = true;
	m_clockSyncPending.store(false);
	// 순서 중요: 디코더 큐를 먼저 비운 뒤 오디오를 flush해야
	// 피더 스레드가 이미 꺼낸 stale 프레임이 링버퍼에 들어가지 않는다.
	m_decoder.seek(seconds);
	if (m_audioReady) {
		// 영상 첫 프레임이 준비될 때까지 소리를 멈춰 둔다 (videoLoop의 프리버퍼 완료 시 재개)
		m_holdAudio.store(true);
		m_audio.pause();
		m_audio.flushBuffers();        // 링버퍼 + 장치 버퍼 비움 (멈춘 상태라 재시작하지 않음)
		m_audio.resetClockTo(seconds); // 새 데이터가 나갈 때까지 클럭을 목표 위치에 고정
	}
	m_videoClock.store(seconds);
	m_videoClockBasePos.store(seconds);
	m_videoClockBaseNs.store(std::chrono::steady_clock::now().time_since_epoch().count());
	// videoLoop에 빠른 재개 요청 (비디오 1프레임 + 오디오 소량만 확보 후 재개)
	if (m_videoRunning)
		m_seekFastPrebuffer.store(true);
	else
		m_needPrebuffer = true; // open() 직후 아직 videoLoop 미실행
}

void Player::stepForward() {
	if (m_state != PlayerState::Paused) return;

	// videoQueue에서 다음 프레임 1장을 꺼내 렌더링
	VideoFrame vf;
	// 최대 ~0.5초치 프레임을 탐색해 seekTarget 이후 첫 프레임을 표시
	constexpr int kMaxTry = 30;
	for (int i = 0; i < kMaxTry; i++) {
		if (!m_decoder.videoQueue().tryPop(vf)) break;
		if (vf.pts >= m_seekTarget.load() - 0.001) {
			m_renderer.renderFrame(ToPlanes(vf, m_decoder, m_dynScenePeak));
			m_renderer.present();
			double newPts = vf.pts + m_frameDuration * 0.5; // 다음 seek 기준
			m_videoClock.store(vf.pts);
			m_videoClockBasePos.store(vf.pts);
			m_videoClockBaseNs.store(std::chrono::steady_clock::now().time_since_epoch().count());
			m_seekTarget.store(newPts);
			if (m_audioReady) m_audio.setAudioClock(vf.pts);
			if (onProgress) onProgress(vf.pts, m_decoder.duration());
			return;
		}
	}
}

void Player::stepBackward() {
	if (m_state != PlayerState::Paused) return;

	// 현재 위치에서 정확히 2프레임 앞으로 seek → 디코더가 1프레임 이전 위치로 이동
	double target = std::max(0.0, m_seekTarget.load() - m_frameDuration * 2.0);
	m_seekTarget.store(target);
	m_audioTrimTarget.store(target);
	m_seekPending = false; // videoLoop의 seekPending 렌더링과 충돌 방지
	m_decoder.seek(target);  // 디코더 큐 먼저 (seek()와 같은 순서)
	if (m_audioReady) {
		m_audio.flushBuffers();
		m_audio.setAudioClock(target);
	}
	m_videoClock.store(target);
	m_videoClockBasePos.store(target);
	m_videoClockBaseNs.store(std::chrono::steady_clock::now().time_since_epoch().count());

	// 디코더가 프레임을 채울 때까지 대기 후 1장 렌더링
	VideoFrame vf;
	constexpr int kMaxWaitMs = 300;
	constexpr int kStepMs    = 5;
	for (int waited = 0; waited < kMaxWaitMs; waited += kStepMs) {
		if (m_decoder.videoQueue().tryPop(vf)) {
			m_renderer.renderFrame(ToPlanes(vf, m_decoder, m_dynScenePeak));
			m_renderer.present();
			m_videoClock.store(vf.pts);
			m_videoClockBasePos.store(vf.pts);
			m_videoClockBaseNs.store(std::chrono::steady_clock::now().time_since_epoch().count());
			m_seekTarget.store(vf.pts + m_frameDuration * 0.5);
			if (m_audioReady) m_audio.setAudioClock(vf.pts);
			if (onProgress) onProgress(vf.pts, m_decoder.duration());
			return;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(kStepMs));
	}
}

double Player::position() const {
	if (m_audioReady && m_speed.load() == 1.0)
		return m_audio.getAudioClock();
	return m_videoClock.load();
}

void Player::setSpeed(double speed) {
	speed = std::max(0.25, std::min(speed, 4.0));
	// 같은 속도면 아무것도 하지 않음. (파일을 열 때 UI가 setSpeed(1.0)을 호출하는데,
	// 이때 버퍼를 비우면 이미 디코딩된 오디오가 버려져 시작 부분이 건너뛰어졌다.)
	if (speed == m_speed.load()) return;

	double curPos = position(); // 현재 위치 (변경 전 클럭 기준)
	m_speed.store(speed);
	m_videoClockBasePos.store(curPos);
	m_videoClockBaseNs.store(std::chrono::steady_clock::now().time_since_epoch().count());
	m_videoClock.store(curPos);

	m_decoder.setSpeed(speed); // tempo 필터 재구성 요청

	// 속도에 따라 큐 크기 조정
	size_t vqSize, aqSize;
	if      (speed >= 2.0) { vqSize = 32; aqSize = 64; }
	else if (speed >= 1.5) { vqSize = 20; aqSize = 48; }
	else if (speed >= 1.0) { vqSize =  8; aqSize = 32; }
	else if (speed >= 0.5) { vqSize =  6; aqSize = 24; }
	else                   { vqSize =  4; aqSize = 16; }
	m_decoder.setVideoQueueSize(vqSize);
	m_decoder.setAudioQueueSize(aqSize);

	// 이미 버퍼에 있는 오디오(링버퍼 최대 1초 + 큐)는 이전 속도로 처리된 것이다.
	// 그냥 버리면 그만큼 위치가 앞으로 뛰므로, 현재 위치로 seek해
	// 새 속도로 다시 디코딩한다. (짧은 재버퍼링만 생기고 위치는 유지됨)
	if (m_state != PlayerState::Idle)
		seek(curPos);
}

void Player::videoLoop() {
	using namespace std::chrono;

	bool useAudio = m_audioReady;

	double prevSpd = m_speed.load();
	bool   prevUseAudioClock = useAudio && (prevSpd == 1.0);
	int    consecutiveDrops  = 0;
	auto   lastRefresh       = steady_clock::now();

	while (m_videoRunning) {
		// ── seek 후 빠른 재개 ─────────────────────────────────────────────
		// WASAPI 유지 상태에서 비디오 1프레임 + 오디오 소량만 확보하면 즉시 재개
		if (m_seekFastPrebuffer.exchange(false)) {
			constexpr int    kMinVideoFrames = 1;
			constexpr double kMinAudioSec    = 0.04;
			constexpr int    kMaxWaitMs      = 2000; // 키프레임 간격이 긴 파일 대비
			constexpr int    kStepMs         = 4;
			for (int waited = 0; waited < kMaxWaitMs && m_videoRunning; waited += kStepMs) {
				bool vReady = m_decoder.videoQueue().size() >= kMinVideoFrames;
				bool aReady = !m_audioReady || m_audio.bufferedSeconds() >= kMinAudioSec;
				if (vReady && aReady) break;
				std::this_thread::sleep_for(milliseconds(kStepMs));
			}
			// 오디오 트리밍은 audioFeedLoop가 하고, 오디오 클럭은 공급된 데이터의
			// pts를 따라가므로 여기서 다시 맞추지 않는다 (맞추면 오히려 오프셋이 생김).
			double target = m_seekTarget.load();
			m_videoClockBasePos.store(target);
			m_videoClockBaseNs.store(steady_clock::now().time_since_epoch().count());
			m_videoClock.store(target);
			// 영상 클럭을 맞춘 바로 이 시점에 소리도 시작 → 둘이 같은 위치에서 출발
			if (m_holdAudio.exchange(false) && m_audioReady && m_state == PlayerState::Playing)
				m_audio.play();
			consecutiveDrops = 0;
			if (m_callbacksEnabled.load() && onPrebufferDone) onPrebufferDone();
		}

		// 재생 시작·seek 후 프리버퍼: 큐가 충분히 찰 때까지 대기 후 오디오 시작
		if (m_needPrebuffer.exchange(false)) {
			constexpr int    kMinVideoFrames = 8;
			constexpr double kMinAudioSec    = 0.2;
			constexpr int    kMaxWaitMs      = 600;
			constexpr int    kStepMs         = 5;
			if (m_audioReady) m_audio.pause();
			// 일시정지 중에도 audioFeedLoop가 링버퍼를 채우므로 링버퍼 양으로 판단
			for (int waited = 0; waited < kMaxWaitMs && m_videoRunning; waited += kStepMs) {
				bool vReady = m_decoder.videoQueue().size() >= kMinVideoFrames;
				bool aReady = !m_audioReady || m_audio.bufferedSeconds() >= kMinAudioSec;
				if (vReady && aReady) break;
				std::this_thread::sleep_for(milliseconds(kStepMs));
			}
			if (m_audioReady) {
				double target = m_seekTarget.load();
				m_clockSyncPending.store(false);
				// 장치에 아직 데이터가 없는 상태이므로 첫 샘플이 나갈 때까지만 target에 고정되고,
				// 이후엔 데이터 pts를 따라간다.
				m_audio.setAudioClock(target);
				m_videoClockBasePos.store(target);
				m_videoClockBaseNs.store(steady_clock::now().time_since_epoch().count());
				m_videoClock.store(target);
				m_holdAudio.store(false);
				if (m_state == PlayerState::Playing) m_audio.play();
			}
			consecutiveDrops = 0;
			if (m_callbacksEnabled.load() && onPrebufferDone) onPrebufferDone();
		}

		double spd = m_speed.load();
		// speed == 1.0이면 오디오 클럭 기반, 그 외 소프트웨어 클럭 기반
		// rubberband 출력 샘플 수가 줄어 오디오 클럭은 1배속으로만 진행하므로
		// speed != 1.0에서 오디오 클럭을 직접 쓰면 비디오가 앞뒤로 흔들림
		bool useAudioClock = useAudio && (spd == 1.0);

		// 비디오 스레드에서 속도·클럭 모드 변화를 감지해 기준점 재앵커링
		// → setSpeed()(UI 스레드)와 videoLoop() 사이의 시간 차로 인한 AV 오프셋 제거
		if (spd != prevSpd || useAudioClock != prevUseAudioClock) {
			double curClock = m_videoClock.load();
			m_videoClockBasePos.store(curClock);
			m_videoClockBaseNs.store(steady_clock::now().time_since_epoch().count());
			prevSpd           = spd;
			prevUseAudioClock = useAudioClock;
		}

		if (m_state == PlayerState::Paused) {
			if (!useAudioClock) {
				// 소프트웨어 클럭 기준점 유지 (오디오 없음 또는 speed != 1.0)
				m_videoClockBasePos.store(m_videoClock.load());
				m_videoClockBaseNs.store(steady_clock::now().time_since_epoch().count());
			}

			// seek 후 paused 상태에서 목표 위치의 프레임 한 장 표시
			if (m_seekPending) {
				VideoFrame vf;
				double target = m_seekTarget.load();
				bool got = false;
				for (int i = 0; i < 60; ++i) {
					if (!m_decoder.videoQueue().tryPop(vf)) break;
					if (vf.pts >= target - 0.001) { got = true; break; } // 목표 이전 프레임 드랍
				}
				if (got) {
					m_renderer.renderFrame(ToPlanes(vf, m_decoder, m_dynScenePeak));
					m_renderer.present();
					m_videoClock.store(vf.pts);
					if (m_callbacksEnabled.load() && onProgress)
						onProgress(vf.pts, m_decoder.duration());
					m_seekPending = false;
				}
			}

			std::this_thread::sleep_for(milliseconds(10));
			continue;
		}

		// 오디오 공급은 audioFeedLoop 전담
		double seekTarget = m_seekTarget.load();

		// 비디오 프레임 꺼내기
		VideoFrame vf;
		if (!m_decoder.videoQueue().tryPop(vf)) {
			if (m_decoder.isEOF() &&
				m_decoder.videoQueue().size() == 0 &&
				m_decoder.audioQueue().size() == 0)
			{
				m_state = PlayerState::Finished;
				m_videoRunning = false;
				if (m_callbacksEnabled.load() && onFinished) onFinished();
				break;
			}
			// 큐 비어있는 동안 마지막 프레임 재표시 — 배속 전환·버퍼링 중
			// 표시를 건너뛰면 GDI 오버레이(컨트롤바) 갱신 시 깜빡임 발생.
			// 예전엔 1ms마다 vsync 대기 Present(1)를 불러 스레드가 매번 최대 16ms씩
			// 묶였다. 이제 ~60Hz로 제한하고 vsync를 기다리지 않는 refresh()를 쓴다.
			auto nowTp = steady_clock::now();
			if (nowTp - lastRefresh >= milliseconds(16)) {
				m_renderer.refresh();
				lastRefresh = nowTp;
			}
			std::this_thread::sleep_for(milliseconds(1));
			continue;
		}

		// seek 목표 이전 비디오 프레임 드랍
		if (vf.pts < seekTarget - 0.001)
			continue;

		// A/V 동기화
		double clock;
		if (useAudioClock) {
			// speed 전환 또는 seek 직후 딱 한 번만 오디오 클럭을 현재 PTS로 맞춤
			if (m_clockSyncPending.exchange(false)) {
				m_audio.setAudioClock(vf.pts);
				m_seekTarget.store(vf.pts);
			}
			clock = m_audio.getAudioClock();
			// 오디오 클럭 이상값 보호: 음수이거나 현재 PTS보다 2초 이상 앞서면 무시
			double dur = m_decoder.duration();
			if (clock < 0.0 || clock > dur + 1.0 || clock > vf.pts + 2.0)
				clock = vf.pts;
			m_videoClock.store(clock);
		} else {
			// 소프트웨어 클럭 기반 (speed != 1.0 또는 오디오 없음)
			int64_t baseNs = m_videoClockBaseNs.load();
			auto elapsed = steady_clock::now() - steady_clock::time_point(std::chrono::nanoseconds(baseNs));
			double secs = duration_cast<std::chrono::duration<double>>(elapsed).count();
			clock = m_videoClockBasePos.load() + secs * spd;
			m_videoClock.store(clock);
		}

		double diff = vf.pts - clock;

		if (diff > 0.0005) {
			double waitSec = diff / spd;
			auto waitStart = steady_clock::now();
			while (waitSec > 0.0 && m_videoRunning && m_state != PlayerState::Paused) {
				// 500ms 초과 시 강제 탈출 (오디오 클럭 공백 방지)
				if (duration_cast<milliseconds>(steady_clock::now() - waitStart).count() > 500)
					break;
				// 남은 대기가 2ms 이하면 busy-wait (sleep 오버헤드 방지)
				if (waitSec < 0.002) {
					std::this_thread::yield();
				} else {
					// 남은 시간의 절반 or 최대 2ms 단위로 쪼개어 sleep
					// → 프레임 간격(~33ms)보다 훨씬 짧게 유지해 오버슛 방지
					double chunk = std::min(waitSec * 0.5, 0.002);
					std::this_thread::sleep_for(std::chrono::duration<double>(chunk));
				}
				spd = m_speed.load();
				useAudioClock = useAudio && (spd == 1.0);
				if (useAudioClock) {
					clock = m_audio.getAudioClock();
				} else {
					int64_t baseNs = m_videoClockBaseNs.load();
					auto elapsed = steady_clock::now() - steady_clock::time_point(std::chrono::nanoseconds(baseNs));
					double secs = duration_cast<std::chrono::duration<double>>(elapsed).count();
					clock = m_videoClockBasePos.load() + secs * spd;
				}
				m_videoClock.store(clock);
				if (vf.pts - clock <= 0.0005) break;
				waitSec = (vf.pts - clock) / spd;
			}
		} else {
			// 늦은 프레임 버리기
			// · 1배속 이하: 배속 비례 150ms(최대 0.5초)까지는 그대로 그려 따라잡는다
			//   (잠깐 늦은 것만으로 프레임을 버리면 오히려 끊겨 보임)
			// · 1배속 초과: 초당 프레임이 화면 주사율을 넘을 수 있다 (예: 60fps × 4배 = 240장/초,
			//   화면은 60장/초). 모든 프레임을 그리면 Present의 vsync 대기로 영상이 소리보다
			//   계속 뒤처지므로, 다음 프레임의 표시 시각이 이미 지났으면(한 프레임 이상 늦음) 버린다.
			const double dropAfter = (spd > 1.0 + 1e-6) ? m_frameDuration
			                                            : std::min(0.150 * spd, 0.500);
			// 연속으로 너무 많이 버리면 화면이 멈춰 보이므로 가끔은 강제로 그린다
			// (배속이 높을수록 정상적으로 버려야 하는 프레임 수가 늘어나므로 한도도 비례)
			const int maxDrops = std::max(3, (int)std::ceil(spd * 4.0));
			if (diff < -dropAfter && consecutiveDrops < maxDrops) {
				consecutiveDrops++;
				continue;
			}
		}

		m_renderer.renderFrame(ToPlanes(vf, m_decoder, m_dynScenePeak));
		m_renderer.present();
		consecutiveDrops = 0;

		if (m_callbacksEnabled.load() && onProgress)
			onProgress(clock, m_decoder.duration());
	}
}
