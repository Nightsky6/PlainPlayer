#include "framework.h"
#include "VideoRenderer.h"
#include <d3dcompiler.h>
#include <cassert>
#include <cstring>
#include <cmath>
#include <cstdio>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

// 풀스크린 쿼드 vertex shader
static const char* kVS = R"(
struct VS_IN  { float2 pos : POSITION; float2 uv : TEXCOORD; };
struct VS_OUT { float4 pos : SV_POSITION; float2 uv : TEXCOORD; };
VS_OUT main(VS_IN v) {
	VS_OUT o;
	o.pos = float4(v.pos, 0, 1);
	o.uv  = v.uv;
	return o;
}
)";

// YUV → RGB 변환 pixel shader.
// NV12: t0=Y, t1=UV(RG)   /   I420: t0=Y, t1=U, t2=V
// rgb = M * (yuv * scale) + offset  (M, offset은 CPU에서 색공간/범위에 맞춰 계산)
static const char* kPS = R"(
Texture2D    texY : register(t0);
Texture2D    texU : register(t1);
Texture2D    texV : register(t2);
SamplerState smp  : register(s0);
cbuffer CB : register(b0) {
	float4 m0;     // R 행 (xyz 계수, w 오프셋)
	float4 m1;     // G 행
	float4 m2;     // B 행
	float4 params; // x: 1=NV12, 0=I420   y: 샘플 배율
	float4 hdr;    // x: 0=SDR 1=PQ 2=HLG   y: 콘텐츠 최대 밝기(nits)
	               // z: 1=콘텐츠 원색이 BT.2020   w: SDR 기준 흰색 밝기(nits)
	float4 outp;   // x: 1=HDR 출력(PQ/BT.2020 스왑체인)   y: 모니터 최대 밝기(nits)
};
struct VS_OUT { float4 pos : SV_POSITION; float2 uv : TEXCOORD; };

// Dolby Vision 프로파일 5 재구성 상수 (C++ DoviCB와 배치가 같아야 함)
cbuffer DoviCB : register(b1) {
	float4 dv_flags;     // x: 1 = 재구성 사용
	float4 dv_nl[3];     // ycc → L'M'S' 행렬의 행 (w = -행·offset)
	float4 dv_lin[3];    // (고정 LMS→RGB × RPU linear) 행렬의 행
	float4 dv_npiv;      // 채널별 피벗 수
	float4 dv_piv[27];   // [c*9 + i].x = 채널 c의 i번째 피벗
	float4 dv_coef[24];  // [c*8 + 구간]: 다항식 (c0, c1, c2, 0) / MMR (상수, 차수, 0, 1)
	float4 dv_mmr[144];  // [(c*8 + 구간)*6 + k]: 차수별 (x,y,z,0), (xy,xz,yz,xyz) 계수
};

// ── PQ (SMPTE ST 2084) ──
static const float PQ_M1 = 0.1593017578125;
static const float PQ_M2 = 78.84375;
static const float PQ_C1 = 0.8359375;
static const float PQ_C2 = 18.8515625;
static const float PQ_C3 = 18.6875;

float pqToNits(float e) {           // 신호 [0,1] → nits
	float p = pow(max(e, 0.0), 1.0 / PQ_M2);
	return 10000.0 * pow(max(p - PQ_C1, 0.0) / (PQ_C2 - PQ_C3 * p), 1.0 / PQ_M1);
}
float nitsToPq(float nits) {        // nits → 신호 [0,1]
	float l = pow(max(nits, 0.0) / 10000.0, PQ_M1);
	return pow((PQ_C1 + PQ_C2 * l) / (1.0 + PQ_C3 * l), PQ_M2);
}

// ── Dolby Vision 프로파일 5 재구성 (libplacebo pl_shader_dovi_reshape와 같은 계산) ──
float3 doviReshape(float3 raw) {
	// 각 채널을 자기 피벗 범위로 클램프. MMR은 세 채널의 이 클램프된 값을 함께 쓴다.
	float3 sig;
	[unroll] for (int c = 0; c < 3; c++) {
		int n = (int)dv_npiv[c];
		sig[c] = clamp(raw[c], dv_piv[c * 9].x, dv_piv[c * 9 + n - 1].x);
	}
	float4 sigX;
	sigX.xyz = sig.xxy * sig.yzz;   // xy, xz, yz
	sigX.w   = sigX.x * sig.z;      // xyz
	float3 outv;
	[unroll] for (int k = 0; k < 3; k++) {
		int   n = (int)dv_npiv[k];
		float s = sig[k];
		int   piece = 0;            // s 이상인 내부 피벗 개수 = 구간 번호
		[loop] for (int i = 1; i < n - 1; i++)
			if (s >= dv_piv[k * 9 + i].x) piece = i;
		int    idx = k * 8 + piece;
		float4 co  = dv_coef[idx];
		float  r;
		if (co.w < 0.5) {
			r = (co.z * s + co.y) * s + co.x;          // 다항식
		} else {
			int b = idx * 6;                            // MMR
			r = co.x + dot(dv_mmr[b].xyz, sig) + dot(dv_mmr[b + 1], sigX);
			if (co.y > 1.5) {
				float3 s2 = sig * sig;
				float4 x2 = sigX * sigX;
				r += dot(dv_mmr[b + 2].xyz, s2) + dot(dv_mmr[b + 3], x2);
				if (co.y > 2.5)
					r += dot(dv_mmr[b + 4].xyz, s2 * sig) + dot(dv_mmr[b + 5], x2 * sigX);
			}
		}
		outv[k] = saturate(r);
	}
	return outv;
}

// 재구성 → L'M'S'(PQ) → 선형 LMS → BT.2020 선형 RGB → PQ 신호 (이후 일반 HDR 처리로 넘김)
float3 doviToPq(float3 raw) {
	float3 r = doviReshape(raw);
	float3 lmsPq = float3(dot(dv_nl[0].xyz, r) + dv_nl[0].w,
	                      dot(dv_nl[1].xyz, r) + dv_nl[1].w,
	                      dot(dv_nl[2].xyz, r) + dv_nl[2].w);
	float3 lms = float3(pqToNits(lmsPq.r), pqToNits(lmsPq.g), pqToNits(lmsPq.b));
	float3 rgb = max(float3(dot(dv_lin[0].xyz, lms),
	                        dot(dv_lin[1].xyz, lms),
	                        dot(dv_lin[2].xyz, lms)), 0.0);
	return saturate(float3(nitsToPq(rgb.r), nitsToPq(rgb.g), nitsToPq(rgb.b)));
}

