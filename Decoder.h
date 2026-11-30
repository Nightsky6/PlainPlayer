#pragma once
#include <queue>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <string>
#include <functional>
#include <vector>
#include <memory>
#include <thread>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
#include <libavutil/opt.h>
#include <libavutil/time.h>
#include <libavutil/display.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/hdr_dynamic_metadata.h>
#include <libavutil/dovi_meta.h>
#include <libavutil/hwcontext.h>   // 하드웨어 디코딩
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
}

// 챕터 정보
// 내장 자막 트랙 정보 (메뉴 표시·자동 선택용)
struct SubtitleTrackInfo {
	int          streamIndex = -1;
	std::wstring language;      // 언어 코드 (kor, eng …). 없으면 빈 문자열
	std::wstring title;         // 트랙 제목 태그
	std::wstring codec;         // 형식 이름 (SRT, ASS, PGS …)
	bool         isText    = true;   // 텍스트 자막인지 (false = 그림 자막: PGS·VobSub·DVB)
	bool         isDefault = false;  // 파일에서 "기본" 트랙으로 표시됨
	bool         isForced  = false;  // "강제" 자막 (외국어 대사 부분만)
};

struct ChapterInfo {
	double startSec = 0.0;   // 챕터 시작 시간 (초)
	double endSec   = 0.0;   // 챕터 종료 시간 (초)
	std::wstring title;      // 챕터 제목 (UTF-8→wstring 변환)
};

struct AVFrameDeleter  { void operator()(AVFrame* f)  const { av_frame_free(&f); } };
struct AVPacketDeleter { void operator()(AVPacket* p) const { av_packet_free(&p); } };
using AVFramePtr  = std::unique_ptr<AVFrame,  AVFrameDeleter>;
using AVPacketPtr = std::unique_ptr<AVPacket, AVPacketDeleter>;

// 비디오 프레임 (YUV 그대로 — RGB 변환은 렌더러의 픽셀 셰이더가 수행)
// frame->format은 항상 NV12 / P010LE / YUV420P / YUVJ420P / YUV420P10LE 중 하나.
// 디코더 버퍼를 참조(ref)로 들고 있으므로 프레임마다 픽셀을 복사하지 않는다.
struct VideoFrame {
	AVFramePtr frame;
	int width  = 0;
	int height = 0;
	double pts = 0.0; // 초 단위
};

// 디먹서 → 디코드 스레드 사이 패킷 큐 항목
struct PacketItem {
	enum class Kind { Data, Flush, Eof };
	Kind        kind = Kind::Data;
	AVPacketPtr pkt;
	int         serial     = 0;   // 이 패킷을 읽을 때의 seek 세대
	double      seekTarget = 0.0; // Flush 항목: seek 목표 (초)
};

// 오디오 프레임 (Float32 인터리브)
struct AudioFrame {
	std::vector<float> data;   // float 샘플
	int sampleRate    = 0;
	int channels      = 0;
	int sampleCount   = 0;     // 채널당 샘플 수
	double pts        = 0.0;
};

template<typename T>
class FrameQueue {
public:
	explicit FrameQueue(size_t maxSize) : m_max(maxSize) {}

	bool push(T item) {
		std::unique_lock<std::mutex> lk(m_mutex);
		m_cv_push.wait(lk, [this] { return m_queue.size() < m_max || m_flush; });
		if (m_flush) return false;
		m_queue.push(std::move(item));
		m_cv_pop.notify_one();
		return true;
	}

	bool pop(T& item) {
		std::unique_lock<std::mutex> lk(m_mutex);
		m_cv_pop.wait(lk, [this] { return !m_queue.empty() || m_flush; });
		if (m_queue.empty()) return false;
		item = std::move(m_queue.front());
		m_queue.pop();
		m_cv_push.notify_one();
		return true;
	}

	bool tryPop(T& item) {
		std::unique_lock<std::mutex> lk(m_mutex);
		if (m_queue.empty()) return false;
		item = std::move(m_queue.front());
		m_queue.pop();
		m_cv_push.notify_one();
		return true;
	}

	void flush() {
		std::lock_guard<std::mutex> lk(m_mutex);
		m_flush = true;
		while (!m_queue.empty()) m_queue.pop();
		m_cv_push.notify_all();
		m_cv_pop.notify_all();
	}

	void reset() {
		std::lock_guard<std::mutex> lk(m_mutex);
		m_flush = false;
		while (!m_queue.empty()) m_queue.pop();
	}

	// m_flush를 건드리지 않고 큐만 비움 — push() 대기 중인 스레드를 즉시 재개
	// setSpeed() 처럼 "계속 push는 허용하되 기존 내용만 버리고 싶을 때" 사용
	void clear() {
		std::lock_guard<std::mutex> lk(m_mutex);
		while (!m_queue.empty()) m_queue.pop();
		m_cv_push.notify_all();
	}

