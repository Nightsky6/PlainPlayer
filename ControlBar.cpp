#include "framework.h"
#include "ControlBar.h"
#include <windowsx.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <algorithm>
#include <cmath>

#pragma comment(lib, "uxtheme.lib")

namespace ui {

// ── 치수 (DIP) ──
static constexpr float kBarH    = 104;  // 전체 높이 (위쪽은 그라데이션 + 말풍선 공간)
static constexpr float kSeekY   = 60;   // 바닥에서 시크바 중심까지
static constexpr float kRowY    = 26;   // 바닥에서 버튼 줄 중심까지
static constexpr float kMargin  = 14;
static constexpr float kTimeW   = 64;
static constexpr float kBtn     = 36;   // 아이콘 버튼 크기
static constexpr UINT_PTR kFadeTimer = 1;

static const wchar_t* kClass = L"PPControlBar";

// 글꼴은 DIP 단위라 DPI와 무관 → 한 번만 생성
static IDWriteTextFormat* FontTime()   { static auto f = MakeFont(12.5f, DWRITE_FONT_WEIGHT_NORMAL);   return f.Get(); }
static IDWriteTextFormat* FontTimeR()  { static auto f = MakeFont(12.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING); return f.Get(); }
static IDWriteTextFormat* FontTitle()  { static auto f = MakeFont(13.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, true); return f.Get(); }
static IDWriteTextFormat* FontPill()   { static auto f = MakeFont(12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER); return f.Get(); }
static IDWriteTextFormat* FontCC()     { static auto f = MakeFont(8.5f,  DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER); return f.Get(); }
static IDWriteTextFormat* FontBubble() { static auto f = MakeFont(12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER); return f.Get(); }

static bool SameState(const BarState& a, const BarState& b) {
	return a.hasMedia == b.hasMedia && a.playing == b.playing &&
		a.pos == b.pos && a.dur == b.dur && a.volume == b.volume && a.muted == b.muted &&
		a.speed == b.speed && a.abA == b.abA && a.abB == b.abB &&
		a.subsAvailable == b.subsAvailable && a.subsOn == b.subsOn &&
		a.fullscreen == b.fullscreen && a.title == b.title &&
		a.chapters.size() == b.chapters.size();
}

bool ControlBar::Create(HWND parent, HINSTANCE inst) {
	static bool reg = false;
	if (!reg) {
		WNDCLASSEXW wc{ sizeof(wc) };
		wc.style         = CS_DBLCLKS;
		wc.lpfnWndProc   = WndProc;
		wc.hInstance     = inst;
		wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
		wc.lpszClassName = kClass;
		RegisterClassExW(&wc);
		reg = true;
	}
	m_hwnd = CreateWindowExW(WS_EX_LAYERED, kClass, nullptr,
		WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 1, 1, parent, nullptr, inst, this);
	if (!m_hwnd) return false;
	m_dpi = GetDpiForWindow(m_hwnd);

	// 툴팁 (Windows 10+의 어두운 테마 적용)
	m_tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
		WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
		CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
		m_hwnd, nullptr, inst, nullptr);
	if (m_tip) {
		SetWindowTheme(m_tip, L"DarkMode_Explorer", nullptr);
		SendMessageW(m_tip, TTM_SETDELAYTIME, TTDT_INITIAL, 500);
	}
	m_alpha = m_targetAlpha = 0;
	return true;
}

int ControlBar::HeightPx() const { return Px(kBarH, m_dpi); }

void ControlBar::Layout(int parentW, int parentH) {
	if (!m_hwnd) return;
	m_dpi = GetDpiForWindow(m_hwnd);
	const int h = HeightPx();
	SetWindowPos(m_hwnd, HWND_TOP, 0, parentH - h, std::max(parentW, 1), h, SWP_NOACTIVATE);
	ComputeLayout();
	UpdateTooltips();
	Redraw();
}