// ── HLG (ARIB STD-B67) → 표시 광 (BT.2100 OOTF, 공칭 1000nits 디스플레이) ──
float hlgInvOetf(float e) {
	const float a = 0.17883277, b = 0.28466892, c = 0.55991073;
	return (e <= 0.5) ? (e * e / 3.0) : ((exp((e - c) / a) + b) / 12.0);
}
float3 hlgToNits(float3 e) {
	float3 s = float3(hlgInvOetf(e.r), hlgInvOetf(e.g), hlgInvOetf(e.b));
	float ys = dot(s, float3(0.2627, 0.6780, 0.0593));
	return 1000.0 * pow(max(ys, 1e-6), 0.2) * s;  // 감마 1.2
}

// ── BT.2390 EETF: srcPeak 범위의 밝기를 dstPeak 이하로 부드럽게 압축 (PQ 공간에서 계산) ──
float eetf(float nits, float srcPeak, float dstPeak) {
	float srcP = nitsToPq(srcPeak);
	float dstP = nitsToPq(dstPeak);
	if (srcP <= dstP) return nits;                    // 압축 불필요
	float e    = saturate(nitsToPq(nits) / srcP);     // 콘텐츠 최대값 기준 정규화
	float maxL = dstP / srcP;
	float ks   = 1.5 * maxL - 0.5;                    // 무릎(knee) 시작점
	if (e > ks) {
		float t = (e - ks) / (1.0 - ks), t2 = t * t, t3 = t2 * t;
		e = (2*t3 - 3*t2 + 1) * ks + (t3 - 2*t2 + t) * (1.0 - ks) + (-2*t3 + 3*t2) * maxL;
	}
	return pqToNits(e * srcP);
}

// 선형 BT.2020 → 선형 BT.709 (D65)
static const float3x3 BT2020_TO_BT709 = {
	 1.6604910, -0.5876411, -0.0728499,
	-0.1245505,  1.1328999, -0.0083494,
	-0.0181508, -0.1005789,  1.1187297
};

static const float3x3 BT709_TO_BT2020 = {
	0.6274040, 0.3292820, 0.0433136,
	0.0690970, 0.9195400, 0.0113612,
	0.0163916, 0.0880132, 0.8955950
};

// HDR 신호 → 선형 nits (콘텐츠 원색 그대로)
float3 hdrToNits(float3 sig) {
	return (hdr.x < 1.5)
		? float3(pqToNits(sig.r), pqToNits(sig.g), pqToNits(sig.b))
		: hlgToNits(sig);
}

// HDR 출력: 모니터 최대 밝기를 넘는 부분만 압축한 뒤 PQ/BT.2020으로 다시 인코딩
float3 toHdrOutput(float3 sig) {
	float3 lin;
	if (hdr.x > 0.5) {
		lin = hdrToNits(sig);
		if (hdr.z < 0.5) lin = mul(BT709_TO_BT2020, lin);
	} else {
		// SDR 프레임이 섞여 들어온 경우: BT.1886 → 기준 흰색 밝기로 배치
		lin = mul(BT709_TO_BT2020, pow(sig, 2.4) * hdr.w);
	}
	lin = max(lin, 0.0);
	float m = max(max(lin.r, lin.g), lin.b);
	if (m > 0.0) lin *= eetf(m, max(hdr.y, outp.y), outp.y) / m;
	return float3(nitsToPq(lin.r), nitsToPq(lin.g), nitsToPq(lin.b));
}

float3 toneMapToSdr(float3 sig) {
	float3 lin = hdrToNits(sig);
	if (hdr.z > 0.5) lin = mul(BT2020_TO_BT709, lin);
	lin = max(lin, 0.0);
	// 채널 최댓값 기준으로 압축 → 세 채널을 같은 비율로 줄여 색조 유지
	float m = max(max(lin.r, lin.g), lin.b);
	if (m > 0.0) lin *= eetf(m, hdr.y, hdr.w) / m;
	// 기준 흰색(203nits)을 SDR 1.0으로 두고 BT.1886(감마 2.4) 신호로 인코딩
	return pow(saturate(lin / hdr.w), 1.0 / 2.4);
}

float4 main(VS_OUT i) : SV_Target {
	float  y    = texY.Sample(smp, i.uv).r;
	float2 cNV  = texU.Sample(smp, i.uv).rg;
	float2 cI   = float2(texU.Sample(smp, i.uv).r, texV.Sample(smp, i.uv).r);
	float2 c    = lerp(cI, cNV, params.x);
	float3 yuv  = float3(y, c) * params.y;
	float3 rgb;
	if (dv_flags.x > 0.5)
		rgb = doviToPq(yuv);   // Dolby Vision: 원시 값 그대로(전체 범위) 재구성
	else
		rgb = saturate(float3(dot(m0.xyz, yuv) + m0.w,
		                      dot(m1.xyz, yuv) + m1.w,
		                      dot(m2.xyz, yuv) + m2.w));
	if (outp.x > 0.5)     rgb = toHdrOutput(rgb);
	else if (hdr.x > 0.5) rgb = toneMapToSdr(rgb);
	return float4(rgb, 1);
}
)";

struct Vertex { float x, y, u, v; };
struct ConstantsCB { float m0[4], m1[4], m2[4], params[4], hdr[4], outp[4]; };
static_assert(sizeof(ConstantsCB) == sizeof(float) * 24, "m_cbData 크기와 일치해야 함");

struct DoviCB {
	float flags[4];
	float nl[3][4];
	float lin[3][4];
	float npiv[4];
	float piv[27][4];
	float coef[24][4];
	float mmr[144][4];
};

// libplacebo의 고정 LMS(HPE, BT.2020 기준) → RGB 행렬
static const double kDoviLms2Rgb[3][3] = {
	{  3.064396767855625,    -2.165961226711146,    0.1015574148869036   },
	{ -0.65613130540261551,   1.7855694129834121,  -0.12943951030147041  },
	{  0.017360633500538487, -0.047244531564539943, 1.0298894699757705   },
};

// BT.2408 권장 HDR 기준 흰색 (SDR 100% 흰색에 대응)
static constexpr float kSdrReferenceWhiteNits = 203.0f;

