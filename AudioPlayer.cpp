#include "framework.h"
#include "AudioPlayer.h"
#include <cmath>
#include <algorithm>
#include <chrono>
#include <avrt.h>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "avrt.lib")

// 링버퍼 길이 (초). 볼륨은 장치로 내보낼 때 적용하므로 길어도 볼륨 반응은 느려지지 않는다.
static constexpr double kRingSeconds = 1.0;

AudioPlayer::AudioPlayer() = default;
AudioPlayer::~AudioPlayer() { shutdown(); }

bool AudioPlayer::init(int sampleRate, int channels) {
	m_srcRate     = sampleRate;
	m_srcChannels = channels;
	m_framesWritten = 0;
	m_deviceEndPts  = 0.0;
	m_clockBase     = 0.0;
	m_clockOffset   = 0.0;

	LARGE_INTEGER qpf{};
	QueryPerformanceFrequency(&qpf);
	m_qpcToHns = 1e7 / (double)qpf.QuadPart;

	HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
		CLSCTX_ALL, IID_PPV_ARGS(&m_enumerator));
	if (FAILED(hr)) return false;

	hr = m_enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &m_device);
	if (FAILED(hr)) return false;

	hr = m_device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
		reinterpret_cast<void**>(m_audioClient.GetAddressOf()));
	if (FAILED(hr)) return false;

	WAVEFORMATEX wfx = {};
	wfx.wFormatTag      = WAVE_FORMAT_IEEE_FLOAT;
	wfx.nChannels       = (WORD)channels;
	wfx.nSamplesPerSec  = (DWORD)sampleRate;
	wfx.wBitsPerSample  = 32;
	wfx.nBlockAlign     = wfx.nChannels * wfx.wBitsPerSample / 8;
	wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;
	wfx.cbSize          = 0;

	REFERENCE_TIME dur = 2000000LL; // 200ms
	hr = m_audioClient->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, dur, 0, &wfx, nullptr);

	if (FAILED(hr)) {
		// 소스 포맷을 장치가 받지 않으면 믹스 포맷으로 fallback (Player가 리샘플러를 재구성)
		m_audioClient.Reset();
		hr = m_device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
			reinterpret_cast<void**>(m_audioClient.GetAddressOf()));
		if (FAILED(hr)) return false;
		WAVEFORMATEX* pwfx = nullptr;
		hr = m_audioClient->GetMixFormat(&pwfx);
		if (FAILED(hr)) return false;
		m_srcRate     = (int)pwfx->nSamplesPerSec;
		m_srcChannels = (int)pwfx->nChannels;
		hr = m_audioClient->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, dur, 0, pwfx, nullptr);
		CoTaskMemFree(pwfx);
		if (FAILED(hr)) return false;
	}

	hr = m_audioClient->GetBufferSize(&m_bufferFrames);
	if (FAILED(hr)) return false;

	hr = m_audioClient->GetService(IID_PPV_ARGS(&m_renderClient));
	if (FAILED(hr)) return false;

	// 실제 재생 위치용 클럭. 실패하면 GetCurrentPadding으로 대신 계산.
	if (SUCCEEDED(m_audioClient->GetService(IID_PPV_ARGS(&m_audioClockSvc)))) {
		if (FAILED(m_audioClockSvc->GetFrequency(&m_clockFreq)) || m_clockFreq == 0) {
			m_audioClockSvc.Reset();
			m_clockFreq = 0;
		}
	}

	{
		std::lock_guard<std::mutex> lk(m_ringMutex);
		m_ringFrames = std::max<size_t>(4096, (size_t)(m_srcRate * kRingSeconds));
		m_ringBuf.assign(m_ringFrames * m_srcChannels, 0.0f);
		m_ringWrite = m_ringRead = 0;
		m_ringEndPts = 0.0;
	}

	m_running = true;
	m_thread = std::thread(&AudioPlayer::audioThread, this);
	return true;
}

void AudioPlayer::shutdown() {
	m_running = false;
	m_playing = false;
	m_ringCV.notify_all();
	if (m_thread.joinable()) m_thread.join();
	std::lock_guard<std::mutex> ck(m_clientMutex);
	if (m_audioClient) m_audioClient->Stop();
	m_audioClockSvc.Reset();
	m_clockFreq = 0;
	m_renderClient.Reset();
	m_audioClient.Reset();
	m_device.Reset();
	m_enumerator.Reset();
}