void ControlBar::ComputeLayout() {
	RECT rc{}; GetClientRect(m_hwnd, &rc);
	m_W = Dip(rc.right); m_H = Dip(rc.bottom);
	const float sy = m_H - kSeekY, ry = m_H - kRowY;

	m_timeL = D2D1::RectF(kMargin, sy - 10, kMargin + kTimeW, sy + 10);
	m_timeR = D2D1::RectF(m_W - kMargin - kTimeW, sy - 10, m_W - kMargin, sy + 10);
	m_track = D2D1::RectF(m_timeL.right + 8, sy - 2, m_timeR.left - 8, sy + 2);

	m_hits.clear();
	m_hits.push_back({ Elem::Seek, D2D1::RectF(m_track.left - 6, sy - 12, m_track.right + 6, sy + 12) });

	auto btn = [&](Elem e, float x, float w = kBtn) {
		m_hits.push_back({ e, D2D1::RectF(x, ry - kBtn / 2, x + w, ry + kBtn / 2) });
	};

	// 창이 좁으면 덜 중요한 요소부터 뺀다: 볼륨 막대 → 구간 반복 → 정지 → 배속
	// (재생, 음소거, 자막, 전체 화면, 메뉴는 항상 표시)
	bool showVol = true, showAB = true, showStop = true, showSpeed = true;
	const size_t seekHits = m_hits.size();
	float x = 0, rx = 0;
	for (int pass = 0; pass < 5; pass++) {
		m_hits.resize(seekHits);
		x = kMargin - 6;
		btn(Elem::Play, x);  x += kBtn + 2;
		if (showStop) { btn(Elem::Stop, x); x += kBtn + 2; }
		x += 6;
		btn(Elem::Mute, x);  x += kBtn;
		if (showVol) {
			m_vol = D2D1::RectF(x + 4, ry - 1.5f, x + 80, ry + 1.5f);
			m_hits.push_back({ Elem::Volume, D2D1::RectF(x, ry - 12, x + 86, ry + 12) });
			x += 92;
		}
		rx = m_W - kMargin + 6;
		rx -= kBtn;      btn(Elem::More, rx);
		rx -= kBtn + 2;  btn(Elem::Fullscreen, rx);
		rx -= kBtn + 2;  btn(Elem::Subs, rx);
		if (showAB)    { rx -= 48 + 4; btn(Elem::AB, rx, 48); }
		if (showSpeed) { rx -= 54 + 2; btn(Elem::Speed, rx, 54); }

		if (rx - x >= 8) break;              // 겹치지 않음
		if      (showVol)   showVol = false;
		else if (showAB)    showAB = false;
		else if (showStop)  showStop = false;
		else if (showSpeed) showSpeed = false;
	}
	// 남는 가운데 공간에 파일 제목 (좁으면 Render에서 생략)
	m_title = D2D1::RectF(x + 12, ry - 12, rx - 12, ry + 12);
}

ControlBar::Elem ControlBar::HitTest(float x, float y) const {
	for (const auto& h : m_hits)
		if (x >= h.r.left && x < h.r.right && y >= h.r.top && y < h.r.bottom) return h.e;
	return Elem::None;
}

double ControlBar::SeekSecAt(float x) const {
	const float w = m_track.right - m_track.left;
	if (w <= 0 || m_st.dur <= 0) return 0.0;
	return std::clamp((x - m_track.left) / w, 0.0f, 1.0f) * m_st.dur;
}

int ControlBar::VolumeAt(float x) const {
	const float w = m_vol.right - m_vol.left;
	if (w <= 0) return m_st.volume;
	return (int)std::lround(std::clamp((x - m_vol.left) / w, 0.0f, 1.0f) * 100.0f);
}

void ControlBar::SetState(const BarState& s) {
	const bool changed = !SameState(s, m_st);
	m_st = s;
	if (changed) Redraw();
}

