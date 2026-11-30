#pragma once
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <dxgi1_2.h>
#include <dxgi1_6.h>
#include <atomic>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <vector>
#include <cstdint>
#include <mutex>
#include <cstring>
#include <algorithm>

using Microsoft::WRL::ComPtr;

// HDR10 정적 메타데이터 (SMPTE ST 2086 마스터링 디스플레이 + CTA-861.3 밝기 수준)
struct HdrMetadata {
	bool  hasMastering = false;
	float primaries[3][2] = {};  // R, G, B 색도 좌표 (CIE 1931 xy)
	float whitePoint[2]   = {};
	float minLuminance    = 0.f; // nits
	float maxLuminance    = 0.f; // nits (0 = 정보 없음)
	float maxCll          = 0.f; // 콘텐츠 최대 밝기 nits (0 = 정보 없음)
	float maxFall         = 0.f; // 프레임 평균 최대 밝기 nits (0 = 정보 없음)

	bool operator==(const HdrMetadata& o) const {
		return hasMastering == o.hasMastering &&
			memcmp(primaries, o.primaries, sizeof(primaries)) == 0 &&
			memcmp(whitePoint, o.whitePoint, sizeof(whitePoint)) == 0 &&
			minLuminance == o.minLuminance && maxLuminance == o.maxLuminance &&
			maxCll == o.maxCll && maxFall == o.maxFall;
	}
};

// Dolby Vision 프로파일 5 (IPTPQc2) 재구성 파라미터 — 프레임마다 RPU에서 가져옴.
// 처리 순서 (libplacebo와 동일):
//   원시 YCC [0,1] → 채널별 재구성 곡선 → nonlinear 행렬·offset → PQ 선형화
//   → (고정 LMS→RGB × linear 행렬) → BT.2020 선형 RGB → PQ 재인코딩
struct DoviParams {
	bool enabled = false;
	struct Comp {
		int   numPivots = 0;          // 2 ~ 9
		float pivots[9] = {};         // 정규화된 BL 값 (오름차순)
		int   method[8] = {};         // 구간별 0 = 다항식, 1 = MMR
		float poly[8][3] = {};        // x^0, x^1, x^2 계수
		int   mmrOrder[8] = {};       // 1 ~ 3
		float mmrConst[8] = {};
		float mmr[8][3][7] = {};      // [구간][차수-1][x, y, z, xy, xz, yz, xyz]
	} comp[3];
	float nonlinear[9] = {};          // ycc → L'M'S' (행 우선)
	float nonlinearOffset[3] = {};    // 행렬 적용 전 빼는 중립값
	float linear[9] = {};             // RPU rgb_to_lms 행렬 (행 우선)
};

// 렌더러에 넘기는 YUV 프레임 설명 (FFmpeg 비의존)
struct VideoPlanes {
	enum class Layout { NV12, I420 };   // NV12: Y + UV 인터리브, I420: Y + U + V
	Layout         layout       = Layout::I420;
	bool           highBitDepth = false; // 샘플당 16비트 (P010 / yuv420p10le)
	float          sampleScale  = 1.0f;  // UNORM 값에 곱할 배율 (yuv420p10le = 65535/1023)
	int            width  = 0;
	int            height = 0;
	const uint8_t* data[3]  = {};
	int            pitch[3] = {};
	int            matrix    = 709;      // 601 / 709 / 2020
	bool           fullRange = false;

	// HDR → SDR 톤매핑
	enum class Transfer { SDR, PQ, HLG };
	Transfer       transfer        = Transfer::SDR;
	bool           bt2020Primaries = false;  // 선형 광에서 BT.2020 → BT.709 색역 변환
	float          peakNits        = 1000.f; // 톤매핑 기준 최대 밝기 (HDR10+ 장면 값 또는 정적 값)
	float          staticPeakNits  = 1000.f; // 정적 최대 밝기 (MaxCLL / 마스터링) — 디스플레이 메타데이터용
	HdrMetadata    hdrMeta;                  // HDR 출력 시 디스플레이로 전달
	DoviParams     dovi;                     // Dolby Vision 프로파일 5 재구성 (enabled일 때만)
};

class VideoRenderer {
public:
	VideoRenderer();
	~VideoRenderer();