// 레터박스를 고려한 NDC 쿼드 계산
static void calcLetterboxQuad(int winW, int winH, int vidW, int vidH,
	float& x0, float& y0, float& x1, float& y1)
{
	float winAR = (float)winW / winH;
	float vidAR = (float)vidW / vidH;
	if (vidAR > winAR) {
		float h = winAR / vidAR;
		y0 = -h; y1 = h;
		x0 = -1.0f; x1 = 1.0f;
	} else {
		float w = vidAR / winAR;
		x0 = -w; x1 = w;
		y0 = -1.0f; y1 = 1.0f;
	}
}

VideoRenderer::VideoRenderer() = default;
VideoRenderer::~VideoRenderer() { clear(); }

bool VideoRenderer::init(HWND hwnd, int width, int height, bool hdrContent) {
	release(); // 이전 D3D 리소스가 남아있으면 먼저 해제
	m_parentHwnd = hwnd;
	m_hdrContent = hdrContent;
	if (!createDevice())          return false;
	if (!createShaders())         return false;
	if (!createVertexBuffer())    return false;
	if (!createSamplerAndBlend()) return false;
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		if (!createSwapChainLocked()) return false;
	}
	resize(width, height);
	return true;
}

bool VideoRenderer::createDevice() {
	D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
	UINT flags = 0;
#ifdef _DEBUG
	flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif
	ComPtr<ID3D11Device>        device;
	ComPtr<ID3D11DeviceContext> context;
	HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE,
		nullptr, flags, &fl, 1, D3D11_SDK_VERSION,
		&device, nullptr, &context);
#ifdef _DEBUG
	if (FAILED(hr)) { // 디버그 레이어(Graphics Tools) 미설치 환경 대비
		flags &= ~D3D11_CREATE_DEVICE_DEBUG;
		hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE,
			nullptr, flags, &fl, 1, D3D11_SDK_VERSION,
			&device, nullptr, &context);
	}
#endif
	if (FAILED(hr)) return false;

	// GPU 큐에 쌓이는 프레임을 1장으로 제한 → Present 시점이 실제 표시 시점에 가까워져
	// A/V 싱크 오차와 입력 지연이 줄어든다.
	{
		ComPtr<IDXGIDevice1> dxgiDev1;
		if (SUCCEEDED(device.As(&dxgiDev1)))
			dxgiDev1->SetMaximumFrameLatency(1);
	}
	m_device  = device;
	m_context = context;
	return true;
}

// 창 면적이 가장 많이 걸친 모니터의 HDR 상태를 조회.
// Windows HDR 토글을 반영하려면 팩토리를 매번 새로 만들어야 한다(출력 정보가 캐시됨).
bool VideoRenderer::queryDisplayHdr(HWND hwnd, float& maxNits) {
	maxNits = 1000.f;

	// 테스트용: SDR 모니터에서도 HDR 출력 경로를 강제 (DWM이 SDR로 변환해 표시)
	wchar_t force[8] = {};
	if (GetEnvironmentVariableW(L"PLAINPLAYER_FORCE_HDR_OUTPUT", force, 8) > 0 && force[0] == L'1')
		return true;

	RECT wr{};
	if (!hwnd || !GetWindowRect(hwnd, &wr)) return false;

	ComPtr<IDXGIFactory1> factory;
	if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;

	long bestArea = -1;
	ComPtr<IDXGIOutput> best;
	ComPtr<IDXGIAdapter1> adapter;
	for (UINT a = 0; factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
		ComPtr<IDXGIOutput> output;
		for (UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o) {
			DXGI_OUTPUT_DESC od{};
			if (SUCCEEDED(output->GetDesc(&od))) {
				const RECT& r = od.DesktopCoordinates;
				long w = std::min(wr.right, r.right) - std::max(wr.left, r.left);
				long h = std::min(wr.bottom, r.bottom) - std::max(wr.top, r.top);
				long area = (w > 0 && h > 0) ? w * h : 0;
				if (area > bestArea) { bestArea = area; best = output; }
			}
			output.Reset();
		}
		adapter.Reset();
	}
	if (!best) return false;

	ComPtr<IDXGIOutput6> out6;
	if (FAILED(best.As(&out6))) return false;
	DXGI_OUTPUT_DESC1 d1{};
	if (FAILED(out6->GetDesc1(&d1))) return false;
	if (d1.ColorSpace != DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) return false;
	if (d1.MaxLuminance > 0.f) maxNits = d1.MaxLuminance;
	return true;
}

// HDR 출력용 자식 창: 비디오 창을 꽉 채우고, 마우스는 HTTRANSPARENT로 비디오 창에 넘긴다.
// 같은 HWND에 BitBlt/flip 스왑체인을 번갈아 붙이지 않도록 별도 창을 쓴다.
static LRESULT CALLBACK HdrSurfaceProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
	switch (msg) {
	case WM_NCHITTEST:   return HTTRANSPARENT;
	case WM_ERASEBKGND:  return 1;
	case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(h, &ps); EndPaint(h, &ps); return 0; }
	}
	return DefWindowProcW(h, msg, wp, lp);
}

bool VideoRenderer::createHdrSurfaceWindow() {
	static bool s_registered = false;
	HINSTANCE hInst = GetModuleHandleW(nullptr);
	if (!s_registered) {
		WNDCLASSEXW wc{ sizeof(wc) };
		wc.lpfnWndProc   = HdrSurfaceProc;
		wc.hInstance     = hInst;
		wc.lpszClassName = L"PPHdrSurface";
		wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
		if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
		s_registered = true;
	}
	RECT rc{};
	GetClientRect(m_parentHwnd, &rc);
	m_hdrHwnd = CreateWindowExW(0, L"PPHdrSurface", nullptr,
		WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
		0, 0, std::max<LONG>(1, rc.right), std::max<LONG>(1, rc.bottom),
		m_parentHwnd, nullptr, hInst, nullptr);
	m_hdrSurfaceHidden = false;
	return m_hdrHwnd != nullptr;
}

void VideoRenderer::destroySwapChainLocked() {
	if (m_context) {
		m_context->OMSetRenderTargets(0, nullptr, nullptr);
		m_context->Flush();
	}
	m_rtv.Reset();
	m_swapChain.Reset();
	if (m_hdrHwnd) { DestroyWindow(m_hdrHwnd); m_hdrHwnd = nullptr; }
	m_hdrOut = false;
	m_metaSent = false;
}