void ControlBar::Show(bool show) {
	if (!m_hwnd) return;
	const int target = show ? 255 : 0;
	if (target == m_targetAlpha) return;
	m_targetAlpha = target;
	if (show) {
		Render();                        // 최신 상태로 그린 뒤 나타남
		ShowWindow(m_hwnd, SW_SHOWNA);
	} else if (m_tip) {
		SendMessageW(m_tip, TTM_POP, 0, 0);
	}
	SetTimer(m_hwnd, kFadeTimer, 15, nullptr);
}

void ControlBar::Redraw() {
	if (m_hwnd && m_alpha > 0) Render();
}

void ControlBar::UpdateTooltips() {
	if (!m_tip) return;
	static const Elem kTipElems[] = { Elem::Play, Elem::Stop, Elem::Mute, Elem::Volume,
		Elem::Speed, Elem::AB, Elem::Subs, Elem::Fullscreen, Elem::More };
	const float s = Scale(m_dpi);
	for (Elem e : kTipElems) {
		TOOLINFOW ti{ sizeof(ti) };
		ti.uFlags   = TTF_SUBCLASS;
		ti.hwnd     = m_hwnd;
		ti.uId      = (UINT_PTR)e;
		ti.lpszText = LPSTR_TEXTCALLBACKW;
		ti.rect     = {};          // 좁은 창에서 숨겨진 요소는 빈 영역 → 툴팁 안 뜸
		for (const auto& h : m_hits)
			if (h.e == e)
				ti.rect = { (LONG)(h.r.left * s), (LONG)(h.r.top * s), (LONG)(h.r.right * s), (LONG)(h.r.bottom * s) };
		SendMessageW(m_tip, m_tipsAdded ? TTM_NEWTOOLRECTW : TTM_ADDTOOLW, 0, (LPARAM)&ti);
	}
	m_tipsAdded = true;
}

std::wstring ControlBar::TooltipText(Elem e) const {
	switch (e) {
	case Elem::Play:       return m_st.playing ? L"일시정지 (Space)" : L"재생 (Space)";
	case Elem::Stop:       return L"정지";
	case Elem::Mute:       return m_st.muted ? L"음소거 해제 (M)" : L"음소거 (M)";
	case Elem::Volume:     { wchar_t b[48]; swprintf_s(b, L"볼륨 %d%%  (↑↓ · 휠)", m_st.volume); return b; }
	case Elem::Speed:      return L"재생 속도 — 클릭: 다음 단계 ([ ])  ·  X / C: 0.1배씩  ·  Z: 보통 속도";
	case Elem::AB:
		if (m_st.abA < 0)  return L"구간 반복: 시작점 지정 (A)";
		if (m_st.abB < 0)  return L"구간 반복: 끝점 지정 (B)";
		return L"구간 반복 해제";
	case Elem::Subs:       return m_st.subsAvailable ? (m_st.subsOn ? L"자막 끄기 (V)" : L"자막 켜기 (V)") : L"자막 없음";
	case Elem::Fullscreen: return m_st.fullscreen ? L"전체 화면 종료 (F · Esc)" : L"전체 화면 (F)";
	case Elem::More:       return L"메뉴";
	default:               return L"";
	}
}

// ─────────────────────────── 그리기 ───────────────────────────

static ComPtr<ID2D1PathGeometry> Poly(const D2D1_POINT_2F* pts, int n) {
	ComPtr<ID2D1PathGeometry> g;
	D2D()->CreatePathGeometry(&g);
	ComPtr<ID2D1GeometrySink> s;
	g->Open(&s);
	s->BeginFigure(pts[0], D2D1_FIGURE_BEGIN_FILLED);
	s->AddLines(pts + 1, n - 1);
	s->EndFigure(D2D1_FIGURE_END_CLOSED);
	s->Close();
	return g;
}

