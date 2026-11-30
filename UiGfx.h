#pragma once
// UiGfx — Direct2D/DirectWrite로 UI를 그리기 위한 공용 도구
//
// 컨트롤바·OSD 같은 오버레이는 "레이어드 자식 창"이다. 32비트 투명 비트맵(DIB)에
// Direct2D로 안티앨리어싱해서 그린 뒤 UpdateLayeredWindow로 영상 위에 합성한다.
// (영상 스왑체인과 같은 창을 쓰지 않으므로 SDR/HDR 출력 방식과 무관하게 위에 표시됨)
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <string>

using Microsoft::WRL::ComPtr;

namespace ui {

// ── 공용 팩토리 (UI 스레드 전용, 처음 쓸 때 생성) ──
ID2D1Factory*   D2D();
IDWriteFactory* DWrite();

// ── 색상 ──
inline D2D1_COLOR_F Rgba(UINT32 rgb, float a = 1.0f) {
	return D2D1::ColorF(((rgb >> 16) & 0xFF) / 255.f, ((rgb >> 8) & 0xFF) / 255.f,
	                    (rgb & 0xFF) / 255.f, a);
}

// 디자인 팔레트
namespace color {
	constexpr UINT32 Accent    = 0x5B9CF6; // 강조 (재생 구간, 활성 상태)
	constexpr UINT32 AccentHi  = 0x8DBBFF;
	constexpr UINT32 Text      = 0xFFFFFF;
	constexpr UINT32 TextDim   = 0xB4B9C3;
	constexpr UINT32 Marker    = 0xF5B544; // A-B 구간
	constexpr UINT32 Surface   = 0x1C1D21; // OSD·말풍선 배경
	constexpr UINT32 Window    = 0x0E0E10; // 창 배경
}

// 글꼴: Segoe UI 계열 (한글은 DirectWrite 글꼴 대체로 맑은 고딕이 자동 사용됨)
ComPtr<IDWriteTextFormat> MakeFont(float sizeDip, DWRITE_FONT_WEIGHT weight,
	DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING,
	bool ellipsis = false);

// ── 레이어드 창용 그리기 표면 ──
// 사용: if (auto* rt = s.Begin(w, h, dpi)) { ...그리기... s.End(); s.Present(hwnd, alpha); }
class LayeredSurface {
public:
	~LayeredSurface() { Release(); }
	// 픽셀 크기 w×h 표면을 준비하고 그리기 시작. 좌표는 DIP(= px * 96 / dpi)
	ID2D1RenderTarget* Begin(int w, int h, UINT dpi);
	void End();
	// UpdateLayeredWindow로 창에 반영. alpha = 창 전체 불투명도 (페이드용)
	void Present(HWND hwnd, BYTE alpha = 255);
	// 불투명하게 그린 표면을 일반 DC에 복사 (안내 화면용)
	void Blit(HDC dst, int x, int y) const {
		if (m_dc) BitBlt(dst, x, y, m_w, m_h, m_dc, 0, 0, SRCCOPY);
	}
	int  Width()  const { return m_w; }
	int  Height() const { return m_h; }
	void Release();

private:
	bool Ensure(int w, int h);
	HDC     m_dc   = nullptr;
	HBITMAP m_bmp  = nullptr;
	HGDIOBJ m_old  = nullptr;
	int     m_w = 0, m_h = 0;
	ComPtr<ID2D1DCRenderTarget> m_rt;
};

// DPI 도우미
inline float Scale(UINT dpi) { return dpi / 96.0f; }
inline int   Px(float dip, UINT dpi) { return (int)(dip * dpi / 96.0f + 0.5f); }

// 파일이 열려 있지 않을 때의 안내 화면 / 재생 준비 중 화면 (GDI DC에 그림)
void PaintIdleScreen(HDC hdc, const RECT& rc, UINT dpi, bool preparing);

// 앱 로고 (강조색 원 + 재생 삼각형). 안내 화면·정보 창 공용
void DrawLogo(ID2D1RenderTarget* rt, float cx, float cy, float radius);

// Windows 빌드 번호 (기능 지원 여부 판단용)
DWORD WindowsBuild();
// 제목 표시줄을 어둡게 (Windows 10 2004+ 공식 속성, Windows 11은 색까지 지정)
void ApplyDarkTitleBar(HWND hwnd);

// 시간 표시 (1:02:03 / 02:03)
std::wstring FormatTime(double sec);

} // namespace ui