bool VideoRenderer::createSwapChainLocked() {
	ComPtr<IDXGIFactory2> factory;
	{
		ComPtr<IDXGIDevice>  dxgiDev;
		ComPtr<IDXGIAdapter> adapter;
		m_device.As(&dxgiDev);
		dxgiDev->GetAdapter(&adapter);
		adapter->GetParent(IID_PPV_ARGS(&factory));
	}
	if (!factory) return false;

	RECT rc{};
	GetClientRect(m_parentHwnd, &rc);
	const UINT w = std::max<LONG>(1, rc.right);
	const UINT h = std::max<LONG>(1, rc.bottom);

	// ── HDR: HDR 영상 + HDR 모니터일 때만 10비트 PQ/BT.2020 flip-model ──
	float peak = 1000.f;
	if (m_hdrContent && queryDisplayHdr(m_parentHwnd, peak) && createHdrSurfaceWindow()) {
		DXGI_SWAP_CHAIN_DESC1 sd{};
		sd.Width       = w;
		sd.Height      = h;
		sd.Format      = DXGI_FORMAT_R10G10B10A2_UNORM;
		sd.SampleDesc  = { 1, 0 };
		sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
		sd.BufferCount = 2;
		sd.SwapEffect  = DXGI_SWAP_EFFECT_FLIP_DISCARD;
		sd.Scaling     = DXGI_SCALING_STRETCH;
		sd.AlphaMode   = DXGI_ALPHA_MODE_IGNORE;

		ComPtr<IDXGISwapChain1> sc1;
		ComPtr<IDXGISwapChain3> sc3;
		const DXGI_COLOR_SPACE_TYPE cs = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
		UINT support = 0;
		bool ok = SUCCEEDED(factory->CreateSwapChainForHwnd(m_device.Get(), m_hdrHwnd, &sd,
					nullptr, nullptr, &sc1))
			&& SUCCEEDED(sc1.As(&sc3))
			&& SUCCEEDED(sc3->CheckColorSpaceSupport(cs, &support))
			&& (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT)
			&& SUCCEEDED(sc3->SetColorSpace1(cs));
		if (ok) {
			sc1.As(&m_swapChain);
			m_hdrOut = true;
			m_displayPeak = peak;
			OutputDebugStringA("[Renderer] HDR output: PQ / BT.2020 / 10bit flip-model\n");
		} else {
			OutputDebugStringA("[Renderer] HDR swapchain failed, falling back to SDR\n");
			sc1.Reset();
			if (m_hdrHwnd) { DestroyWindow(m_hdrHwnd); m_hdrHwnd = nullptr; }
		}
	}

	// ── SDR: DXGI_SWAP_EFFECT_DISCARD (BitBlt 모델) — GDI 자식 창(컨트롤바)과
	// DWM 합성 충돌이 없어 오버레이 깜빡임이 발생하지 않음
	if (!m_hdrOut) {
		DXGI_SWAP_CHAIN_DESC sd{};
		sd.BufferDesc.Width  = w;
		sd.BufferDesc.Height = h;
		sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		sd.SampleDesc        = { 1, 0 };
		sd.BufferUsage       = DXGI_USAGE_RENDER_TARGET_OUTPUT;
		sd.BufferCount       = 1;
		sd.OutputWindow      = m_parentHwnd;
		sd.Windowed          = TRUE;
		sd.SwapEffect        = DXGI_SWAP_EFFECT_DISCARD;
		if (FAILED(factory->CreateSwapChain(m_device.Get(), &sd, &m_swapChain))) return false;
	}

	ComPtr<ID3D11Texture2D> backBuf;
	m_swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuf));
	m_device->CreateRenderTargetView(backBuf.Get(), nullptr, &m_rtv);
	m_winW = (int)w;
	m_winH = (int)h;
	return true;
}

bool VideoRenderer::updateOutputMode() {
	if (!m_device || !m_hdrContent) return false; // SDR 영상은 모드가 바뀔 일이 없음
	float peak = 1000.f;
	bool wantHdr = queryDisplayHdr(m_parentHwnd, peak);
	if (wantHdr == m_hdrOut) {
		if (m_hdrOut) {
			// 같은 HDR 모드라도 모니터가 바뀌었을 수 있음 → 밝기 갱신.
			// 다음 프레임에서 톤매핑 목표와 메타데이터(값이 바뀌면 재전송)에 반영된다.
			std::lock_guard<std::mutex> lk(m_mutex);
			m_displayPeak = peak;
		}
		return false;
	}
	std::lock_guard<std::mutex> lk(m_mutex);
	destroySwapChainLocked();
	if (!createSwapChainLocked()) return true;
	if (m_hasFrame) {
		// 새 HDR 스왑체인에 마지막 프레임의 메타데이터 전달 (일시정지 중이어도)
		VideoPlanes last;
		last.hdrMeta  = m_lastMeta;
		last.staticPeakNits = m_lastPeakNits;
		sendHdrMetadataLocked(last);
	}
	if (m_hasFrame && m_rtv) {
		drawLocked(m_rtv.Get(), m_winW, m_winH, true, m_hdrOut);
		m_swapChain->Present(0, 0);
	}
	return true;
}