static void DrawSpeaker(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, float cx, float cy,
	int volume, bool muted)
{
	const D2D1_POINT_2F body[] = {
		{ cx - 9, cy - 3.5f }, { cx - 5, cy - 3.5f }, { cx + 0.5f, cy - 8 },
		{ cx + 0.5f, cy + 8 }, { cx - 5, cy + 3.5f }, { cx - 9, cy + 3.5f } };
	rt->FillGeometry(Poly(body, 6).Get(), br);

	ComPtr<ID2D1StrokeStyle> round;
	D2D()->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
		D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND), nullptr, 0, &round);
	if (muted || volume == 0) {
		rt->DrawLine({ cx + 4, cy - 4 }, { cx + 10, cy + 4 }, br, 1.8f, round.Get());
		rt->DrawLine({ cx + 10, cy - 4 }, { cx + 4, cy + 4 }, br, 1.8f, round.Get());
		return;
	}
	auto arc = [&](float r) {
		ComPtr<ID2D1PathGeometry> g;
		D2D()->CreatePathGeometry(&g);
		ComPtr<ID2D1GeometrySink> s;
		g->Open(&s);
		const float a = 0.80f; // 호의 반각 (라디안)
		s->BeginFigure({ cx + 1 + r * cosf(a), cy - r * sinf(a) }, D2D1_FIGURE_BEGIN_HOLLOW);
		s->AddArc(D2D1::ArcSegment({ cx + 1 + r * cosf(a), cy + r * sinf(a) }, { r, r }, 0,
			D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
		s->EndFigure(D2D1_FIGURE_END_OPEN);
		s->Close();
		rt->DrawGeometry(g.Get(), br, 1.8f, round.Get());
	};
	arc(5);
	if (volume > 50) arc(9);
}

static void DrawFullscreen(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, float cx, float cy, bool exit) {
	ComPtr<ID2D1StrokeStyle> round;
	D2D()->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
		D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND), nullptr, 0, &round);
	// 네 모서리 꺾쇠. 전체 화면 진입: 바깥 모서리에서 안쪽으로 / 종료: 가운데 근처에서 바깥쪽으로
	const float l = 4.5f;
	const float d = exit ? 2.5f : 7.5f;          // 꺾쇠 꼭짓점의 중심 거리
	const float dir = exit ? 1.0f : -1.0f;        // 선이 뻗는 방향 (바깥 +, 안쪽 −)
	for (int sx = -1; sx <= 1; sx += 2) for (int sy = -1; sy <= 1; sy += 2) {
		const D2D1_POINT_2F c{ cx + sx * d, cy + sy * d };
		rt->DrawLine(c, { c.x + dir * sx * l, c.y }, br, 1.8f, round.Get());
		rt->DrawLine(c, { c.x, c.y + dir * sy * l }, br, 1.8f, round.Get());
	}
}

