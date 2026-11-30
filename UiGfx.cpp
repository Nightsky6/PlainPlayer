#include "framework.h"
#include "UiGfx.h"
#include <cmath>
#include <algorithm>

#include <dwmapi.h>

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "dwmapi.lib")

namespace ui {

ID2D1Factory* D2D() {
	static ComPtr<ID2D1Factory> s;
	if (!s) D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, s.GetAddressOf());
	return s.Get();
}

IDWriteFactory* DWrite() {
	static ComPtr<IDWriteFactory> s;
	if (!s) DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
		reinterpret_cast<IUnknown**>(s.GetAddressOf()));
	return s.Get();
}

ComPtr<IDWriteTextFormat> MakeFont(float sizeDip, DWRITE_FONT_WEIGHT weight,
	DWRITE_TEXT_ALIGNMENT align, bool ellipsis)
{
	ComPtr<IDWriteTextFormat> f;
	if (FAILED(DWrite()->CreateTextFormat(L"Segoe UI", nullptr, weight,
			DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, sizeDip, L"ko-kr", &f)))
		return nullptr;
	f->SetTextAlignment(align);
	f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
	f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
	if (ellipsis) {
		DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
		ComPtr<IDWriteInlineObject> sign;
		DWrite()->CreateEllipsisTrimmingSign(f.Get(), &sign);
		f->SetTrimming(&trim, sign.Get());
	}
	return f;
}