	size_t size() {
		std::lock_guard<std::mutex> lk(m_mutex);
		return m_queue.size();
	}

	// 큐 최대 크기를 런타임에 변경 (속도 변경 시 사용)
	void setMaxSize(size_t newMax) {
		std::lock_guard<std::mutex> lk(m_mutex);
		m_max = newMax;
		m_cv_push.notify_all(); // 새 크기 기준으로 블로킹 해제
	}

private:
	std::queue<T>           m_queue;
	std::mutex              m_mutex;
	std::condition_variable m_cv_push, m_cv_pop;
	size_t                  m_max;
	bool                    m_flush = false;
};

class Decoder {
public:
	Decoder();
	~Decoder();

	bool open(const std::wstring& path);
	void close();
	void startDecoding();
	void stopDecoding();
	void seek(double seconds);

	FrameQueue<VideoFrame>& videoQueue() { return m_videoQueue; }
	FrameQueue<AudioFrame>& audioQueue() { return m_audioQueue; }

	double duration()     const { return m_duration; }
	int    videoWidth()   const { return m_videoWidth; }
	int    videoHeight()  const { return m_videoHeight; }
	int    videoRotation() const { return m_videoRotation; }
	// 스트림 수준 HDR10 정적 메타데이터 (없으면 nullptr). 프레임에 없을 때 대체값으로 사용
	const AVMasteringDisplayMetadata* streamMastering() const {
		return m_hasStreamMastering ? &m_streamMastering : nullptr;
	}
	const AVContentLightMetadata* streamContentLight() const {
		return m_hasStreamCll ? &m_streamCll : nullptr;
	}
	// 비디오가 HDR(PQ/HLG 또는 Dolby Vision 프로파일 5)인지 (스트림 정보 기준)
	bool   isHdrStream()  const {
		return m_videoCtx && (m_videoCtx->color_trc == AVCOL_TRC_SMPTE2084 ||
		                      m_videoCtx->color_trc == AVCOL_TRC_ARIB_STD_B67 ||
		                      isDoviReshapeStream());
	}
	// Dolby Vision 프로파일 (없으면 0)
	int    doviProfile()  const { return m_doviProfile; }
	// 기본 레이어가 일반 HDR10/HLG/SDR과 호환되지 않아(IPTPQc2) RPU 재구성이 꼭 필요한 스트림.
	// 프로파일 5 (호환 ID 0). 구성 레코드가 없으면 VUI의 IPT-C2 색공간으로 판단.
	bool   isDoviReshapeStream() const {
		if (m_doviProfile > 0) return m_doviCompatId == 0;
		return m_videoCtx && m_videoCtx->colorspace == AVCOL_SPC_IPT_C2;
	}
	bool   isHardwareDecoding() const { return m_useHw; }
	int    audioSampleRate() const { return m_audioSampleRate; }
	int    audioChannels()   const { return m_audioChannels; }
	bool   hasAudio()     const { return m_audioStreamIdx >= 0; }
	bool   hasVideo()     const { return m_videoStreamIdx >= 0; }
	// 모든 스트림의 디코더가 EOF까지 drain을 마쳤는지
	bool   isEOF()        const {
		return (!hasVideo() || m_videoDecEof.load()) && (!hasAudio() || m_audioDecEof.load());
	}
	// 평균 프레임 간격 (초). avg_frame_rate가 유효하지 않으면 1/30 반환
	double frameDuration() const { return m_frameDuration; }
	// 내장 자막 스트림 정보
	int    subtitleStreamCount() const { return (int)m_subtitleStreamIndices.size(); }
	const std::vector<SubtitleTrackInfo>& subtitleTracks() const { return m_subtitleTracks; }
	int    subtitleStreamIndex(int track = 0) const {
		if (track < 0 || track >= (int)m_subtitleStreamIndices.size()) return -1;
		return m_subtitleStreamIndices[track];
	}
	AVFormatContext* formatContext() const { return m_fmtCtx; }
	// 챕터 정보
	int chapterCount() const { return (int)m_chapters.size(); }
	const ChapterInfo& chapterAt(int idx) const { return m_chapters[idx]; }

	// 재생 속도에 따라 큐 크기를 조정 (디코더 스레드가 블로킹되지 않도록)
	void setVideoQueueSize(size_t n) { m_videoQueue.setMaxSize(n); }
	void setAudioQueueSize(size_t n) { m_audioQueue.setMaxSize(n); }

	// atempo 필터를 통한 오디오 time-stretch 속도 설정
	void setSpeed(double speed);

	// WASAPI fallback 등으로 출력 포맷이 바뀐 경우 리샘플러를 재초기화
	// 디코딩 스레드가 시작되기 전(Player::open() 내)에 호출해야 함
	bool reinitResamplerForOutput(int outSampleRate, int outChannels);