void AudioPlayer::play() {
	{
		std::lock_guard<std::mutex> ck(m_clientMutex);
		if (!m_audioClient) return;
		m_playing = true;
		m_audioClient->Start();
	}
	m_ringCV.notify_all();
}

void AudioPlayer::pause() {
	std::lock_guard<std::mutex> ck(m_clientMutex);
	if (!m_playing.load()) return;
	m_playing = false;
	if (m_audioClient) m_audioClient->Stop();
}

int AudioPlayer::feedSamples(const float* data, int frameCount, double pts, uint64_t expectedGen) {
	std::unique_lock<std::mutex> lk(m_ringMutex);
	if (m_ringFrames == 0) return 0;
	int totalWritten = 0;
	// 링버퍼가 가득 차 있으면 버리지 않고 오디오 스레드가 소비할 때까지 기다린다.
	// 이 함수는 전용 피더 스레드에서만 호출되므로 블로킹해도 영상에 영향이 없다.
	while (totalWritten < frameCount && m_running.load()) {
		if (m_flushGen.load() != expectedGen) break; // 그 사이 seek/flush → stale 데이터
		size_t avail = m_ringFrames - 1 - ringStoredLocked();
		if (avail == 0) {
			m_ringCV.wait_for(lk, std::chrono::milliseconds(20));
			continue;
		}
		int write = (int)std::min((size_t)(frameCount - totalWritten), avail);
		const float* src = data + (size_t)totalWritten * m_srcChannels;
		for (int f = 0; f < write; f++) {
			float* dst = &m_ringBuf[((m_ringWrite + f) % m_ringFrames) * m_srcChannels];
			for (int c = 0; c < m_srcChannels; c++)
				dst[c] = src[(size_t)f * m_srcChannels + c];
		}
		m_ringWrite = (m_ringWrite + write) % m_ringFrames;
		totalWritten += write;
		m_ringEndPts = pts + (double)totalWritten / m_srcRate;
	}
	lk.unlock();
	m_ringCV.notify_all();
	return totalWritten;
}

void AudioPlayer::flushBuffers() {
	std::lock_guard<std::mutex> ck(m_clientMutex);
	// 오디오 스레드는 m_clientMutex를 잡은 채로만 GetBuffer/ReleaseBuffer를 하므로
	// 여기서 Stop/Reset을 해도 버퍼 작업과 겹치지 않는다.
	bool wasPlaying = m_playing.load();
	if (m_audioClient) {
		m_audioClient->Stop();
		m_audioClient->Reset(); // 장치 버퍼 + 재생 위치(GetPosition) 0으로
	}
	{
		std::lock_guard<std::mutex> rk(m_ringMutex);
		m_ringRead = m_ringWrite = 0;
		m_ringEndPts = 0.0;
		m_flushGen.fetch_add(1); // 대기 중인 feedSamples() 중단
	}
	m_framesWritten = 0;
	m_deviceEndPts  = 0.0;
	m_clockOffset   = 0.0;
	if (wasPlaying && m_audioClient) m_audioClient->Start();
	m_ringCV.notify_all();
}

// 마지막 flush 이후 장치가 실제로 재생한 시간 (초)
double AudioPlayer::playedSecondsLocked() const {
	if (m_audioClockSvc && m_clockFreq) {
		UINT64 pos = 0, qpcPos = 0;
		if (SUCCEEDED(m_audioClockSvc->GetPosition(&pos, &qpcPos))) {
			double sec = (double)pos / (double)m_clockFreq;
			// 위치를 읽은 시점부터 지금까지 흐른 시간 보정 (재생 중일 때만)
			if (m_playing.load() && qpcPos) {
				LARGE_INTEGER now{};
				QueryPerformanceCounter(&now);
				double deltaSec = ((double)now.QuadPart * m_qpcToHns - (double)qpcPos) / 1e7;
				if (deltaSec > 0.0 && deltaSec < 0.1) sec += deltaSec;
			}
			return sec;
		}
	}
	// fallback: 장치 버퍼에 남은 양으로 역산
	double writtenSec = (double)m_framesWritten / m_srcRate;
	UINT32 padding = 0;
	if (m_audioClient && SUCCEEDED(m_audioClient->GetCurrentPadding(&padding)))
		return writtenSec - (double)padding / m_srcRate;
	return writtenSec;
}