bool VideoRenderer::createShaders() {
	ComPtr<ID3DBlob> vsBlob, psBlob, errBlob;
	HRESULT hr = D3DCompile(kVS, strlen(kVS), nullptr, nullptr, nullptr,
		"main", "vs_4_0", 0, 0, &vsBlob, &errBlob);
	if (FAILED(hr)) return false;
	hr = D3DCompile(kPS, strlen(kPS), nullptr, nullptr, nullptr,
		"main", "ps_4_0", 0, 0, &psBlob, &errBlob);
	if (FAILED(hr)) {
		if (errBlob) OutputDebugStringA((const char*)errBlob->GetBufferPointer());
		return false;
	}

	m_device->CreateVertexShader(vsBlob->GetBufferPointer(),
		vsBlob->GetBufferSize(), nullptr, &m_vs);
	m_device->CreatePixelShader(psBlob->GetBufferPointer(),
		psBlob->GetBufferSize(), nullptr, &m_ps);

	D3D11_INPUT_ELEMENT_DESC ied[] = {
		{ "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0,  8, D3D11_INPUT_PER_VERTEX_DATA, 0 },
	};
	m_device->CreateInputLayout(ied, 2,
		vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &m_layout);

	D3D11_BUFFER_DESC cbd{};
	cbd.ByteWidth      = sizeof(ConstantsCB);
	cbd.Usage          = D3D11_USAGE_DYNAMIC;
	cbd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
	cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (FAILED(m_device->CreateBuffer(&cbd, nullptr, &m_cb))) return false;

	// Dolby Vision 상수: 0으로 초기화 (flags.x = 0 → 재구성 꺼짐)
	static const DoviCB zero{};
	D3D11_BUFFER_DESC dbd = cbd;
	dbd.ByteWidth = sizeof(DoviCB);
	D3D11_SUBRESOURCE_DATA dinit{ &zero };
	m_doviActive = false;
	return SUCCEEDED(m_device->CreateBuffer(&dbd, &dinit, &m_doviCb));
}

bool VideoRenderer::createVertexBuffer() {
	Vertex verts[4] = {
		{ -1,-1, 0,1 }, {  1,-1, 1,1 },
		{ -1, 1, 0,0 }, {  1, 1, 1,0 }
	};
	D3D11_BUFFER_DESC bd{};
	bd.ByteWidth = sizeof(verts);
	bd.Usage     = D3D11_USAGE_DYNAMIC;
	bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
	bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	D3D11_SUBRESOURCE_DATA init{ verts };
	return SUCCEEDED(m_device->CreateBuffer(&bd, &init, &m_vb));
}

bool VideoRenderer::createSamplerAndBlend() {
	D3D11_SAMPLER_DESC sd{};
	sd.Filter   = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	m_device->CreateSamplerState(&sd, &m_sampler);

	D3D11_BLEND_DESC bd{};
	bd.RenderTarget[0].BlendEnable = FALSE;
	bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	m_device->CreateBlendState(&bd, &m_blend);

	D3D11_RASTERIZER_DESC rd{};
	rd.FillMode = D3D11_FILL_SOLID;
	rd.CullMode = D3D11_CULL_NONE; // 양면 렌더링
	rd.DepthClipEnable = TRUE;
	m_device->CreateRasterizerState(&rd, &m_raster);

	return true;
}

void VideoRenderer::resize(int width, int height) {
	if (!m_device || !m_swapChain || width <= 0 || height <= 0) return;
	std::lock_guard<std::mutex> lk(m_mutex);
	if (m_hdrHwnd)
		SetWindowPos(m_hdrHwnd, nullptr, 0, 0, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
	m_context->OMSetRenderTargets(0, nullptr, nullptr);
	m_rtv.Reset();
	if (FAILED(m_swapChain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0)))
		return;
	ComPtr<ID3D11Texture2D> backBuf;
	m_swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuf));
	m_device->CreateRenderTargetView(backBuf.Get(), nullptr, &m_rtv);
	m_winW = width;
	m_winH = height;

	// 일시정지 중에도 리사이즈 후 화면이 비지 않도록 마지막 프레임을 다시 그림
	if (m_hasFrame && m_rtv) {
		drawLocked(m_rtv.Get(), m_winW, m_winH, true, m_hdrOut);
		m_swapChain->Present(0, 0);
	}
}

bool VideoRenderer::ensureTextures(const VideoPlanes& p) {
	if (m_texW == p.width && m_texH == p.height &&
		m_texLayout == p.layout && m_texHigh == p.highBitDepth && m_planeTex[0])
		return true;

	for (int i = 0; i < 3; i++) { m_planeTex[i].Reset(); m_planeSrv[i].Reset(); }
	m_texW = m_texH = 0;

	const int cw = (p.width + 1) / 2;
	const int ch = (p.height + 1) / 2;
	const DXGI_FORMAT f1 = p.highBitDepth ? DXGI_FORMAT_R16_UNORM   : DXGI_FORMAT_R8_UNORM;
	const DXGI_FORMAT f2 = p.highBitDepth ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;

	auto make = [&](int idx, int w, int h, DXGI_FORMAT fmt) -> bool {
		D3D11_TEXTURE2D_DESC td{};
		td.Width          = w;
		td.Height         = h;
		td.MipLevels      = 1;
		td.ArraySize      = 1;
		td.Format         = fmt;
		td.SampleDesc     = { 1, 0 };
		td.Usage          = D3D11_USAGE_DYNAMIC;
		td.BindFlags      = D3D11_BIND_SHADER_RESOURCE;
		td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_planeTex[idx]))) return false;
		return SUCCEEDED(m_device->CreateShaderResourceView(
			m_planeTex[idx].Get(), nullptr, &m_planeSrv[idx]));
	};

	bool ok = make(0, p.width, p.height, f1);
	if (p.layout == VideoPlanes::Layout::NV12) {
		ok = ok && make(1, cw, ch, f2);
	} else {
		ok = ok && make(1, cw, ch, f1) && make(2, cw, ch, f1);
	}
	if (!ok) {
		for (int i = 0; i < 3; i++) { m_planeTex[i].Reset(); m_planeSrv[i].Reset(); }
		return false;
	}
	m_texW = p.width;
	m_texH = p.height;
	m_texLayout = p.layout;
	m_texHigh = p.highBitDepth;
	return true;
}