	// 현재 배속 재생에 사용 중인 필터 이름 반환 ("rubberband" / "scaletempo2" / "atempo" / "none")
	const char* activeTempoFilter() const { return m_activeTempoFilter; }

private:
	// 스레드 구성: 읽기(디먹스) 1 + 비디오 디코드 1 + 오디오 디코드 1.
	// 한 스트림의 출력 큐가 가득 차도 다른 스트림 디코딩이 막히지 않는다.
	void readLoop();
	void videoDecodeLoop();
	void audioDecodeLoop();
	void handleVideoFrame(AVFrame* frame, int serial);
	void handleAudioFrame(AVFrame* frame, int serial);
	bool initHwDecoder(const AVCodec* codec);
	static enum AVPixelFormat getHwFormat(
		AVCodecContext* ctx, const enum AVPixelFormat* fmts);
	bool buildAtempoGraph(double speed); // atempo 필터 그래프 구성
	void freeAtempoGraph();              // 필터 그래프 해제

	AVFormatContext*  m_fmtCtx       = nullptr;
	AVCodecContext*   m_videoCtx     = nullptr;
	AVCodecContext*   m_audioCtx     = nullptr;
	SwsContext*       m_swsCtx       = nullptr;
	AVBufferRef* m_hwDeviceCtx = nullptr;        
	AVPixelFormat     m_hwPixFmt = AV_PIX_FMT_NONE; 
	AVPixelFormat     m_swsSrcFmt = AV_PIX_FMT_NONE; 
	bool              m_useHw = false;
	SwrContext*       m_swrCtx       = nullptr;

	// atempo 필터 그래프
	AVFilterGraph*    m_filterGraph  = nullptr;
	AVFilterContext*  m_bufSrcCtx    = nullptr;
	AVFilterContext*  m_bufSinkCtx   = nullptr;
	std::atomic<double> m_speed{ 1.0 };
	std::atomic<bool>   m_rebuildFilter{ false };
	std::mutex        m_filterMutex;

	int m_videoStreamIdx = -1;
	int m_audioStreamIdx = -1;
	std::vector<int>         m_subtitleStreamIndices; // 내장 자막 스트림 인덱스 목록
	std::vector<SubtitleTrackInfo> m_subtitleTracks;   // 〃 트랙 정보 (같은 순서)
	std::vector<ChapterInfo> m_chapters;              // 챕터 목록

	double m_duration        = 0.0;
	int    m_videoWidth      = 0;
	int    m_videoHeight     = 0;
	int    m_videoRotation = 0;
	AVMasteringDisplayMetadata m_streamMastering{};
	AVContentLightMetadata     m_streamCll{};
	bool   m_hasStreamMastering = false;
	bool   m_hasStreamCll       = false;
	int    m_doviProfile        = 0;   // AV_PKT_DATA_DOVI_CONF의 dv_profile
	int    m_doviCompatId       = -1;  // dv_bl_signal_compatibility_id
	int    m_audioSampleRate = 0;
	int    m_audioChannels   = 0;
	// swr 출력(= 큐에 들어가는 PCM) 채널 레이아웃. WASAPI fallback으로 채널 수가
	// 소스와 달라질 수 있으므로 필터 그래프는 m_audioCtx->ch_layout이 아니라 이 값을 써야 함
	AVChannelLayout m_outChLayout{};
	double m_frameDuration  = 1.0 / 30.0; // open() 시 avg_frame_rate로 갱신

	FrameQueue<VideoFrame> m_videoQueue{ 8 };
	FrameQueue<AudioFrame> m_audioQueue{ 32 };
	// 패킷 큐는 프레임 큐보다 훨씬 길게 잡아, 파일의 오디오/비디오 인터리빙이
	// 고르지 않아도 읽기 스레드가 한쪽 때문에 멈추지 않게 한다.
	FrameQueue<PacketItem> m_videoPktQueue{ 150 };
	FrameQueue<PacketItem> m_audioPktQueue{ 300 };

	std::thread         m_readThread;
	std::thread         m_videoDecThread;
	std::thread         m_audioDecThread;
	std::atomic<bool>   m_running{ false };
	std::atomic<bool>   m_videoDecEof{ false };
	std::atomic<bool>   m_audioDecEof{ false };
	// seek마다 증가. 이전 세대의 패킷/프레임은 버려진다.
	std::atomic<int>    m_serial{ 0 };
	std::atomic<bool>   m_seekRequest{ false };
	double              m_seekTarget = 0.0;
	std::mutex          m_seekMutex;
	// seek 직후 목표 지점(pts) 이전 프레임은 색공간 변환/리샘플 등 출력용 가공을 건너뛰어
	// seek 체감 속도를 높인다. 음수(< 0)이면 건너뛸 대상 없음(정상 재생 중).
	std::atomic<double> m_seekSkipVideoUntil{ -1.0 };
	std::atomic<double> m_seekSkipAudioUntil{ -1.0 };
	const char*         m_activeTempoFilter = "none"; // buildAtempoGraph()에서 갱신
};