double AudioPlayer::rawDeviceClockLocked() const {
	double writtenSec = (double)m_framesWritten / m_srcRate;
	double pending = std::clamp(writtenSec - playedSecondsLocked(), 0.0, writtenSec);
	return m_deviceEndPts - pending;
}

double AudioPlayer::getAudioClock() const {
	std::lock_guard<std::mutex> ck(m_clientMutex);
	if (m_framesWritten == 0) return m_clockBase; // 장치에 아직 데이터 없음 → 고정
	return rawDeviceClockLocked() + m_clockOffset;
}

void AudioPlayer::setAudioClock(double t) {
	std::lock_guard<std::mutex> ck(m_clientMutex);
	m_clockBase   = t;
	m_clockOffset = (m_framesWritten > 0) ? t - rawDeviceClockLocked() : 0.0;
}

double AudioPlayer::bufferedSeconds() const {
	std::lock_guard<std::mutex> ck(m_clientMutex);
	double devicePending = 0.0;
	if (m_framesWritten > 0) {
		double writtenSec = (double)m_framesWritten / m_srcRate;
		devicePending = std::clamp(writtenSec - playedSecondsLocked(), 0.0, writtenSec);
	}
	std::lock_guard<std::mutex> rk(m_ringMutex);
	if (m_ringFrames == 0) return devicePending;
	return devicePending + (double)ringStoredLocked() / m_srcRate;
}

void AudioPlayer::audioThread() {
	// 오디오 스레드를 MMCSS "Pro Audio" 클래스로 등록 → CPU 부하 시에도 우선 스케줄
	DWORD taskIndex = 0;
	HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);

	while (m_running) {
		if (!m_playing) {
			std::unique_lock<std::mutex> lk(m_ringMutex);
			m_ringCV.wait_for(lk, std::chrono::milliseconds(50),
				[this] { return !m_running.load() || m_playing.load(); });
			continue;
		}

		bool wrote = false;
		{
			std::lock_guard<std::mutex> ck(m_clientMutex);
			UINT32 padding = 0;
			if (m_playing && m_audioClient &&
				SUCCEEDED(m_audioClient->GetCurrentPadding(&padding))) {
				UINT32 available = m_bufferFrames - padding;

				std::lock_guard<std::mutex> rk(m_ringMutex);
				size_t stored = ringStoredLocked();
				// 링버퍼에 있는 만큼만 넘긴다. 부족분을 0으로 채우면 그 무음이
				// 뒤따르는 실제 데이터 앞에 끼어들어 소리가 끊기게 된다.
				UINT32 toWrite = (UINT32)std::min((size_t)available, stored);
				BYTE* buf = nullptr;
				if (toWrite > 0 && SUCCEEDED(m_renderClient->GetBuffer(toWrite, &buf))) {
					float* dst = reinterpret_cast<float*>(buf);
					float vol = (float)m_volume.load();
					for (UINT32 f = 0; f < toWrite; f++) {
						const float* src = &m_ringBuf[((m_ringRead + f) % m_ringFrames) * m_srcChannels];
						for (int c = 0; c < m_srcChannels; c++)
							dst[(size_t)f * m_srcChannels + c] = src[c] * vol;
					}
					m_renderClient->ReleaseBuffer(toWrite, 0);
					m_ringRead = (m_ringRead + toWrite) % m_ringFrames;
					m_framesWritten += toWrite;
					m_deviceEndPts = m_ringEndPts - (double)(stored - toWrite) / m_srcRate;
					wrote = true;
				}
			}
		}
		if (wrote) m_ringCV.notify_all(); // feedSamples() 대기자에게 공간이 생겼음을 알림

		// 장치 버퍼가 200ms이므로 5ms 주기 폴링이면 충분 (timeBeginPeriod(1) 전제)
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}

	if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
}