void ControlBar::Render() {
	if (!m_hwnd) return;
	RECT rc{}; GetClientRect(m_hwnd, &rc);
	ID2D1RenderTarget* rt = m_surf.Begin(rc.right, rc.bottom, m_dpi);
	if (!rt) return;
	const float W = m_W, H = m_H;
	const float sy = H - kSeekY, ry = H - kRowY;

	// 아래쪽이 짙어지는 그라데이션 배경
	{
		D2D1_GRADIENT_STOP gs[3] = {
			{ 0.00f, D2D1::ColorF(0, 0, 0, 0.00f) },
			{ 0.40f, D2D1::ColorF(0, 0, 0, 0.38f) },
			{ 1.00f, D2D1::ColorF(0, 0, 0, 0.82f) } };
		ComPtr<ID2D1GradientStopCollection> stops;
		rt->CreateGradientStopCollection(gs, 3, &stops);
		ComPtr<ID2D1LinearGradientBrush> grad;
		rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({ 0, 0 }, { 0, H }), stops.Get(), &grad);
		rt->FillRectangle(D2D1::RectF(0, 0, W, H), grad.Get());
	}

	ComPtr<ID2D1SolidColorBrush> br;
	rt->CreateSolidColorBrush(Rgba(color::Text), &br);
	auto text = [&](const std::wstring& t, IDWriteTextFormat* f, const D2D1_RECT_F& r, D2D1_COLOR_F c) {
		br->SetColor(c);
		rt->DrawText(t.c_str(), (UINT32)t.size(), f, r, br.Get());
	};
	auto hoverBg = [&](Elem e, const D2D1_RECT_F& r, bool pill) {
		if (m_hover != e && m_press != e) return;
		br->SetColor(D2D1::ColorF(1, 1, 1, m_press == e ? 0.22f : 0.13f));
		if (pill) rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + 2, r.top + 6, r.right - 2, r.bottom - 6), 8, 8), br.Get());
		else      rt->FillEllipse(D2D1::Ellipse({ (r.left + r.right) / 2, (r.top + r.bottom) / 2 }, 17, 17), br.Get());
	};

	// ── 시크바 ──
	const double shownPos = (m_drag == Elem::Seek) ? m_dragSec : m_st.pos;
	const bool seekActive = (m_hover == Elem::Seek || m_drag == Elem::Seek);
	const float th = seekActive ? 3.0f : 2.0f; // 트랙 반 두께
	const float tw = m_track.right - m_track.left;
	auto xFor = [&](double sec) {
		return m_track.left + (m_st.dur > 0 ? (float)std::clamp(sec / m_st.dur, 0.0, 1.0) : 0.f) * tw;
	};
	if (tw > 0) {
		const D2D1_RECT_F full = D2D1::RectF(m_track.left, sy - th, m_track.right, sy + th);
		br->SetColor(D2D1::ColorF(1, 1, 1, 0.28f));
		rt->FillRoundedRectangle(D2D1::RoundedRect(full, th, th), br.Get());

		// A-B 구간
		if (m_st.abA >= 0) {
			const float a = xFor(m_st.abA), b = (m_st.abB >= 0) ? xFor(m_st.abB) : a + 3;
			br->SetColor(Rgba(color::Marker, 0.65f));
			rt->FillRectangle(D2D1::RectF(a, sy - th - 1.5f, std::max(b, a + 3), sy + th + 1.5f), br.Get());
		}
		// 재생된 구간
		const float px = xFor(shownPos);
		if (px > m_track.left) {
			br->SetColor(Rgba(color::Accent));
			rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(m_track.left, sy - th, px, sy + th), th, th), br.Get());
		}
		// 챕터 경계: 트랙에 작은 틈
		br->SetColor(D2D1::ColorF(0, 0, 0, 0.75f));
		for (size_t i = 1; i < m_st.chapters.size(); i++) {
			const float cx = xFor(m_st.chapters[i].first);
			rt->FillRectangle(D2D1::RectF(cx - 1, sy - th - 0.5f, cx + 1, sy + th + 0.5f), br.Get());
		}
		// 손잡이 (호버·드래그 중에만)
		if (seekActive) {
			br->SetColor(D2D1::ColorF(0, 0, 0, 0.35f));
			rt->FillEllipse(D2D1::Ellipse({ px, sy + 0.5f }, 8.5f, 8.5f), br.Get());
			br->SetColor(Rgba(color::Text));
			rt->FillEllipse(D2D1::Ellipse({ px, sy }, 7, 7), br.Get());
		}
		// 말풍선: 가리키는 시간 + 챕터 제목
		if (seekActive && m_st.dur > 0) {
			const double sec = (m_drag == Elem::Seek) ? m_dragSec : SeekSecAt(m_hoverX);
			std::wstring label = FormatTime(sec);
			for (int i = (int)m_st.chapters.size() - 1; i >= 0; --i) {
				if (sec >= m_st.chapters[i].first) {
					if (!m_st.chapters[i].second.empty()) label += L"  ·  " + m_st.chapters[i].second;
					break;
				}
			}
			ComPtr<IDWriteTextLayout> lay;
			DWrite()->CreateTextLayout(label.c_str(), (UINT32)label.size(), FontBubble(), 600, 24, &lay);
			DWRITE_TEXT_METRICS tm{};
			if (lay) lay->GetMetrics(&tm);
			const float bw = tm.widthIncludingTrailingWhitespace + 18, bh = 24;
			const float bx = std::clamp((m_drag == Elem::Seek ? xFor(m_dragSec) : m_hoverX) - bw / 2, 6.0f, W - bw - 6);
			const D2D1_RECT_F bub = D2D1::RectF(bx, sy - 16 - bh, bx + bw, sy - 16);
			br->SetColor(Rgba(color::Surface, 0.94f));
			rt->FillRoundedRectangle(D2D1::RoundedRect(bub, 6, 6), br.Get());
			text(label, FontBubble(), bub, Rgba(color::Text));
		}
	}
	text(FormatTime(shownPos), FontTime(), m_timeL, D2D1::ColorF(1, 1, 1, 0.92f));
	text(FormatTime(m_st.dur), FontTimeR(), m_timeR, D2D1::ColorF(1, 1, 1, 0.62f));

	// ── 버튼 줄 ──
	for (const auto& h : m_hits) {
		const float cx = (h.r.left + h.r.right) / 2, cy = ry;
		switch (h.e) {
		case Elem::Play: {
			hoverBg(h.e, h.r, false);
			br->SetColor(Rgba(color::Text));
			if (m_st.playing) {
				rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 6.5f, cy - 8, cx - 2, cy + 8), 1.2f, 1.2f), br.Get());
				rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx + 2, cy - 8, cx + 6.5f, cy + 8), 1.2f, 1.2f), br.Get());
			} else {
				const D2D1_POINT_2F tri[] = { { cx - 5.5f, cy - 8.5f }, { cx + 9, cy }, { cx - 5.5f, cy + 8.5f } };
				rt->FillGeometry(Poly(tri, 3).Get(), br.Get());
			}
			break;
		}
		case Elem::Stop:
			hoverBg(h.e, h.r, false);
			br->SetColor(Rgba(color::Text));
			rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 6.5f, cy - 6.5f, cx + 6.5f, cy + 6.5f), 1.5f, 1.5f), br.Get());
			break;
		case Elem::Mute:
			hoverBg(h.e, h.r, false);
			br->SetColor(Rgba(color::Text));
			DrawSpeaker(rt, br.Get(), cx, cy, m_st.volume, m_st.muted);
			break;
		case Elem::Volume: {
			const float vw = m_vol.right - m_vol.left;
			const float vx = m_vol.left + vw * (m_st.muted ? 0.f : m_st.volume / 100.f);
			br->SetColor(D2D1::ColorF(1, 1, 1, 0.28f));
			rt->FillRoundedRectangle(D2D1::RoundedRect(m_vol, 1.5f, 1.5f), br.Get());
			br->SetColor(Rgba(color::Text));
			rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(m_vol.left, m_vol.top, vx, m_vol.bottom), 1.5f, 1.5f), br.Get());
			if (m_hover == Elem::Volume || m_drag == Elem::Volume)
				rt->FillEllipse(D2D1::Ellipse({ vx, ry }, 6, 6), br.Get());
			break;
		}
		case Elem::Speed: {
			hoverBg(h.e, h.r, true);
			wchar_t b[16]; swprintf_s(b, L"%.3gx", m_st.speed);
			text(b, FontPill(), h.r, m_st.speed != 1.0 ? Rgba(color::AccentHi) : Rgba(color::Text));
			break;
		}
		case Elem::AB: {
			hoverBg(h.e, h.r, true);
			const bool active = m_st.abA >= 0 && m_st.abB >= 0;
			if (active) {
				br->SetColor(Rgba(color::Marker, 0.22f));
				rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(h.r.left + 2, h.r.top + 6, h.r.right - 2, h.r.bottom - 6), 8, 8), br.Get());
			}
			const wchar_t* t = (m_st.abA >= 0 && m_st.abB < 0) ? L"A–" : L"A–B";
			text(t, FontPill(), h.r, m_st.abA >= 0 ? Rgba(color::Marker) : D2D1::ColorF(1, 1, 1, 0.85f));
			break;
		}
		case Elem::Subs: {
			hoverBg(h.e, h.r, false);
			const float a = !m_st.subsAvailable ? 0.30f : (m_st.subsOn ? 1.0f : 0.50f);
			br->SetColor(D2D1::ColorF(1, 1, 1, a));
			const D2D1_RECT_F box = D2D1::RectF(cx - 9.5f, cy - 7, cx + 9.5f, cy + 7);
			rt->DrawRoundedRectangle(D2D1::RoundedRect(box, 2.5f, 2.5f), br.Get(), 1.6f);
			text(L"CC", FontCC(), box, D2D1::ColorF(1, 1, 1, a));
			if (m_st.subsAvailable && m_st.subsOn) {   // 켜져 있으면 아래 강조선
				br->SetColor(Rgba(color::Accent));
				rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 6, cy + 10, cx + 6, cy + 12), 1, 1), br.Get());
			}
			break;
		}
		case Elem::Fullscreen:
			hoverBg(h.e, h.r, false);
			br->SetColor(Rgba(color::Text));
			DrawFullscreen(rt, br.Get(), cx, cy, m_st.fullscreen);
			break;
		case Elem::More:
			hoverBg(h.e, h.r, false);
			br->SetColor(Rgba(color::Text));
			for (int i = -1; i <= 1; i++)
				rt->FillEllipse(D2D1::Ellipse({ cx + i * 6.0f, cy }, 1.9f, 1.9f), br.Get());
			break;
		default: break;
		}
	}

	// 파일 제목
	if (m_title.right - m_title.left > 40)
		text(m_st.title, FontTitle(), m_title, D2D1::ColorF(1, 1, 1, 0.80f));

	m_surf.End();
	m_surf.Present(m_hwnd, (BYTE)m_alpha);
}

