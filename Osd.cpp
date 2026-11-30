#include "framework.h"
#include "Osd.h"
#include <algorithm>

namespace ui {

static constexpr UINT_PTR kHoldTimer = 1;  // 표시 유지 후 페이드 시작
static constexpr UINT_PTR kFadeTimer = 2;
static constexpr UINT     kHoldMs    = 1100;
static const wchar_t*     kClass     = L"PPOsd";

static IDWriteTextFormat* FontOsd() {
	static auto f = MakeFont(16.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
	return f.Get();
}

bool Osd::Create(HWND parent, HINSTANCE inst) {
	static bool reg = false;
	if (!reg) {
		WNDCLASSEXW wc{ sizeof(wc) };
		wc.lpfnWndProc   = WndProc;
		wc.hInstance     = inst;
		wc.lpszClassName = kClass;
		RegisterClassExW(&wc);
		reg = true;
	}
	// WS_EX_TRANSPARENT: 클릭이 아래 영상 창으로 통과
	m_hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT, kClass, nullptr,
		WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 1, 1, parent, nullptr, inst, this);
	return m_hwnd != nullptr;
}

void Osd::Layout(int parentW, int parentH) {
	m_parentW = parentW;
	m_parentH = parentH;
	if (m_hwnd && IsWindowVisible(m_hwnd)) Render();
}

void Osd::Show(const std::wstring& text, double progress) {
	if (!m_hwnd) return;
	m_text = text;
	m_progress = progress;
	m_alpha = 255;
	m_fading = false;
	KillTimer(m_hwnd, kFadeTimer);
	Render();
	SetWindowPos(m_hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
	SetTimer(m_hwnd, kHoldTimer, kHoldMs, nullptr);
}

void Osd::Render() {
	const UINT dpi = GetDpiForWindow(m_hwnd);
	// 글자 폭에 맞춰 창 크기 결정
	ComPtr<IDWriteTextLayout> lay;
	DWrite()->CreateTextLayout(m_text.c_str(), (UINT32)m_text.size(), FontOsd(), 2000, 40, &lay);
	DWRITE_TEXT_METRICS tm{};
	if (lay) lay->GetMetrics(&tm);
	const float wDip = std::max(tm.widthIncludingTrailingWhitespace + 44.0f, m_progress >= 0 ? 180.0f : 0.0f);
	const float hDip = m_progress >= 0 ? 62.0f : 46.0f;
	const int w = Px(wDip, dpi), h = Px(hDip, dpi);

	// 위쪽 가운데 (영상 높이의 9% 지점)
	const int x = (m_parentW - w) / 2, y = std::max(Px(16, dpi), m_parentH * 9 / 100);
	SetWindowPos(m_hwnd, HWND_TOP, x, y, w, h, SWP_NOACTIVATE);

	ID2D1RenderTarget* rt = m_surf.Begin(w, h, dpi);
	if (!rt) return;
	ComPtr<ID2D1SolidColorBrush> br;
	rt->CreateSolidColorBrush(Rgba(color::Surface, 0.86f), &br);
	const D2D1_RECT_F box = D2D1::RectF(0.5f, 0.5f, wDip - 0.5f, hDip - 0.5f);
	rt->FillRoundedRectangle(D2D1::RoundedRect(box, 12, 12), br.Get());
	br->SetColor(D2D1::ColorF(1, 1, 1, 0.08f));
	rt->DrawRoundedRectangle(D2D1::RoundedRect(box, 12, 12), br.Get(), 1.0f);

	br->SetColor(Rgba(color::Text));
	const D2D1_RECT_F tr = D2D1::RectF(0, 0, wDip, m_progress >= 0 ? 40.0f : hDip);
	rt->DrawText(m_text.c_str(), (UINT32)m_text.size(), FontOsd(), tr, br.Get());

	if (m_progress >= 0) {
		const float l = 22, r = wDip - 22, y0 = 44;
		br->SetColor(D2D1::ColorF(1, 1, 1, 0.22f));
		rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(l, y0, r, y0 + 4), 2, 2), br.Get());
		br->SetColor(Rgba(color::Accent));
		const float p = l + (r - l) * (float)std::clamp(m_progress, 0.0, 1.0);
		if (p > l) rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(l, y0, p, y0 + 4), 2, 2), br.Get());
	}
	m_surf.End();
	m_surf.Present(m_hwnd, (BYTE)m_alpha);
}

LRESULT CALLBACK Osd::WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
	Osd* self = nullptr;
	if (msg == WM_NCCREATE) {
		self = static_cast<Osd*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
		SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)self);
	} else {
		self = reinterpret_cast<Osd*>(GetWindowLongPtrW(h, GWLP_USERDATA));
	}
	if (self && msg == WM_TIMER) {
		if (wp == kHoldTimer) {
			KillTimer(h, kHoldTimer);
			self->m_fading = true;
			SetTimer(h, kFadeTimer, 15, nullptr);
		} else if (wp == kFadeTimer) {
			self->m_alpha = std::max(self->m_alpha - 26, 0);  // 약 150ms
			self->m_surf.Present(h, (BYTE)self->m_alpha);
			if (self->m_alpha == 0) {
				KillTimer(h, kFadeTimer);
				ShowWindow(h, SW_HIDE);
			}
		}
		return 0;
	}
	if (msg == WM_ERASEBKGND) return 1;
	if (msg == WM_PAINT) { PAINTSTRUCT ps; BeginPaint(h, &ps); EndPaint(h, &ps); return 0; }
	if (msg == WM_NCHITTEST) return HTTRANSPARENT;
	return DefWindowProcW(h, msg, wp, lp);
}

} // namespace ui