void VideoRenderer::uploadPlane(ID3D11Texture2D* tex, const uint8_t* src, int srcPitch,
	int rowBytes, int rows)
{
	if (!tex || !src) return;
	D3D11_MAPPED_SUBRESOURCE ms{};
	if (FAILED(m_context->Map(tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) return;
	uint8_t* dst = static_cast<uint8_t*>(ms.pData);
	if ((int)ms.RowPitch == srcPitch && srcPitch == rowBytes) {
		memcpy(dst, src, (size_t)rowBytes * rows);
	} else {
		for (int y = 0; y < rows; y++)
			memcpy(dst + (size_t)y * ms.RowPitch, src + (size_t)y * srcPitch, rowBytes);
	}
	m_context->Unmap(tex, 0);
}

// HDR10 메타데이터 → 디스플레이.
// 셰이더가 이미 모니터 최대 밝기(m_displayPeak)에 맞춰 톤매핑해서 내보내므로, 밝기 값은
// "실제로 출력하는 범위"(= min(콘텐츠 값, 모니터 최대 밝기))로 보낸다. 원본 값을 그대로 보내면
// 모니터가 한 번 더 톤매핑해 화면이 이중으로 어두워질 수 있다. 색 정보(원색·백색점)는 원본 그대로.
void VideoRenderer::sendHdrMetadataLocked(const VideoPlanes& p) {
	if (!m_hdrOut || !m_swapChain) return;

	const HdrMetadata& m = p.hdrMeta;
	// 정보가 없으면 BT.2020 원색 + D65 백색점 (HDR10 사실상 표준값)
	static const float kBt2020[3][2] = { { 0.708f, 0.292f }, { 0.170f, 0.797f }, { 0.131f, 0.046f } };
	static const float kD65[2]       = { 0.3127f, 0.3290f };
	const float (*prim)[2] = m.hasMastering ? m.primaries  : kBt2020;
	const float* wp        = m.hasMastering ? m.whitePoint : kD65;

	auto xy = [](float v) -> UINT16 {           // 0.00002 단위
		return (UINT16)std::clamp(std::lround(v * 50000.0f), 0L, 50000L);
	};
	auto nitsU16 = [](float v) -> UINT16 {
		return (UINT16)std::clamp(std::lround(v), 0L, 65535L);
	};
	const float peak   = m_displayPeak;
	// 장면마다 바뀌는 HDR10+ 값(p.peakNits)이 아니라 정적 값을 쓴다.
	// 메타데이터가 장면마다 바뀌면 모니터가 다시 동기화하며 깜빡일 수 있다.
	const float master = (m.hasMastering && m.maxLuminance > 0.f) ? m.maxLuminance : p.staticPeakNits;
	const float cll    = (m.maxCll > 0.f) ? m.maxCll : p.staticPeakNits;

	DXGI_HDR_METADATA_HDR10 d{};
	d.RedPrimary[0]   = xy(prim[0][0]); d.RedPrimary[1]   = xy(prim[0][1]);
	d.GreenPrimary[0] = xy(prim[1][0]); d.GreenPrimary[1] = xy(prim[1][1]);
	d.BluePrimary[0]  = xy(prim[2][0]); d.BluePrimary[1]  = xy(prim[2][1]);
	d.WhitePoint[0]   = xy(wp[0]);      d.WhitePoint[1]   = xy(wp[1]);
	d.MaxMasteringLuminance = (UINT)std::lround(std::min(master, peak));          // 1 nit 단위
	d.MinMasteringLuminance = (UINT)std::lround(                                   // 0.0001 nit 단위
		(m.hasMastering ? std::clamp(m.minLuminance, 0.f, 10.f) : 0.005f) * 10000.f);
	d.MaxContentLightLevel      = nitsU16(std::min(cll, peak));
	d.MaxFrameAverageLightLevel = (m.maxFall > 0.f)
		? nitsU16(std::min({ m.maxFall, cll, peak })) : 0; // 0 = 알 수 없음 (규격상 허용)

	if (m_metaSent && memcmp(&d, &m_sentMeta, sizeof(d)) == 0) return; // 변화 없음

	ComPtr<IDXGISwapChain4> sc4;
	if (FAILED(m_swapChain.As(&sc4))) return;
	HRESULT hr = sc4->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(d), &d);
	m_sentMeta = d;
	m_metaSent = true; // 실패해도 매 프레임 재시도하지 않음 (값이 바뀌면 다시 시도)

	char msg[256];
	snprintf(msg, sizeof(msg),
		"[Renderer] SetHDRMetaData hr=0x%08lX R(%u,%u) G(%u,%u) B(%u,%u) WP(%u,%u) "
		"L(%u,%u) MaxCLL=%u MaxFALL=%u\n",
		(unsigned long)hr, d.RedPrimary[0], d.RedPrimary[1], d.GreenPrimary[0], d.GreenPrimary[1],
		d.BluePrimary[0], d.BluePrimary[1], d.WhitePoint[0], d.WhitePoint[1],
		d.MaxMasteringLuminance, d.MinMasteringLuminance,
		d.MaxContentLightLevel, d.MaxFrameAverageLightLevel);
	OutputDebugStringA(msg);
}

void VideoRenderer::updateDoviConstants(const VideoPlanes& p) {
	if (!m_doviCb) return;
	if (!p.dovi.enabled && !m_doviActive) return; // 계속 꺼져 있으면 업로드 생략

	DoviCB cb{};
	if (p.dovi.enabled) {
		const DoviParams& d = p.dovi;
		cb.flags[0] = 1.0f;
		for (int i = 0; i < 3; i++) {
			float off = 0.f;
			for (int j = 0; j < 3; j++) {
				cb.nl[i][j] = d.nonlinear[i * 3 + j];
				off += d.nonlinear[i * 3 + j] * d.nonlinearOffset[j];
			}
			cb.nl[i][3] = -off;                       // M·(ycc - offset) = M·ycc - M·offset
			for (int j = 0; j < 3; j++) {             // 고정 LMS→RGB × RPU linear
				double v = 0.0;
				for (int k = 0; k < 3; k++) v += kDoviLms2Rgb[i][k] * d.linear[k * 3 + j];
				cb.lin[i][j] = (float)v;
			}
		}
		for (int c = 0; c < 3; c++) {
			const DoviParams::Comp& cm = d.comp[c];
			const int n = std::clamp(cm.numPivots, 2, 9);
			cb.npiv[c] = (float)n;
			for (int i = 0; i < n; i++) cb.piv[c * 9 + i][0] = cm.pivots[i];
			for (int pc = 0; pc < n - 1; pc++) {
				float* co = cb.coef[c * 8 + pc];
				if (cm.method[pc] == 0) {
					co[0] = cm.poly[pc][0]; co[1] = cm.poly[pc][1]; co[2] = cm.poly[pc][2]; co[3] = 0.f;
				} else {
					const int order = std::clamp(cm.mmrOrder[pc], 1, 3);
					co[0] = cm.mmrConst[pc]; co[1] = (float)order; co[2] = 0.f; co[3] = 1.f;
					for (int o = 0; o < order; o++) {
						float* a = cb.mmr[(c * 8 + pc) * 6 + o * 2];
						float* b = cb.mmr[(c * 8 + pc) * 6 + o * 2 + 1];
						a[0] = cm.mmr[pc][o][0]; a[1] = cm.mmr[pc][o][1]; a[2] = cm.mmr[pc][o][2];
						b[0] = cm.mmr[pc][o][3]; b[1] = cm.mmr[pc][o][4];
						b[2] = cm.mmr[pc][o][5]; b[3] = cm.mmr[pc][o][6];
					}
				}
			}
		}
	}
	D3D11_MAPPED_SUBRESOURCE ms{};
	if (SUCCEEDED(m_context->Map(m_doviCb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
		memcpy(ms.pData, &cb, sizeof(cb));
		m_context->Unmap(m_doviCb.Get(), 0);
		m_doviActive = p.dovi.enabled;
	}
}

void VideoRenderer::updateConstants(const VideoPlanes& p) {
	double kr, kb;
	switch (p.matrix) {
	case 601:  kr = 0.299;  kb = 0.114;  break;
	case 2020: kr = 0.2627; kb = 0.0593; break;
	default:   kr = 0.2126; kb = 0.0722; break; // 709
	}
	const double kg = 1.0 - kr - kb;
	// 제한 범위(16~235 / 16~240) 또는 전체 범위(0~255)를 [0,1]로 펼치는 배율과 오프셋
	const double ys = p.fullRange ? 1.0 : 255.0 / 219.0;
	const double cs = p.fullRange ? 1.0 : 255.0 / 224.0;
	const double yo = p.fullRange ? 0.0 : 16.0 / 255.0;
	const double co = 128.0 / 255.0;

	const double rv = 2.0 * (1.0 - kr);
	const double bu = 2.0 * (1.0 - kb);
	const double gu = 2.0 * kb * (1.0 - kb) / kg;
	const double gv = 2.0 * kr * (1.0 - kr) / kg;

	ConstantsCB cb{};
	auto row = [](float* r, double a, double b, double c, double d) {
		r[0] = (float)a; r[1] = (float)b; r[2] = (float)c; r[3] = (float)d;
	};
	row(cb.m0, ys, 0.0,      rv * cs,  -ys * yo - rv * cs * co);
	row(cb.m1, ys, -gu * cs, -gv * cs, -ys * yo + (gu + gv) * cs * co);
	row(cb.m2, ys, bu * cs,  0.0,      -ys * yo - bu * cs * co);
	cb.params[0] = (p.layout == VideoPlanes::Layout::NV12) ? 1.0f : 0.0f;
	cb.params[1] = p.sampleScale;
	cb.hdr[0] = (p.transfer == VideoPlanes::Transfer::PQ)  ? 1.0f
	          : (p.transfer == VideoPlanes::Transfer::HLG) ? 2.0f : 0.0f;
	cb.hdr[1] = p.peakNits;
	cb.hdr[2] = p.bt2020Primaries ? 1.0f : 0.0f;
	cb.hdr[3] = kSdrReferenceWhiteNits;

	// 출력 모드(outp)는 그릴 때마다 drawLocked()가 채운다
	memcpy(m_cbData, &cb, sizeof(cb));
}

void VideoRenderer::drawLocked(ID3D11RenderTargetView* rtv, int vpW, int vpH, bool letterbox, bool pqOut) {
	if (!rtv || vpW <= 0 || vpH <= 0) return;

	{
		ConstantsCB cb;
		memcpy(&cb, m_cbData, sizeof(cb));
		cb.outp[0] = pqOut ? 1.0f : 0.0f;
		cb.outp[1] = m_displayPeak;
		D3D11_MAPPED_SUBRESOURCE cms{};
		if (FAILED(m_context->Map(m_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &cms))) return;
		memcpy(cms.pData, &cb, sizeof(cb));
		m_context->Unmap(m_cb.Get(), 0);
	}

	float x0 = -1, y0 = -1, x1 = 1, y1 = 1;
	// 네 꼭짓점(BL, BR, TL, TR)의 UV — 기본은 0°
	float uA = 0, vA = 1, uB = 1, vB = 1, uC = 0, vC = 0, uD = 1, vD = 0;
	if (letterbox) {
		// 90/270°는 표시 종횡비의 가로·세로가 바뀜
		int arW = m_texW, arH = m_texH;
		if (m_rotation == 90 || m_rotation == 270) { arW = m_texH; arH = m_texW; }
		calcLetterboxQuad(vpW, vpH, arW, arH, x0, y0, x1, y1);
		switch (m_rotation) {
		case 90:  uA = 1; vA = 1; uB = 1; vB = 0; uC = 0; vC = 1; uD = 0; vD = 0; break;
		case 180: uA = 1; vA = 0; uB = 0; vB = 0; uC = 1; vC = 1; uD = 0; vD = 1; break;
		case 270: uA = 0; vA = 0; uB = 0; vB = 1; uC = 1; vC = 0; uD = 1; vD = 1; break;
		default: break;
		}
	}
	Vertex verts[4] = {
		{ x0, y0, uA, vA }, { x1, y0, uB, vB },
		{ x0, y1, uC, vC }, { x1, y1, uD, vD }
	};
	D3D11_MAPPED_SUBRESOURCE ms{};
	if (FAILED(m_context->Map(m_vb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) return;
	memcpy(ms.pData, verts, sizeof(verts));
	m_context->Unmap(m_vb.Get(), 0);

	D3D11_VIEWPORT vp{ 0, 0, (float)vpW, (float)vpH, 0, 1 };
	m_context->RSSetViewports(1, &vp);

	float clearColor[4] = { 0,0,0,1 };
	m_context->OMSetRenderTargets(1, &rtv, nullptr);
	m_context->ClearRenderTargetView(rtv, clearColor);

	ID3D11ShaderResourceView* srvs[3] = {
		m_planeSrv[0].Get(), m_planeSrv[1].Get(), m_planeSrv[2].Get() };
	m_context->IASetInputLayout(m_layout.Get());
	UINT stride = sizeof(Vertex), offset = 0;
	m_context->IASetVertexBuffers(0, 1, m_vb.GetAddressOf(), &stride, &offset);
	m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
	m_context->VSSetShader(m_vs.Get(), nullptr, 0);
	m_context->PSSetShader(m_ps.Get(), nullptr, 0);
	m_context->PSSetShaderResources(0, 3, srvs);
	ID3D11Buffer* cbs[2] = { m_cb.Get(), m_doviCb.Get() };
	m_context->PSSetConstantBuffers(0, 2, cbs);
	m_context->PSSetSamplers(0, 1, m_sampler.GetAddressOf());
	m_context->OMSetBlendState(m_blend.Get(), nullptr, 0xFFFFFFFF);
	m_context->RSSetState(m_raster.Get());
	m_context->Draw(4, 0);
}

void VideoRenderer::renderFrame(const VideoPlanes& p) {
	if (!m_device || !p.data[0] || p.width <= 0 || p.height <= 0) return;
	std::lock_guard<std::mutex> lk(m_mutex);
	if (!m_rtv) return;
	if (!ensureTextures(p)) return;

	const int bps = p.highBitDepth ? 2 : 1;
	const int cw  = (p.width + 1) / 2;
	const int ch  = (p.height + 1) / 2;
	uploadPlane(m_planeTex[0].Get(), p.data[0], p.pitch[0], p.width * bps, p.height);
	if (p.layout == VideoPlanes::Layout::NV12) {
		uploadPlane(m_planeTex[1].Get(), p.data[1], p.pitch[1], cw * 2 * bps, ch);
	} else {
		uploadPlane(m_planeTex[1].Get(), p.data[1], p.pitch[1], cw * bps, ch);
		uploadPlane(m_planeTex[2].Get(), p.data[2], p.pitch[2], cw * bps, ch);
	}
	updateConstants(p);
	updateDoviConstants(p);
	m_lastMeta     = p.hdrMeta;
	m_lastPeakNits = p.staticPeakNits;
	sendHdrMetadataLocked(p);
	m_hasFrame = true;
	if (m_hdrHwnd && m_hdrSurfaceHidden.exchange(false))
		ShowWindowAsync(m_hdrHwnd, SW_SHOWNA);

	drawLocked(m_rtv.Get(), m_winW, m_winH, true, m_hdrOut);
}

void VideoRenderer::release() {
	if (m_context) m_context->ClearState();
	for (int i = 0; i < 3; i++) { m_planeSrv[i].Reset(); m_planeTex[i].Reset(); }
	m_cb.Reset();
	m_doviCb.Reset();
	m_doviActive = false;
	m_raster.Reset();
	m_blend.Reset();
	m_sampler.Reset();
	m_vb.Reset();
	m_layout.Reset();
	m_ps.Reset();
	m_vs.Reset();
	m_rtv.Reset();
	m_swapChain.Reset();
	if (m_hdrHwnd) {
		if (IsWindow(m_hdrHwnd)) DestroyWindow(m_hdrHwnd);
		m_hdrHwnd = nullptr;
	}
	m_hdrOut = false;
	m_metaSent = false;
	m_context.Reset();
	m_device.Reset();
	m_texW = m_texH = 0;
	m_hasFrame = false;
}

void VideoRenderer::clear() {
	if (!m_context) return;
	std::lock_guard<std::mutex> lk(m_mutex);
	m_hasFrame = false;
	if (m_hdrHwnd && !m_hdrSurfaceHidden.exchange(true))
		ShowWindowAsync(m_hdrHwnd, SW_HIDE);
	float c[4] = { 0,0,0,1 };
	if (m_rtv) {
		m_context->OMSetRenderTargets(1, m_rtv.GetAddressOf(), nullptr);
		m_context->ClearRenderTargetView(m_rtv.Get(), c);
	}
}

void VideoRenderer::present() {
	if (!m_swapChain) return;
	std::lock_guard<std::mutex> lk(m_mutex);
	m_swapChain->Present(1, 0);
}

void VideoRenderer::refresh() {
	if (!m_swapChain) return;
	std::lock_guard<std::mutex> lk(m_mutex);
	// DISCARD 모델은 Present 후 백버퍼 내용이 보장되지 않으므로 다시 그린 뒤 표시.
	// 같은 그림이므로 vsync를 기다릴 필요가 없다 (비디오 스레드를 막지 않음).
	if (m_hasFrame && m_rtv) drawLocked(m_rtv.Get(), m_winW, m_winH, true, m_hdrOut);
	m_swapChain->Present(0, 0);
}

bool VideoRenderer::captureFrame(std::vector<uint8_t>& outRgba, int& outW, int& outH) {
	if (!m_device || !m_context) return false;
	std::lock_guard<std::mutex> lk(m_mutex);
	if (!m_hasFrame || m_texW <= 0 || m_texH <= 0) return false;

	// 원본 크기 RGBA 오프스크린 타깃에 회전 없이 그린 뒤 CPU로 읽는다
	D3D11_TEXTURE2D_DESC td{};
	td.Width      = m_texW;
	td.Height     = m_texH;
	td.MipLevels  = 1;
	td.ArraySize  = 1;
	td.Format     = DXGI_FORMAT_R8G8B8A8_UNORM;
	td.SampleDesc = { 1, 0 };
	td.Usage      = D3D11_USAGE_DEFAULT;
	td.BindFlags  = D3D11_BIND_RENDER_TARGET;
	ComPtr<ID3D11Texture2D> target;
	ComPtr<ID3D11RenderTargetView> targetRtv;
	if (FAILED(m_device->CreateTexture2D(&td, nullptr, &target))) return false;
	if (FAILED(m_device->CreateRenderTargetView(target.Get(), nullptr, &targetRtv))) return false;

	drawLocked(targetRtv.Get(), m_texW, m_texH, false, false); // PNG 캡처는 항상 SDR

	D3D11_TEXTURE2D_DESC sd = td;
	sd.Usage          = D3D11_USAGE_STAGING;
	sd.BindFlags      = 0;
	sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ComPtr<ID3D11Texture2D> staging;
	if (FAILED(m_device->CreateTexture2D(&sd, nullptr, &staging))) return false;
	m_context->CopyResource(staging.Get(), target.Get());

	// 이후 그리기가 백버퍼로 가도록 렌더 타깃 복원
	if (m_rtv) m_context->OMSetRenderTargets(1, m_rtv.GetAddressOf(), nullptr);

	D3D11_MAPPED_SUBRESOURCE mapped{};
	if (FAILED(m_context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;

	outW = m_texW;
	outH = m_texH;
	outRgba.resize((size_t)outW * outH * 4);
	const uint8_t* src = static_cast<const uint8_t*>(mapped.pData);
	for (int y = 0; y < outH; y++)
		memcpy(outRgba.data() + (size_t)y * outW * 4,
			   src + (size_t)y * mapped.RowPitch,
			   (size_t)outW * 4);

	m_context->Unmap(staging.Get(), 0);
	return true;
}
