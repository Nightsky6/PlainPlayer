#pragma once
#include <algorithm>
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <wrl/client.h>
#include <vector>
#include <thread>
#include <mutex>
#include <atomic>
#include <condition_variable>
#include <cstdint>

using Microsoft::WRL::ComPtr;

// WASAPI 공유 모드 출력.
//
// 클럭 모델: 링버퍼에 들어오는 샘플마다 pts를 함께 받아 두고,
//   clock = (장치에 넘긴 마지막 샘플의 끝 pts) - (장치에서 아직 재생되지 않은 양)
// 으로 계산한다. "아직 재생되지 않은 양"은 IAudioClock::GetPosition으로 얻는다.
// 언더런이 나면 클럭도 자연스럽게 멈추므로 영상이 소리를 앞질러 가지 않는다.
//
// 스레드 규칙: IAudioClient/IAudioClock 호출과 장치 측 클럭 상태는 m_clientMutex로,
// 링버퍼는 m_ringMutex로 보호한다. 두 개를 함께 잡을 때는 항상 client → ring 순서.
class AudioPlayer {
public:
	AudioPlayer();
	~AudioPlayer();

	// 오디오 디바이스 초기화. sampleRate/channels는 소스 포맷.
	bool init(int sampleRate, int channels);
	void shutdown();

	// 재생 / 일시정지
	void play();
	void pause();

	// float32 인터리브 샘플 공급 (channels * frameCount 개수).
	// pts: 이 블록 첫 샘플의 표시 시각(초).
	// expectedGen: 데이터를 꺼내기 *전에* 읽어 둔 flushGeneration() 값.
	//   그 사이 flush가 일어났다면 stale 데이터이므로 버리고 반환한다.
	// 링버퍼가 가득 차면 공간이 생기거나 flush/shutdown될 때까지 대기한다.
	// 반환: 실제 공급된 프레임 수
	int  feedSamples(const float* data, int frameCount, double pts, uint64_t expectedGen);
	uint64_t flushGeneration() const { return m_flushGen.load(); }

	// 링버퍼 + WASAPI 장치 버퍼를 모두 비움 (재생 중이었으면 즉시 재시작)
	void flushBuffers();
	void flushRingOnly() { flushBuffers(); } // 기존 호출부 호환용

	// 클럭을 t로 맞춤. 장치에 아직 데이터가 없으면 첫 데이터가 나갈 때까지 t에 머문다.
	void resetClockTo(double t) { setAudioClock(t); }
	void setAudioClock(double t);

	// 현재 재생 위치 클럭 (초)
	double getAudioClock() const;

	// 링버퍼 + 장치 버퍼에 쌓여 있는(아직 재생 안 된) 양 (초)
	double bufferedSeconds() const;

	bool   isPlaying()    const { return m_playing.load(); }
	double volume()       const { return m_volume.load(); }
	void   setVolume(double v)  { m_volume.store(std::clamp(v, 0.0, 2.0)); }

	// init() 이후 실제 초기화된 샘플레이트/채널 반환 (WASAPI fallback 시 요청값과 다를 수 있음)
	int    actualSampleRate() const { return m_srcRate; }
	int    actualChannels()   const { return m_srcChannels; }

private:
	void   audioThread();
	double playedSecondsLocked() const;      // m_clientMutex 보유 상태에서 호출
	double rawDeviceClockLocked() const;     // m_clientMutex 보유 상태에서 호출
	size_t ringStoredLocked() const {        // m_ringMutex 보유 상태에서 호출
		return (m_ringWrite + m_ringFrames - m_ringRead) % m_ringFrames;
	}

	ComPtr<IMMDeviceEnumerator> m_enumerator;
	ComPtr<IMMDevice>           m_device;
	ComPtr<IAudioClient>        m_audioClient;
	ComPtr<IAudioRenderClient>  m_renderClient;
	ComPtr<IAudioClock>         m_audioClockSvc;
	UINT64                      m_clockFreq    = 0;
	UINT32                      m_bufferFrames = 0;
	double                      m_qpcToHns     = 0.0; // QPC tick → 100ns 단위 변환 계수

	std::thread             m_thread;
	std::atomic<bool>       m_running{ false };
	std::atomic<bool>       m_playing{ false };

	// ── 장치 측 클럭 상태 (m_clientMutex 보호) ──
	mutable std::mutex      m_clientMutex;
	uint64_t                m_framesWritten = 0;   // 마지막 flush 이후 장치에 넘긴 프레임 수
	double                  m_deviceEndPts  = 0.0; // 장치에 넘긴 마지막 샘플의 끝 pts
	double                  m_clockBase     = 0.0; // 장치에 데이터가 없을 때 반환할 클럭
	double                  m_clockOffset   = 0.0; // setAudioClock()으로 준 보정값

	// ── 링버퍼 (m_ringMutex 보호) ──
	mutable std::mutex      m_ringMutex;
	std::condition_variable m_ringCV;
	std::vector<float>      m_ringBuf;
	size_t                  m_ringFrames = 0;
	size_t                  m_ringWrite  = 0;
	size_t                  m_ringRead   = 0;
	double                  m_ringEndPts = 0.0;    // 링버퍼 마지막 샘플의 끝 pts
	std::atomic<uint64_t>   m_flushGen{ 0 };

	std::atomic<double>     m_volume{ 1.0 };
	int                     m_srcChannels = 2;
	int                     m_srcRate     = 44100;
};