// ─────────────────────────── 입력 ───────────────────────────

LRESULT CALLBACK ControlBar::WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
	ControlBar* self = nullptr;
	if (msg == WM_NCCREATE) {
		self = static_cast<ControlBar*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
		SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)self);
		self->m_hwnd = h;
	} else {
		self = reinterpret_cast<ControlBar*>(GetWindowLongPtrW(h, GWLP_USERDATA));
	}
	if (self) return self->Handle(msg, wp, lp);
	return DefWindowProcW(h, msg, wp, lp);
}

LRESULT ControlBar::Handle(UINT msg, WPARAM wp, LPARAM lp) {
	auto toCmd = [](Elem e) {
		switch (e) {
		case Elem::Play:       return BarCmd::PlayPause;
		case Elem::Stop:       return BarCmd::Stop;
		case Elem::Mute:       return BarCmd::Mute;
		case Elem::Speed:      return BarCmd::Speed;
		case Elem::AB:         return BarCmd::AB;
		case Elem::Subs:       return BarCmd::Subtitles;
		case Elem::Fullscreen: return BarCmd::Fullscreen;
		default:               return BarCmd::More;
		}
	};
	switch (msg) {
	case WM_ERASEBKGND: return 1;
	case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(m_hwnd, &ps); EndPaint(m_hwnd, &ps); return 0; }

	case WM_TIMER:
		if (wp == kFadeTimer) {
			const int step = 34;     // 약 120ms에 걸쳐 페이드
			m_alpha = (m_alpha < m_targetAlpha) ? std::min(m_alpha + step, m_targetAlpha)
			                                    : std::max(m_alpha - step, m_targetAlpha);
			m_surf.Present(m_hwnd, (BYTE)m_alpha);
			if (m_alpha == m_targetAlpha) {
				KillTimer(m_hwnd, kFadeTimer);
				if (m_alpha == 0) ShowWindow(m_hwnd, SW_HIDE); // 숨으면 클릭도 통과
			}
		}
		return 0;

	case WM_MOUSEMOVE: {
		const float x = Dip(GET_X_LPARAM(lp)), y = Dip(GET_Y_LPARAM(lp));
		if (!m_mouseInside) {
			m_mouseInside = true;
			TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, m_hwnd, 0 };
			TrackMouseEvent(&tme);
		}
		if (onActivity) onActivity();
		if (m_drag == Elem::Seek) {
			m_dragSec = SeekSecAt(x);
			if (onSeekMove) onSeekMove(m_dragSec);
			Redraw();
			return 0;
		}
		if (m_drag == Elem::Volume) {
			const int v = VolumeAt(x);
			if (onVolume) onVolume(v);
			return 0;
		}
		const Elem e = HitTest(x, y);
		const bool redraw = (e != m_hover) || (e == Elem::Seek && x != m_hoverX);
		m_hover = e;
		m_hoverX = x;
		if (redraw) Redraw();
		return 0;
	}
	case WM_MOUSELEAVE:
		m_mouseInside = false;
		if (m_hover != Elem::None) { m_hover = Elem::None; Redraw(); }
		return 0;

	case WM_LBUTTONDOWN:
	case WM_LBUTTONDBLCLK: {
		const float x = Dip(GET_X_LPARAM(lp)), y = Dip(GET_Y_LPARAM(lp));
		const Elem e = HitTest(x, y);
		if (e == Elem::None) {            // 빈 그라데이션 영역 → 영상 창이 처리 (더블클릭 전체화면 등)
			if (onPassThrough) onPassThrough(msg, wp, lp);
			return 0;
		}
		if (m_tip) SendMessageW(m_tip, TTM_POP, 0, 0);
		SetCapture(m_hwnd);
		if (e == Elem::Seek) {
			m_drag = Elem::Seek;
			m_dragSec = SeekSecAt(x);
			if (onSeekBegin) onSeekBegin(m_dragSec);
		} else if (e == Elem::Volume) {
			m_drag = Elem::Volume;
			if (onVolume) onVolume(VolumeAt(x));
		} else {
			m_press = e;
		}
		Redraw();
		return 0;
	}
	case WM_LBUTTONUP: {
		const float x = Dip(GET_X_LPARAM(lp)), y = Dip(GET_Y_LPARAM(lp));
		const Elem drag = m_drag, press = m_press;
		m_drag = Elem::None;              // ReleaseCapture가 보낼 WM_CAPTURECHANGED에서 중복 처리 방지
		m_press = Elem::None;
		ReleaseCapture();
		if (drag == Elem::Seek) {
			m_dragSec = SeekSecAt(x);
			if (onSeekEnd) onSeekEnd(m_dragSec);
		} else if (press != Elem::None && HitTest(x, y) == press && onCommand) {
			onCommand(toCmd(press));
		}
		m_hover = HitTest(x, y);
		Redraw();
		return 0;
	}
	case WM_CAPTURECHANGED:
		// 드래그 도중 캡처를 잃음(다른 창이 가져감 등) → 마지막 위치로 마무리
		if ((HWND)lp != m_hwnd) {
			if (m_drag == Elem::Seek) { m_drag = Elem::None; if (onSeekEnd) onSeekEnd(m_dragSec); }
			m_drag = Elem::None; m_press = Elem::None;
			Redraw();
		}
		return 0;

	case WM_RBUTTONUP:
	case WM_RBUTTONDOWN:
	case WM_MBUTTONUP:
		if (onPassThrough) onPassThrough(msg, wp, lp);
		return 0;

	case WM_NOTIFY: {
		auto* hdr = reinterpret_cast<NMHDR*>(lp);
		if (hdr->hwndFrom == m_tip && hdr->code == TTN_GETDISPINFOW) {
			auto* di = reinterpret_cast<NMTTDISPINFOW*>(lp);
			static wchar_t buf[128];
			wcsncpy_s(buf, TooltipText((Elem)di->hdr.idFrom).c_str(), _TRUNCATE);
			di->lpszText = buf;
			return 0;
		}
		break;
	}
	case WM_DPICHANGED_AFTERPARENT:
		m_dpi = GetDpiForWindow(m_hwnd);
		return 0;
	}
	return DefWindowProcW(m_hwnd, msg, wp, lp);
}

} // namespace ui