	// hdrContent: 영상이 HDR(PQ/HLG)인지. HDR 영상이고 창이 있는 모니터에서 Windows HDR이
	// 켜져 있으면 10비트 PQ/BT.2020 flip-model 스왑체인으로 HDR 그대로 출력한다.
	// 그 외에는 기존 BitBlt 스왑체인(SDR, 필요 시 셰이더에서 SDR로 톤매핑).
	bool init(HWND hwnd, int width, int height, bool hdrContent = false);
	// 모니터 이동·Windows HDR 설정 변경 후 호출(UI 스레드). 출력 모드가 바뀌면 true
	bool updateOutputMode();
	bool isHdrOutput() const { return m_hdrOut; }
	// 정지 시 HDR 출력 창을 숨겨 비디오 창의 GDI 화면(검정 배경 등)이 보이게 함.
	// 다음 renderFrame()에서 자동으로 다시 표시된다. (SDR 출력에서는 아무 일도 안 함)
	void hideHdrSurface() {
		if (m_hdrHwnd && !m_hdrSurfaceHidden.exchange(true))
			ShowWindowAsync(m_hdrHwnd, SW_HIDE);
	}
	void resize(int width, int height);
	void setRotation(int deg) { m_rotation = ((deg % 360) + 360) % 360; }
	// YUV 평면을 텍스처로 올리고 백버퍼에 그린다 (Present는 별도)
	void renderFrame(const VideoPlanes& planes);
	void clear();
	// vsync에 맞춰 표시 (새 프레임용)
	void present();
	// 마지막 프레임을 다시 그려 vsync 대기 없이 표시 (버퍼링 중 화면 유지용)
	void refresh();
	// 현재 프레임을 회전 없이 원본 크기 RGBA로 반환
	bool captureFrame(std::vector<uint8_t>& outRgba, int& outW, int& outH);

private:
	bool createDevice();
	bool createSwapChainLocked();   // 현재 m_hdrContent·모니터 상태에 맞는 스왑체인 생성
	void destroySwapChainLocked();
	bool createHdrSurfaceWindow();  // HDR 출력용 자식 창 (UI 스레드에서만)
	// 창이 걸친 모니터가 HDR 모드인지와 최대 밝기(nits)
	static bool queryDisplayHdr(HWND hwnd, float& maxNits);
	bool createShaders();
	bool createVertexBuffer();
	bool createSamplerAndBlend();
	bool ensureTextures(const VideoPlanes& p);
	void uploadPlane(ID3D11Texture2D* tex, const uint8_t* src, int srcPitch,
		int rowBytes, int rows);
	void updateConstants(const VideoPlanes& p);
	void updateDoviConstants(const VideoPlanes& p); // m_mutex 보유 상태
	// HDR 출력 중이면 HDR10 메타데이터를 스왑체인에 전달 (바뀐 경우에만). m_mutex 보유 상태
	void sendHdrMetadataLocked(const VideoPlanes& p);
	// m_mutex 보유 상태에서 호출. letterbox=true면 창 크기·회전 반영, false면 원본 그대로
	void drawLocked(ID3D11RenderTargetView* rtv, int vpW, int vpH, bool letterbox, bool pqOut);
	void release(); // 모든 D3D/DXGI 리소스 해제 (init() 재호출 대비)

	ComPtr<ID3D11Device>           m_device;
	ComPtr<ID3D11DeviceContext>    m_context;
	ComPtr<IDXGISwapChain>         m_swapChain;
	ComPtr<ID3D11RenderTargetView> m_rtv;
	// 평면 텍스처: [0]=Y, [1]=UV(NV12) 또는 U(I420), [2]=V(I420)
	ComPtr<ID3D11Texture2D>          m_planeTex[3];
	ComPtr<ID3D11ShaderResourceView> m_planeSrv[3];
	ComPtr<ID3D11Buffer>           m_cb;
	ComPtr<ID3D11Buffer>           m_doviCb;          // b1: Dolby Vision 재구성 상수
	bool                           m_doviActive = false;
	float                          m_cbData[24] = {}; // 마지막 프레임의 셰이더 상수 (출력 모드 제외)
	ComPtr<ID3D11VertexShader>     m_vs;
	ComPtr<ID3D11PixelShader>      m_ps;
	ComPtr<ID3D11InputLayout>      m_layout;
	ComPtr<ID3D11Buffer>           m_vb;
	ComPtr<ID3D11SamplerState>     m_sampler;
	ComPtr<ID3D11BlendState>       m_blend;
	ComPtr<ID3D11RasterizerState>  m_raster;

	// 현재 텍스처 구성
	int                 m_texW = 0;
	int                 m_texH = 0;
	VideoPlanes::Layout m_texLayout = VideoPlanes::Layout::I420;
	bool                m_texHigh = false;
	bool                m_hasFrame = false;

	int m_winW = 0;
	int m_winH = 0;

	// ── HDR 출력 ──
	HWND  m_parentHwnd  = nullptr;  // 앱의 비디오 창
	HWND  m_hdrHwnd     = nullptr;  // HDR 출력 시 스왑체인을 붙이는 전용 자식 창
	bool  m_hdrContent  = false;
	bool  m_hdrOut      = false;    // 현재 PQ/BT.2020 스왑체인으로 출력 중
	float m_displayPeak = 1000.f;   // 모니터 최대 밝기 (톤매핑 목표)
	std::atomic<bool> m_hdrSurfaceHidden{ false };
	DXGI_HDR_METADATA_HDR10 m_sentMeta{};
	bool  m_metaSent = false;        // 현재 스왑체인에 메타데이터를 보냈는지
	HdrMetadata m_lastMeta;          // 마지막 프레임의 메타데이터 (출력 모드 전환 시 재전송용)
	float       m_lastPeakNits = 1000.f;
	int m_rotation = 0;

	std::mutex m_mutex;
};
