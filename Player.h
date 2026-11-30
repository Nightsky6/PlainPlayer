#pragma once
#include "Decoder.h"
#include "VideoRenderer.h"
#include "AudioPlayer.h"
#include "SubtitleParser.h"
#include <windows.h>
#include <thread>
#include <atomic>
#include <chrono>
#include <functional>
#include <string>

enum class PlayerState {
	Idle,
	Playing,
	Paused,
	Stopped,
	Finished
};

class Player {
public:
	Player();
	~Player();

	bool open(const std::wstring& filePath, HWND videoHwnd);
	void close();

	void play();
	void pause();
	void stop();
	void seek(double seconds);
	void stepForward();   // 다음 프레임으로 이동 (일시정지 중)
	void stepBackward();  // 이전 프레임으로 이동 (일시정지 중)

	double  position()  const;        // 현재 재생 위치 (초)
	double  duration()  const { return m_decoder.duration(); }
	PlayerState state() const { return m_state.load(); }

	int  videoWidth()  const { return m_decoder.videoWidth(); }
	int  videoHeight() const { return m_decoder.videoHeight(); }

	void setVolume(double v) { m_audio.setVolume(v); }
	double volume()   const  { return m_audio.volume(); }

	void   setSpeed(double speed);  // 재생 속도 (0.5 ~ 2.0)
	double speed()    const  { return m_speed.load(); }

	void resizeRenderer(int w, int h) { m_renderer.resize(w, h); }
	// HDR 모니터에 HDR 그대로 출력 중인지 (UI는 이때 컨트롤바를 레이어드 창으로 전환해야 함)
	bool isHdrOutput() const { return m_renderer.isHdrOutput(); }
	// 모니터 이동·Windows HDR 설정 변경 시 호출(UI 스레드). 출력 모드가 바뀌면 true
	bool updateOutputMode() { return m_renderer.updateOutputMode(); }
	bool captureFrame(std::vector<uint8_t>& outRgba, int& outW, int& outH) {
		return m_renderer.captureFrame(outRgba, outW, outH);
	}

	// 내장 자막 스트림 정보
	int subtitleStreamCount() const { return m_decoder.subtitleStreamCount(); }
	// 내장 자막 스트림을 디코딩해 반환 (open() 이후, play() 이전에 호출 권장)
	std::vector<SubtitleEntry> extractEmbeddedSubtitles(int track = 0) const {
		return ParseEmbedded(m_decoder.formatContext(), m_decoder.subtitleStreamIndex(track));
	}
	// 챕터 정보
	int chapterCount() const { return m_decoder.chapterCount(); }
	const ChapterInfo& chapterAt(int idx) const { return m_decoder.chapterAt(idx); }

	// 프레임이 그려질 때마다 호출 (UI 업데이트용)
	std::function<void(double pos, double dur)> onProgress;
	std::function<void()> onFinished;
	std::function<void()> onPrebufferDone;

	bool isPrebuffering() const { return m_needPrebuffer.load(); }

	// close() 시 콜백이 해제된 리소스를 터치하지 못하도록 차단
	std::atomic<bool> m_callbacksEnabled{ false };

private:
	void videoLoop();
	// 디코더 오디오 큐 → AudioPlayer 링버퍼 공급 전용 스레드.
	// 비디오 스레드의 프레임 대기/Present와 서로 발목을 잡지 않도록 분리.
	void audioFeedLoop();
	void startAudioFeed();
	void stopAudioFeed();

	Decoder       m_decoder;
	VideoRenderer m_renderer;
	AudioPlayer   m_audio;

	HWND m_videoHwnd = nullptr;

	std::thread        m_videoThread;
	std::atomic<bool>  m_videoRunning{ false };
	std::atomic<PlayerState> m_state{ PlayerState::Idle };

	std::thread        m_audioFeedThread;
	std::atomic<bool>  m_audioFeedRunning{ false };
	// 이 시각 이전의 오디오는 버리고, 걸치는 프레임은 앞부분을 잘라 공급 (seek 정확도)
	std::atomic<double> m_audioTrimTarget{ 0.0 };

	double m_startPts = 0.0; // 탐색 후 시작 PTS

	bool m_audioReady    = false; // AudioPlayer::init() 성공 여부
	std::atomic<bool> m_needPrebuffer{ false }; // open() 후 최초 재생 프리버퍼
	std::atomic<bool> m_seekFastPrebuffer{ false };    // seek 후 빠른 재개 (WASAPI 유지)
	// seek(배속 변경 포함) 후 영상 첫 프레임이 준비될 때까지 소리를 멈춰 둠.
	// 오디오는 금방 디코딩되지만 영상은 앞 키프레임부터 디코딩해야 해서 늦게 준비된다.
	// 소리를 먼저 내보내면 배속 중(영상이 소프트웨어 클럭을 따름)에 그만큼 싱크가 어긋난다.
	std::atomic<bool> m_holdAudio{ false };

	std::atomic<bool> m_seekPending{ false };
	std::atomic<double> m_seekTarget{ 0.0 };  // 마지막 seek 목표 (오디오 프리롤 필터용)

	// 오디오 없을 때 사용하는 소프트웨어 클럭
	std::atomic<double> m_videoClock{ 0.0 };     // 현재 재생 위치 (초)
	std::atomic<double> m_videoClockBasePos{ 0.0 }; // 기준점 위치
	std::atomic<int64_t> m_videoClockBaseNs{ 0 }; // steady_clock 기준점 (나노초)

	std::atomic<double> m_speed{ 1.0 };          // 재생 속도 배율
	std::atomic<bool>   m_clockSyncPending{ false }; // speed 전환 직후 오디오 클럭 1회 보정 플래그

	double m_frameDuration = 1.0 / 30.0; // 프레임 간격 (초), open() 시 갱신

	// HDR10+ 장면별 최대 밝기 (nits, 0 = HDR10+ 정보 없음). 프레임 사이에서 이어지는 상태.
	// 비디오 스레드와 UI 스레드(프레임 단위 이동)에서 모두 갱신되므로 atomic.
	std::atomic<float> m_dynScenePeak{ 0.f };
};