// ── LayeredSurface ──
bool LayeredSurface::Ensure(int w, int h) {
	if (m_dc && w == m_w && h == m_h) return true;
	Release();
	if (w <= 0 || h <= 0) return false;

	BITMAPINFO bi{};
	bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
	bi.bmiHeader.biWidth       = w;
	bi.bmiHeader.biHeight      = -h; // top-down
	bi.bmiHeader.biPlanes      = 1;
	bi.bmiHeader.biBitCount    = 32;
	bi.bmiHeader.biCompression = BI_RGB;
	void* bits = nullptr;
	m_dc  = CreateCompatibleDC(nullptr);
	m_bmp = CreateDIBSection(m_dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
	if (!m_dc || !m_bmp) { Release(); return false; }
	m_old = SelectObject(m_dc, m_bmp);

	// 미리 곱한 알파(premultiplied) BGRA — UpdateLayeredWindow(ULW_ALPHA)와 같은 형식
	D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
		D2D1_RENDER_TARGET_TYPE_DEFAULT,
		D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
	if (FAILED(D2D()->CreateDCRenderTarget(&props, &m_rt))) { Release(); return false; }
	m_w = w; m_h = h;
	return true;
}

ID2D1RenderTarget* LayeredSurface::Begin(int w, int h, UINT dpi) {
	if (!Ensure(w, h)) return nullptr;
	RECT rc{ 0, 0, w, h };
	if (FAILED(m_rt->BindDC(m_dc, &rc))) return nullptr;
	m_rt->SetDpi((float)dpi, (float)dpi);
	// 투명 배경에서는 ClearType이 불가능 → 회색조 안티앨리어싱
	m_rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
	m_rt->BeginDraw();
	m_rt->Clear(D2D1::ColorF(0, 0, 0, 0));
	return m_rt.Get();
}

void LayeredSurface::End() {
	if (m_rt && m_rt->EndDraw() == D2DERR_RECREATE_TARGET) Release();
}

void LayeredSurface::Present(HWND hwnd, BYTE alpha) {
	if (!m_dc || !hwnd) return;
	POINT src{ 0, 0 };
	SIZE  sz{ m_w, m_h };
	BLENDFUNCTION bf{ AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA };
	UpdateLayeredWindow(hwnd, nullptr, nullptr, &sz, m_dc, &src, 0, &bf, ULW_ALPHA);
}

void LayeredSurface::Release() {
	m_rt.Reset();
	if (m_dc) {
		if (m_old) SelectObject(m_dc, m_old);
		DeleteDC(m_dc);
	}
	if (m_bmp) DeleteObject(m_bmp);
	m_dc = nullptr; m_bmp = nullptr; m_old = nullptr;
	m_w = m_h = 0;
}

// ── 시간 표시 ──
std::wstring FormatTime(double sec) {
	if (!(sec >= 0.0)) sec = 0.0;
	int s = (int)sec;
	int h = s / 3600, m = (s / 60) % 60;
	s %= 60;
	wchar_t buf[32];
	if (h > 0) swprintf_s(buf, L"%d:%02d:%02d", h, m, s);
	else       swprintf_s(buf, L"%02d:%02d", m, s);
	return buf;
}

// ── 안내 화면 ──
// 오프스크린 비트맵에 Direct2D로 그린 뒤 BitBlt (영상 창은 스왑체인과 공유하므로
// 창에 직접 붙는 D2D 렌더 타깃은 쓰지 않는다)
void PaintIdleScreen(HDC hdc, const RECT& rc, UINT dpi, bool preparing) {
	const int w = rc.right - rc.left, h = rc.bottom - rc.top;
	if (w <= 0 || h <= 0) return;
	static LayeredSurface s_surf; // UI 스레드 전용
	ID2D1RenderTarget* rt = s_surf.Begin(w, h, dpi);
	if (!rt) return;

	const float W = w * 96.0f / dpi, H = h * 96.0f / dpi;
	rt->Clear(Rgba(color::Window));

	// 가운데 은은한 원형 빛
	{
		ComPtr<ID2D1GradientStopCollection> stops;
		D2D1_GRADIENT_STOP gs[2] = {
			{ 0.0f, Rgba(0x24324A, 0.55f) },
			{ 1.0f, Rgba(color::Window, 0.0f) } };
		rt->CreateGradientStopCollection(gs, 2, &stops);
		ComPtr<ID2D1RadialGradientBrush> glow;
		const float r = std::min(W, H) * 0.55f;
		rt->CreateRadialGradientBrush(
			D2D1::RadialGradientBrushProperties(D2D1::Point2F(W / 2, H / 2), {}, r, r),
			stops.Get(), &glow);
		if (glow) rt->FillRectangle(D2D1::RectF(0, 0, W, H), glow.Get());
	}

	ComPtr<ID2D1SolidColorBrush> br;
	rt->CreateSolidColorBrush(Rgba(color::Text), &br);
	const float cx = W / 2, cy = H / 2 - 24;

	if (preparing) {
		// 재생 준비 중: 작은 점 3개 + 문구
		br->SetColor(Rgba(color::Accent));
		for (int i = 0; i < 3; i++)
			rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - 14 + i * 14.f, cy + 14), 3.5f, 3.5f), br.Get());
		br->SetColor(Rgba(color::TextDim));
		auto f = MakeFont(15, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER);
		const wchar_t* t = L"재생 준비 중";
		rt->DrawText(t, (UINT32)wcslen(t), f.Get(), D2D1::RectF(0, cy + 30, W, cy + 60), br.Get());
	} else {
		const float R = 34;
		DrawLogo(rt, cx, cy, R);
		br->SetColor(Rgba(color::Text));

		auto title = MakeFont(22, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
		auto hint  = MakeFont(14, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER);
		const wchar_t* t1 = L"PlainPlayer";
		const wchar_t* t2 = L"동영상을 끌어다 놓거나 클릭해서 여세요  ·  Ctrl+O";
		rt->DrawText(t1, (UINT32)wcslen(t1), title.Get(), D2D1::RectF(0, cy + R + 14, W, cy + R + 46), br.Get());
		br->SetColor(Rgba(color::TextDim));
		rt->DrawText(t2, (UINT32)wcslen(t2), hint.Get(), D2D1::RectF(0, cy + R + 48, W, cy + R + 72), br.Get());
	}
	s_surf.End();
	s_surf.Blit(hdc, rc.left, rc.top); // 불투명 결과를 창 DC로 복사
}

// 앱 아이콘(assets/PlainPlayer.svg)과 같은 모양: 강조색 그라데이션 원 + 둥근 흰 재생 삼각형.
// 좌표는 SVG(지름 240, 256 상자)를 반지름 R에 맞춰 비율로 옮긴 것
void DrawLogo(ID2D1RenderTarget* rt, float cx, float cy, float R) {
	const float k = R / 120.0f;
	const D2D1_ELLIPSE circle = D2D1::Ellipse(D2D1::Point2F(cx, cy), R, R);

	// 원: 왼쪽 위 밝게 → 오른쪽 아래 깊게
	const D2D1_GRADIENT_STOP stops[] = {
		{ 0.0f, Rgba(0x8DBBFF) }, { 0.5f, Rgba(color::Accent) }, { 1.0f, Rgba(0x2F6AD9) } };
	ComPtr<ID2D1GradientStopCollection> sc;
	rt->CreateGradientStopCollection(stops, 3, &sc);
	ComPtr<ID2D1LinearGradientBrush> body;
	if (sc) rt->CreateLinearGradientBrush(
		D2D1::LinearGradientBrushProperties(D2D1::Point2F(cx - 0.70f * R, cy - 0.80f * R),
		                                    D2D1::Point2F(cx + 0.70f * R, cy + 0.90f * R)), sc.Get(), &body);
	if (body) rt->FillEllipse(circle, body.Get());

	// 위쪽 은은한 광택
	const D2D1_GRADIENT_STOP gstops[] = { { 0.0f, Rgba(0xFFFFFF, 0.28f) }, { 1.0f, Rgba(0xFFFFFF, 0.0f) } };
	ComPtr<ID2D1GradientStopCollection> gsc;
	rt->CreateGradientStopCollection(gstops, 2, &gsc);
	ComPtr<ID2D1RadialGradientBrush> gloss;
	if (gsc) rt->CreateRadialGradientBrush(
		D2D1::RadialGradientBrushProperties(D2D1::Point2F(cx - 0.32f * R, cy - 0.64f * R), D2D1::Point2F(0, 0),
		                                    1.6f * R, 1.6f * R), gsc.Get(), &gloss);
	if (gloss) rt->FillEllipse(circle, gloss.Get());

	ComPtr<ID2D1SolidColorBrush> br;
	rt->CreateSolidColorBrush(Rgba(0xFFFFFF, 0.18f), &br);
	if (!br) return;
	rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), R - 1.5f * k, R - 1.5f * k), br.Get(), 3.0f * k);

	// 재생 삼각형 (모서리 둥글게: 같은 색 굵은 선을 둥근 이음으로 덧그림)
	auto triangle = [&](float dy) {
		ComPtr<ID2D1PathGeometry> tri;
		D2D()->CreatePathGeometry(&tri);
		ComPtr<ID2D1GeometrySink> sk;
		if (!tri || FAILED(tri->Open(&sk))) return tri;
		sk->BeginFigure(D2D1::Point2F(cx - 32 * k, cy - 58 * k + dy), D2D1_FIGURE_BEGIN_FILLED);
		const D2D1_POINT_2F pts[2] = { { cx + 58 * k, cy + dy }, { cx - 32 * k, cy + 58 * k + dy } };
		sk->AddLines(pts, 2);
		sk->EndFigure(D2D1_FIGURE_END_CLOSED);
		sk->Close();
		return tri;
	};
	static ComPtr<ID2D1StrokeStyle> round;
	if (!round) D2D()->CreateStrokeStyle(D2D1::StrokeStyleProperties(
		D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND), nullptr, 0, &round);
	// 옅은 그림자
	if (auto sh = triangle(4.0f * k)) {
		br->SetColor(Rgba(0x0B2A66, 0.22f));
		rt->FillGeometry(sh.Get(), br.Get());
		rt->DrawGeometry(sh.Get(), br.Get(), 18.0f * k, round.Get());
	}
	if (auto tri = triangle(0)) {
		br->SetColor(Rgba(0xFFFFFF));
		rt->FillGeometry(tri.Get(), br.Get());
		rt->DrawGeometry(tri.Get(), br.Get(), 18.0f * k, round.Get());
	}
}

DWORD WindowsBuild() {
	using RtlGetVersion_t = LONG (WINAPI*)(OSVERSIONINFOW*);
	static DWORD build = 0;
	if (!build) {
		OSVERSIONINFOW vi{ sizeof(vi) };
		if (auto fn = (RtlGetVersion_t)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"))
			if (fn(&vi) == 0) build = vi.dwBuildNumber;
	}
	return build;
}

void ApplyDarkTitleBar(HWND hwnd) {
	BOOL dark = TRUE;
	DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
	if (WindowsBuild() >= 22000) {
		COLORREF caption = RGB(14, 14, 16), text = RGB(225, 228, 235);
		DwmSetWindowAttribute(hwnd, 35 /* DWMWA_CAPTION_COLOR */, &caption, sizeof(caption));
		DwmSetWindowAttribute(hwnd, 36 /* DWMWA_TEXT_COLOR */, &text, sizeof(text));
	}
}

} // namespace ui
