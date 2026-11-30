#include "framework.h"
#include "InfoDialogs.h"
#include "UiGfx.h"
#include "Resource.h"
#include <windowsx.h>
#include <functional>
#include <vector>
#include <algorithm>
#include <memory>

namespace ui {
namespace {

// ─────────────────────────── 공용 팝업 틀 ───────────────────────────

constexpr float kFooterH = 58;   // 아래 버튼 영역 (DIP)
const wchar_t* kSheetClass = L"PPInfoSheet";

// 내용 그리기. 반환값 = 내용 전체 높이 (스크롤하는 팝업에서만 쓰임, 아니면 0)
using DrawFn = std::function<float(ID2D1RenderTarget*, float W, float H)>;

struct SheetOpts {
	bool scrollable = false;                 // 내용이 길면 휠·키보드·스크롤 막대로 스크롤
	std::wstring extraLabel;                 // 닫기 왼쪽 보조 버튼 (비우면 없음)
	std::function<void(HWND sheet)> onExtra;
};

enum Hit { HitNone = 0, HitClose, HitExtra, HitThumb, HitTrack };

struct Sheet {
	HWND   hwnd = nullptr, owner = nullptr;
	DrawFn draw;
	SheetOpts opt;
	LayeredSurface surf;
	D2D1_RECT_F closeBtn{}, extraBtn{}, thumb{}, track{};
	int    hover = HitNone, press = HitNone;
	bool   closing = false;
	// 스크롤 (DIP)
	float  scroll = 0, contentH = 0, viewH = 0;
	float  dragY = 0, dragScroll = 0;
};

float DipOf(HWND h, int px) { return px * 96.0f / GetDpiForWindow(h); }

void CloseSheet(Sheet* s) {
	if (s->closing) return;
	s->closing = true;
	// 소유 창을 먼저 다시 켜야 포커스가 다른 프로그램으로 넘어가지 않는다
	EnableWindow(s->owner, TRUE);
	SetActiveWindow(s->owner);
	DestroyWindow(s->hwnd);
}

float MaxScroll(const Sheet* s) { return std::max(0.0f, s->contentH - s->viewH); }

void ScrollTo(Sheet* s, float y) {
	const float v = std::clamp(y, 0.0f, MaxScroll(s));
	if (v != s->scroll) { s->scroll = v; InvalidateRect(s->hwnd, nullptr, FALSE); }
}

void PaintButton(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& r,
	const wchar_t* label, bool primary, bool hover, bool press)
{
	static auto fBtn = MakeFont(13.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
	const float a = press ? 0.75f : (hover ? 1.0f : 0.88f);
	if (primary) {   // 강조색 알약
		br->SetColor(Rgba(hover ? color::AccentHi : color::Accent, a));
		rt->FillRoundedRectangle(D2D1::RoundedRect(r, 9, 9), br);
		br->SetColor(Rgba(0x0B1220));
	} else {         // 테두리만 있는 보조 버튼
		br->SetColor(Rgba(color::Accent, hover ? 0.20f : 0.10f));
		rt->FillRoundedRectangle(D2D1::RoundedRect(r, 9, 9), br);
		br->SetColor(Rgba(color::Accent, 0.55f * a));
		rt->DrawRoundedRectangle(D2D1::RoundedRect(r, 9, 9), br, 1.0f);
		br->SetColor(Rgba(color::AccentHi, a));
	}
	rt->DrawText(label, (UINT32)wcslen(label), fBtn.Get(), r, br);
}

void PaintSheet(Sheet* s, HDC hdc) {
	RECT rc; GetClientRect(s->hwnd, &rc);
	const UINT dpi = GetDpiForWindow(s->hwnd);
	ID2D1RenderTarget* rt = s->surf.Begin(rc.right, rc.bottom, dpi);
	if (!rt) return;
	const float W = rc.right * 96.0f / dpi, H = rc.bottom * 96.0f / dpi;
	rt->Clear(Rgba(color::Window));
	ComPtr<ID2D1SolidColorBrush> br;
	rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.07f), &br);
	if (!br) { s->surf.End(); return; }

	s->viewH = H - kFooterH;
	if (s->draw) {
		if (s->opt.scrollable) {
			rt->PushAxisAlignedClip(D2D1::RectF(0, 0, W, s->viewH), D2D1_ANTIALIAS_MODE_ALIASED);
			rt->SetTransform(D2D1::Matrix3x2F::Translation(0, -s->scroll));
			s->contentH = s->draw(rt, W, s->viewH);
			rt->SetTransform(D2D1::Matrix3x2F::Identity());
			rt->PopAxisAlignedClip();
			// 창 크기가 바뀌어 스크롤이 범위를 넘으면 다음 그리기에서 바로잡음
			if (s->scroll > MaxScroll(s)) { s->scroll = MaxScroll(s); InvalidateRect(s->hwnd, nullptr, FALSE); }
			// 스크롤 막대 (얇은 둥근 막대, 마우스를 올리면 진해짐)
			s->thumb = s->track = D2D1::RectF();
			if (s->contentH > s->viewH + 1) {
				const float trackTop = 6, trackH = s->viewH - 12;
				const float thumbH = std::max(36.0f, trackH * s->viewH / s->contentH);
				const float y = trackTop + (trackH - thumbH) * (s->scroll / MaxScroll(s));
				s->track = D2D1::RectF(W - 16, trackTop, W, trackTop + trackH);
				s->thumb = D2D1::RectF(W - 16, y, W, y + thumbH);
				const bool hot = s->hover == HitThumb || s->press == HitThumb;
				const float bw = hot ? 8.0f : 5.0f;
				br->SetColor(D2D1::ColorF(1, 1, 1, hot ? 0.45f : 0.22f));
				rt->FillRoundedRectangle(D2D1::RoundedRect(
					D2D1::RectF(W - 6 - bw, y, W - 6, y + thumbH), bw / 2, bw / 2), br.Get());
				// 위·아래로 내용이 더 있음을 알리는 옅은 그림자
				if (s->scroll > 0.5f) {
					br->SetColor(D2D1::ColorF(0, 0, 0, 0.35f));
					rt->FillRectangle(D2D1::RectF(0, 0, W, 1), br.Get());
				}
			}
		} else {
			s->draw(rt, W, s->viewH);
		}
	}

	// 아래 영역: 구분선 + 버튼
	br->SetColor(D2D1::ColorF(1, 1, 1, 0.07f));
	rt->FillRectangle(D2D1::RectF(0, H - kFooterH, W, H - kFooterH + 1), br.Get());
	s->closeBtn = D2D1::RectF(W - 24 - 96, H - kFooterH / 2 - 17, W - 24, H - kFooterH / 2 + 17);
	PaintButton(rt, br.Get(), s->closeBtn, L"닫기", true, s->hover == HitClose, s->press == HitClose);
	s->extraBtn = D2D1::RectF();
	if (!s->opt.extraLabel.empty()) {
		s->extraBtn = D2D1::RectF(s->closeBtn.left - 10 - 96, s->closeBtn.top, s->closeBtn.left - 10, s->closeBtn.bottom);
		PaintButton(rt, br.Get(), s->extraBtn, s->opt.extraLabel.c_str(), false,
			s->hover == HitExtra, s->press == HitExtra);
	}

	s->surf.End();
	s->surf.Blit(hdc, 0, 0);
}

LRESULT CALLBACK SheetProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
	Sheet* s = reinterpret_cast<Sheet*>(GetWindowLongPtrW(h, GWLP_USERDATA));
	if (msg == WM_NCCREATE) {
		s = static_cast<Sheet*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
		s->hwnd = h;
		SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)s);
	}
	if (!s) return DefWindowProcW(h, msg, wp, lp);

	auto in = [](const D2D1_RECT_F& r, float x, float y) {
		return r.right > r.left && x >= r.left && x < r.right && y >= r.top && y < r.bottom;
	};
	auto hitTest = [&](LPARAM l) {
		const float x = DipOf(h, GET_X_LPARAM(l)), y = DipOf(h, GET_Y_LPARAM(l));
		if (in(s->closeBtn, x, y)) return HitClose;
		if (in(s->extraBtn, x, y)) return HitExtra;
		if (in(s->thumb, x, y))    return HitThumb;
		if (in(s->track, x, y))    return HitTrack;
		return HitNone;
	};
	auto thumbTravel = [&]() {   // 스크롤 막대 손잡이가 움직일 수 있는 거리 (DIP)
		return std::max(1.0f, (s->track.bottom - s->track.top) - (s->thumb.bottom - s->thumb.top));
	};

	switch (msg) {
	case WM_ERASEBKGND: return 1;
	case WM_PAINT: {
		PAINTSTRUCT ps; HDC hdc = BeginPaint(h, &ps);
		PaintSheet(s, hdc);
		EndPaint(h, &ps);
		return 0;
	}
	case WM_MOUSEMOVE: {
		if (s->press == HitThumb) {   // 손잡이 끌기
			const float y = DipOf(h, GET_Y_LPARAM(lp));
			ScrollTo(s, s->dragScroll + (y - s->dragY) * MaxScroll(s) / thumbTravel());
			return 0;
		}
		const int over = hitTest(lp);
		if (over != s->hover) {
			s->hover = over;
			TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, h, 0 };
			TrackMouseEvent(&tme);
			InvalidateRect(h, nullptr, FALSE);
		}
		return 0;
	}
	case WM_MOUSELEAVE:
		if (s->press != HitThumb && (s->hover || s->press)) {
			s->hover = s->press = HitNone;
			InvalidateRect(h, nullptr, FALSE);
		}
		return 0;
	case WM_SETCURSOR:
		if (LOWORD(lp) == HTCLIENT) {
			POINT pt; GetCursorPos(&pt); ScreenToClient(h, &pt);
			const int ht = hitTest(MAKELPARAM(pt.x, pt.y));
			SetCursor(LoadCursor(nullptr, (ht == HitClose || ht == HitExtra) ? IDC_HAND : IDC_ARROW));
			return TRUE;
		}
		break;
	case WM_LBUTTONDOWN: {
		const int ht = hitTest(lp);
		if (ht == HitTrack) {   // 막대 빈 곳 클릭: 한 화면씩
			const float y = DipOf(h, GET_Y_LPARAM(lp));
			ScrollTo(s, s->scroll + (y < s->thumb.top ? -1 : 1) * (s->viewH - 40));
			return 0;
		}
		if (ht != HitNone) {
			s->press = ht;
			s->dragY = DipOf(h, GET_Y_LPARAM(lp));
			s->dragScroll = s->scroll;
			SetCapture(h);
			InvalidateRect(h, nullptr, FALSE);
		}
		return 0;
	}
	case WM_LBUTTONUP:
		if (s->press) {
			const int pressed = s->press;
			s->press = HitNone;
			ReleaseCapture();
			const int ht = hitTest(lp);
			if (pressed == HitClose && ht == HitClose) { CloseSheet(s); return 0; }
			if (pressed == HitExtra && ht == HitExtra && s->opt.onExtra) {
				s->hover = HitNone;
				InvalidateRect(h, nullptr, FALSE);
				s->opt.onExtra(h);
				return 0;
			}
			s->hover = ht;
			InvalidateRect(h, nullptr, FALSE);
		}
		return 0;
	case WM_MOUSEWHEEL:
		if (s->opt.scrollable) {
			UINT lines = 3;
			SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
			ScrollTo(s, s->scroll - GET_WHEEL_DELTA_WPARAM(wp) / 120.0f * 20.0f * std::max(1u, lines));
			return 0;
		}
		break;
	case WM_KEYDOWN:
		if (s->opt.scrollable) {
			const float page = s->viewH - 40;
			switch (wp) {
			case VK_UP:    ScrollTo(s, s->scroll - 40); return 0;
			case VK_DOWN:  ScrollTo(s, s->scroll + 40); return 0;
			case VK_PRIOR: ScrollTo(s, s->scroll - page); return 0;
			case VK_NEXT:
			case VK_SPACE: ScrollTo(s, s->scroll + page); return 0;
			case VK_HOME:  ScrollTo(s, 0); return 0;
			case VK_END:   ScrollTo(s, MaxScroll(s)); return 0;
			}
		}
		if (wp == VK_ESCAPE || wp == VK_RETURN || wp == VK_SPACE) { CloseSheet(s); return 0; }
		break;
	case WM_CLOSE:
		CloseSheet(s);
		return 0;
	case WM_DPICHANGED: {
		const RECT* r = reinterpret_cast<const RECT*>(lp);
		SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
			SWP_NOZORDER | SWP_NOACTIVATE);
		InvalidateRect(h, nullptr, FALSE);
		return 0;
	}
	}
	return DefWindowProcW(h, msg, wp, lp);
}

// 팝업을 만들어 소유 창 가운데에 띄우고, 닫힐 때까지 메시지를 처리한다 (모달)
void RunSheet(HWND owner, const wchar_t* title, float wDip, float contentHDip, DrawFn draw,
	SheetOpts opt = {})
{
	static bool reg = false;
	if (!reg) {
		WNDCLASSEXW wc{ sizeof(wc) };
		wc.lpfnWndProc   = SheetProc;
		wc.hInstance     = GetModuleHandleW(nullptr);
		wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
		wc.hIcon         = (HICON)GetClassLongPtrW(owner, GCLP_HICON);
		wc.lpszClassName = kSheetClass;
		RegisterClassExW(&wc);
		reg = true;
	}
	Sheet sheet;
	sheet.owner = owner;
	sheet.draw  = std::move(draw);
	sheet.opt   = std::move(opt);

	const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
	const DWORD exStyle = WS_EX_DLGMODALFRAME;
	const UINT dpi = GetDpiForWindow(owner);
	RECT r{ 0, 0, Px(wDip, dpi), Px(contentHDip + kFooterH, dpi) };
	AdjustWindowRectExForDpi(&r, style, FALSE, exStyle, dpi);
	int w = r.right - r.left, h = r.bottom - r.top;
	RECT orc; GetWindowRect(owner, &orc);
	// 플레이어 창보다 팝업이 크면 화면 밖으로 나갈 수 있으므로 모니터 작업 영역 안으로
	MONITORINFO mi{ sizeof(mi) };
	const bool haveMon = GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &mi) != 0;
	if (haveMon && sheet.opt.scrollable)   // 스크롤하는 팝업은 작업 영역보다 크지 않게 줄임
		h = std::min<int>(h, (mi.rcWork.bottom - mi.rcWork.top) - Px(40, dpi));
	int x = orc.left + ((orc.right - orc.left) - w) / 2;
	int y = orc.top + ((orc.bottom - orc.top) - h) / 2;
	if (haveMon) {
		const RECT& wa = mi.rcWork;
		x = std::max<int>(wa.left, std::min<int>(x, wa.right - w));
		y = std::max<int>(wa.top, std::min<int>(y, wa.bottom - h));
	}

	HWND hwnd = CreateWindowExW(exStyle, kSheetClass, title, style, x, y, w, h,
		owner, nullptr, GetModuleHandleW(nullptr), &sheet);
	if (!hwnd) return;
	ApplyDarkTitleBar(hwnd);

	EnableWindow(owner, FALSE);
	ShowWindow(hwnd, SW_SHOW);
	SetFocus(hwnd);

	MSG m;
	while (IsWindow(hwnd)) {
		const BOOL got = GetMessageW(&m, nullptr, 0, 0);
		if (got == 0) { PostQuitMessage((int)m.wParam); break; }   // 앱 종료 요청은 바깥 루프로
		if (got == -1) break;
		TranslateMessage(&m);
		DispatchMessageW(&m);
	}
	EnableWindow(owner, TRUE);
}

// ─────────────────────────── 그리기 도우미 ───────────────────────────

ComPtr<IDWriteTextLayout> Layout(const std::wstring& t, IDWriteTextFormat* f) {
	ComPtr<IDWriteTextLayout> lay;
	DWrite()->CreateTextLayout(t.c_str(), (UINT32)t.size(), f, 4000, 100, &lay);
	return lay;
}

float TextWidth(const std::wstring& t, IDWriteTextFormat* f) {
	auto lay = Layout(t, f);
	DWRITE_TEXT_METRICS m{};
	if (lay) lay->GetMetrics(&m);
	return m.widthIncludingTrailingWhitespace;
}

void Text(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const std::wstring& t,
	IDWriteTextFormat* f, D2D1_RECT_F r, D2D1_COLOR_F c)
{
	br->SetColor(c);
	rt->DrawText(t.c_str(), (UINT32)t.size(), f, r, br);
}

// ─────────────────────────── 단축키 ───────────────────────────

// 키 표기: 일반 문자열 = 키 모양, "+" "/" "·" = 구분 기호, "~" 로 시작 = 키가 아닌 설명 단어
struct KeyRow { std::vector<std::wstring> keys; std::wstring desc; };
struct KeySection { std::wstring title; std::vector<KeyRow> rows; };

const std::vector<KeySection>& LeftColumn() {
	static const std::vector<KeySection> s = {
		{ L"재생", {
			{ { L"Space" },                        L"재생 / 일시정지" },
			{ { L"←", L"→" },                      L"5초 뒤로 / 앞으로" },
			{ { L"Shift", L"+", L"←", L"→" },      L"이전 / 다음 챕터" },
			{ { L",", L"." },                      L"한 프레임씩 이동 (일시정지 중)" },
		} },
		{ L"재생 속도", {
			{ { L"C" },                            L"0.1배 빠르게" },
			{ { L"X" },                            L"0.1배 느리게" },
			{ { L"Z", L"/", L"Backspace" },        L"보통 속도 (1.0x)" },
			{ { L"]", L"/", L">" },                L"다음 단계로 빠르게" },
			{ { L"[", L"/", L"<" },                L"이전 단계로 느리게" },
		} },
		{ L"소리", {
			{ { L"↑", L"↓", L"·", L"~휠" },        L"볼륨" },
			{ { L"M" },                            L"음소거" },
		} },
	};
	return s;
}

const std::vector<KeySection>& RightColumn() {
	static const std::vector<KeySection> s = {
		{ L"자막", {
			{ { L"V" },                            L"자막 켜기 / 끄기" },
			{ { L"L" },                            L"다음 자막 트랙" },
			{ { L"G" },                            L"0.1초 앞당기기" },
			{ { L"H" },                            L"0.1초 늦추기" },
			{ { L"Shift", L"+", L"H" },            L"싱크 초기화" },
		} },
		{ L"구간 반복", {
			{ { L"A" },                            L"시작점 지정" },
			{ { L"B" },                            L"끝점 지정" },
		} },
		{ L"화면", {
			{ { L"F", L"/", L"Enter" },            L"전체 화면" },
			{ { L"~더블클릭" },                     L"전체 화면" },
			{ { L"Esc" },                          L"전체 화면 끝내기" },
		} },
		{ L"파일", {
			{ { L"Ctrl", L"+", L"O" },             L"파일 열기" },
			{ { L"Ctrl", L"+", L"S" },             L"화면 캡처 저장" },
			{ { L"F1", L"/", L"?" },               L"이 단축키 목록" },
		} },
	};
	return s;
}

// 1366×768 노트북(작업 영역 ~728px)에서도 들어가도록 높이를 아낀 치수 (전체 약 640 DIP)
constexpr float kSecTitleH = 30, kRowH = 28, kSecGap = 12;
constexpr float kColW = 356, kKeyColW = 150, kPad = 28, kHeaderH = 72;

float ColumnHeight(const std::vector<KeySection>& col) {
	float h = 0;
	for (const auto& sec : col) h += kSecTitleH + sec.rows.size() * kRowH + kSecGap;
	return h - kSecGap;
}

void DrawColumn(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, float x, float y,
	const std::vector<KeySection>& col)
{
	static auto fSec  = MakeFont(12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
	static auto fKey  = MakeFont(12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
	static auto fSep  = MakeFont(12.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER);
	static auto fDesc = MakeFont(13.5f, DWRITE_FONT_WEIGHT_NORMAL);

	for (const auto& sec : col) {
		// 분류 제목: 강조색 + 아래 짧은 선
		Text(rt, br, sec.title, fSec.Get(), D2D1::RectF(x, y, x + kColW, y + 20), Rgba(color::AccentHi));
		br->SetColor(D2D1::ColorF(1, 1, 1, 0.06f));
		rt->FillRectangle(D2D1::RectF(x, y + 23, x + kColW, y + 24), br);
		y += kSecTitleH;

		for (const auto& row : sec.rows) {
			const float cy = y + kRowH / 2;
			float kx = x;
			for (const auto& k : row.keys) {
				if (k == L"+" || k == L"/" || k == L"·") {
					Text(rt, br, k, fSep.Get(), D2D1::RectF(kx, cy - 10, kx + 14, cy + 10), Rgba(color::TextDim, 0.7f));
					kx += 14;
				} else if (!k.empty() && k[0] == L'~') {
					const std::wstring word = k.substr(1);
					const float w = TextWidth(word, fDesc.Get());
					Text(rt, br, word, fDesc.Get(), D2D1::RectF(kx + 2, cy - 11, kx + 2 + w + 4, cy + 11), Rgba(color::TextDim));
					kx += w + 6;
				} else {
					// 키 모양: 둥근 사각형 + 아래쪽 그림자 선
					const float w = std::max(24.0f, TextWidth(k, fKey.Get()) + 16);
					const D2D1_RECT_F key = D2D1::RectF(kx, cy - 11, kx + w, cy + 11);
					br->SetColor(D2D1::ColorF(0, 0, 0, 0.45f));
					rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(key.left, key.top + 2, key.right, key.bottom + 2), 5, 5), br);
					br->SetColor(Rgba(0x2A2C33));
					rt->FillRoundedRectangle(D2D1::RoundedRect(key, 5, 5), br);
					br->SetColor(D2D1::ColorF(1, 1, 1, 0.12f));
					rt->DrawRoundedRectangle(D2D1::RoundedRect(key, 5, 5), br, 1.0f);
					Text(rt, br, k, fKey.Get(), key, Rgba(color::Text));
					kx += w + 4;
				}
			}
			Text(rt, br, row.desc, fDesc.Get(),
				D2D1::RectF(x + kKeyColW, cy - 11, x + kColW, cy + 11), D2D1::ColorF(1, 1, 1, 0.86f));
			y += kRowH;
		}
		y += kSecGap;
	}
}

} // namespace

void ShowShortcutsDialog(HWND owner) {
	const float W = kPad * 2 + kColW * 2 + 36;
	const float contentH = kHeaderH + std::max(ColumnHeight(LeftColumn()), ColumnHeight(RightColumn())) + 18;
	RunSheet(owner, L"단축키", W, contentH, [](ID2D1RenderTarget* rt, float W, float) {
		static auto fTitle = MakeFont(20.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
		static auto fSub   = MakeFont(13.0f, DWRITE_FONT_WEIGHT_NORMAL);
		ComPtr<ID2D1SolidColorBrush> br;
		rt->CreateSolidColorBrush(Rgba(color::Text), &br);
		Text(rt, br.Get(), L"단축키", fTitle.Get(), D2D1::RectF(kPad, 14, W - kPad, 42), Rgba(color::Text));
		Text(rt, br.Get(), L"재생 중 언제든 F1 또는 ? 를 누르면 다시 볼 수 있습니다.", fSub.Get(),
			D2D1::RectF(kPad, 42, W - kPad, 62), Rgba(color::TextDim));
		DrawColumn(rt, br.Get(), kPad, kHeaderH, LeftColumn());
		DrawColumn(rt, br.Get(), kPad + kColW + 36, kHeaderH, RightColumn());
		return 0.0f;
	});
}

// ─────────────────────────── 라이선스 ───────────────────────────

namespace {

// 여러 줄로 감싸지는 글꼴 (공용 MakeFont는 한 줄·세로 가운데용)
ComPtr<IDWriteTextFormat> WrapFont(float size, DWRITE_FONT_WEIGHT weight, const wchar_t* family = L"Segoe UI") {
	ComPtr<IDWriteTextFormat> f;
	if (SUCCEEDED(DWrite()->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
			DWRITE_FONT_STRETCH_NORMAL, size, L"ko-kr", &f))) {
		f->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
		f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
	}
	return f;
}

// 실행 파일에 넣어 둔 GPL v3 전문 (리소스 IDR_LICENSE_GPL = 저장소의 LICENSE 파일)
std::wstring LoadGplText() {
	HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_LICENSE_GPL), RT_RCDATA);
	HGLOBAL mem = res ? LoadResource(nullptr, res) : nullptr;
	const char* data = mem ? static_cast<const char*>(LockResource(mem)) : nullptr;
	const int size = res ? (int)SizeofResource(nullptr, res) : 0;
	if (!data || size <= 0) return L"(GPL 전문을 읽지 못했습니다. https://www.gnu.org/licenses/gpl-3.0.html 을 참고하세요.)";
	const int n = MultiByteToWideChar(CP_UTF8, 0, data, size, nullptr, 0);
	std::wstring w(n, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, data, size, w.data(), n);
	w.erase(std::remove_if(w.begin(), w.end(), [](wchar_t c) { return c == L'\r' || c == L'\f'; }), w.end());
	return w;
}

// FFmpeg 빌드 설정(--enable-xxx)에서 함께 들어간 외부 라이브러리 이름만 골라냄
std::wstring ExternalLibraries(const std::wstring& conf) {
	static const wchar_t* skip[] = {
		L"gpl", L"version3", L"nonfree", L"shared", L"static", L"w32threads", L"pthreads", L"autodetect",
		L"d3d11va", L"d3d12va", L"dxva2", L"cuda", L"cuda-llvm", L"cuvid", L"ffnvcodec", L"nvdec", L"nvenc",
		L"amf", L"opencl", L"vulkan", L"vaapi", L"mediafoundation", L"runtime-cpudetect", L"small",
	};
	std::wstring out;
	size_t p = 0;
	while ((p = conf.find(L"--enable-", p)) != std::wstring::npos) {
		p += 9;
		size_t e = conf.find(L' ', p);
		const std::wstring name = conf.substr(p, (e == std::wstring::npos ? conf.size() : e) - p);
		bool skipIt = name.empty();
		for (const wchar_t* sk : skip) if (name == sk) skipIt = true;
		if (!skipIt) { if (!out.empty()) out += L"  ·  "; out += name; }
	}
	return out.empty() ? L"(없음)" : out;
}

enum class Blk { Title, Lead, Heading, Body, Dim, Mono, Rule, Gap };
struct Block { Blk kind; std::wstring text; };

std::vector<Block> LicenseBlocks(const FfmpegInfo& ff) {
	std::vector<Block> b;
	b.push_back({ Blk::Title, L"라이선스" });
	b.push_back({ Blk::Lead, L"PlainPlayer와, PlainPlayer가 사용하는 구성 요소의 라이선스입니다." });
	b.push_back({ Blk::Rule, L"" });

	b.push_back({ Blk::Heading, L"PlainPlayer  ·  GNU GPL 버전 3 이상" });
	b.push_back({ Blk::Body, L"PlainPlayer는 자유 소프트웨어입니다. 자유 소프트웨어 재단(FSF)이 발표한 GNU 일반 공중 사용 "
		L"허가서(GNU General Public License) 버전 3, 또는 (원하는 경우) 그 이후 버전의 조건에 따라 "
		L"재배포하거나 수정할 수 있습니다." });
	b.push_back({ Blk::Body, L"이 프로그램은 유용하게 쓰이기를 바라며 배포되지만, 상품성이나 특정 목적 적합성에 대한 "
		L"묵시적 보증을 포함해 어떠한 보증도 하지 않습니다. 자세한 내용은 아래의 GNU GPL 전문을 참고하세요." });
	b.push_back({ Blk::Dim, L"© 2026" });
	b.push_back({ Blk::Rule, L"" });

	b.push_back({ Blk::Heading, L"FFmpeg" });
	b.push_back({ Blk::Body, L"버전  " + ff.version });
	b.push_back({ Blk::Body, L"라이선스  " + (ff.license.empty() ? std::wstring(L"(알 수 없음)") : ff.license) +
		L"  (이 프로그램에 연결된 빌드 기준)" });
	std::wstring src = L"FFmpeg는 FFmpeg 개발자들의 저작물이며, 소스 코드는 https://ffmpeg.org 에서 받을 수 있습니다.";
	if (ff.version.find(L"gyan") != std::wstring::npos)
		src += L" 이 빌드는 https://www.gyan.dev/ffmpeg/builds/ 에서 제공된 것입니다.";
	b.push_back({ Blk::Body, src });
	b.push_back({ Blk::Body, L"이 FFmpeg 빌드에는 다음 외부 라이브러리가 함께 들어 있으며, 각 라이브러리는 자체 라이선스를 따릅니다." });
	b.push_back({ Blk::Dim, ExternalLibraries(ff.configuration) });
	b.push_back({ Blk::Rule, L"" });

	b.push_back({ Blk::Heading, L"참고한 공개 자료" });
	b.push_back({ Blk::Body,
		L"•  HDR 톤 매핑: ITU-R BT.2390 (EETF)\n"
		L"•  장면별 동적 HDR 메타데이터 (HDR10+ 형식): SMPTE ST 2094-40\n"
		L"•  단일 레이어 IPT 방식 HDR (Dolby Vision 프로파일 5) 색 재구성: libplacebo (LGPL 2.1 이상)의 공개 구현을 참고해 새로 작성" });
	b.push_back({ Blk::Rule, L"" });

	b.push_back({ Blk::Heading, L"상표" });
	b.push_back({ Blk::Body, L"Dolby, Dolby Vision은 Dolby Laboratories, Inc.의 상표이며, HDR10+는 HDR10+ Technologies, LLC의 "
		L"상표입니다. 이 이름들은 PlainPlayer가 재생할 수 있는 영상 형식을 설명하기 위해서만 사용합니다. "
		L"PlainPlayer는 이 회사들과 관련이 없으며, 이 회사들의 인증이나 보증을 받은 제품이 아닙니다." });
	b.push_back({ Blk::Rule, L"" });

	b.push_back({ Blk::Heading, L"GNU General Public License 버전 3 전문" });
	b.push_back({ Blk::Dim, L"아래는 원문(영어)입니다.  https://www.gnu.org/licenses/gpl-3.0.html" });
	b.push_back({ Blk::Gap, L"" });
	// 전문은 문단(빈 줄) 단위로 나눠, 화면에 보이는 문단만 그림 (스크롤이 가벼워짐)
	const std::wstring gpl = LoadGplText();
	size_t s = 0;
	while (s < gpl.size()) {
		size_t e = gpl.find(L"\n\n", s);
		if (e == std::wstring::npos) e = gpl.size();
		std::wstring para = gpl.substr(s, e - s);
		while (!para.empty() && para.front() == L'\n') para.erase(0, 1);
		if (!para.empty()) b.push_back({ Blk::Mono, para });
		s = e + 2;
	}
	return b;
}

} // namespace

void ShowLicenseDialog(HWND owner, const FfmpegInfo& ff) {
	struct State {
		std::vector<Block> blocks;
		std::vector<ComPtr<IDWriteTextLayout>> layouts;
		std::vector<float> heights;
		float width = -1;
	};
	auto st = std::make_shared<State>();
	st->blocks = LicenseBlocks(ff);

	RunSheet(owner, L"라이선스", 660, 640, [st](ID2D1RenderTarget* rt, float W, float H) -> float {
		static auto fTitle   = WrapFont(20.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
		static auto fLead    = WrapFont(13.0f, DWRITE_FONT_WEIGHT_NORMAL);
		static auto fHeading = WrapFont(15.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
		static auto fBody    = WrapFont(13.0f, DWRITE_FONT_WEIGHT_NORMAL);
		static auto fDim     = WrapFont(12.0f, DWRITE_FONT_WEIGHT_NORMAL);
		static auto fMono    = WrapFont(12.0f, DWRITE_FONT_WEIGHT_NORMAL, L"Consolas");
		constexpr float pad = 30;
		const float textW = W - pad * 2 - 8;   // 오른쪽은 스크롤 막대 자리

		// 폭이 바뀌었을 때만 글자 배치를 다시 계산
		if (st->width != textW) {
			st->width = textW;
			st->layouts.assign(st->blocks.size(), nullptr);
			st->heights.assign(st->blocks.size(), 0);
			for (size_t i = 0; i < st->blocks.size(); i++) {
				const Block& b = st->blocks[i];
				IDWriteTextFormat* f = nullptr;
				switch (b.kind) {
				case Blk::Title:   f = fTitle.Get(); break;
				case Blk::Lead:    f = fLead.Get(); break;
				case Blk::Heading: f = fHeading.Get(); break;
				case Blk::Body:    f = fBody.Get(); break;
				case Blk::Dim:     f = fDim.Get(); break;
				case Blk::Mono:    f = fMono.Get(); break;
				default: break;
				}
				if (!f) { st->heights[i] = (b.kind == Blk::Rule) ? 1.0f : 0.0f; continue; }
				ComPtr<IDWriteTextLayout> lay;
				if (SUCCEEDED(DWrite()->CreateTextLayout(b.text.c_str(), (UINT32)b.text.size(), f, textW, 100000.0f, &lay))) {
					if (b.kind == Blk::Body || b.kind == Blk::Lead)
						lay->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, 20.0f, 15.5f);
					DWRITE_TEXT_METRICS m{};
					lay->GetMetrics(&m);
					st->heights[i] = m.height;
					st->layouts[i] = lay;
				}
			}
		}

		// 지금 화면에 보이는 범위 (스크롤은 변환 행렬로 적용되어 들어옴)
		D2D1_MATRIX_3X2_F tf; rt->GetTransform(&tf);
		const float visTop = -tf._32, visBottom = visTop + H;

		ComPtr<ID2D1SolidColorBrush> br;
		rt->CreateSolidColorBrush(Rgba(color::Text), &br);
		float y = 18;
		for (size_t i = 0; i < st->blocks.size(); i++) {
			const Block& b = st->blocks[i];
			// 블록 앞 여백
			float before = 0, after = 0;
			switch (b.kind) {
			case Blk::Title:   before = 0;  after = 4;  break;
			case Blk::Lead:    after = 18; break;
			case Blk::Heading: before = 4;  after = 8;  break;
			case Blk::Body:    after = 8;  break;
			case Blk::Dim:     after = 8;  break;
			case Blk::Mono:    after = 10; break;
			case Blk::Rule:    before = 10; after = 22; break;
			case Blk::Gap:     after = 6;  break;
			}
			y += before;
			const float h = st->heights[i];
			if (y + h >= visTop && y <= visBottom) {
				if (b.kind == Blk::Rule) {
					br->SetColor(D2D1::ColorF(1, 1, 1, 0.08f));
					rt->FillRectangle(D2D1::RectF(pad, y, pad + textW, y + 1), br.Get());
				} else if (st->layouts[i]) {
					D2D1_COLOR_F c = Rgba(color::Text);
					if (b.kind == Blk::Lead || b.kind == Blk::Dim) c = Rgba(color::TextDim);
					if (b.kind == Blk::Heading) c = Rgba(color::AccentHi);
					if (b.kind == Blk::Body) c = D2D1::ColorF(1, 1, 1, 0.88f);
					if (b.kind == Blk::Mono) c = D2D1::ColorF(1, 1, 1, 0.72f);
					br->SetColor(c);
					rt->DrawTextLayout(D2D1::Point2F(pad, y), st->layouts[i].Get(), br.Get());
				}
			}
			y += h + after;
		}
		return y + 12;
	}, SheetOpts{ true });
}

// ─────────────────────────── 정보 ───────────────────────────

void ShowAboutDialog(HWND owner, const FfmpegInfo& ff) {
	const std::wstring ffmpegVersion = ff.version;
	SheetOpts opt;
	opt.extraLabel = L"라이선스";
	opt.onExtra = [ff](HWND sheet) { ShowLicenseDialog(sheet, ff); };
	RunSheet(owner, L"정보", 440, 330, [ffmpegVersion](ID2D1RenderTarget* rt, float W, float) -> float {
		static auto fTitle = MakeFont(24.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
		static auto fSub   = MakeFont(13.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER);
		static auto fChip  = MakeFont(12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
		ComPtr<ID2D1SolidColorBrush> br;
		rt->CreateSolidColorBrush(Rgba(color::Text), &br);

		const float cx = W / 2;
		DrawLogo(rt, cx, 62, 30);
		Text(rt, br.Get(), L"PlainPlayer", fTitle.Get(), D2D1::RectF(0, 104, W, 136), Rgba(color::Text));
		Text(rt, br.Get(), L"버전 1.0", fSub.Get(), D2D1::RectF(0, 136, W, 156), Rgba(color::TextDim));
		Text(rt, br.Get(), L"FFmpeg · Direct3D 11 · WASAPI 기반 동영상 플레이어", fSub.Get(),
			D2D1::RectF(0, 172, W, 192), D2D1::ColorF(1, 1, 1, 0.86f));

		// 지원 기능: 강조색 테두리 알약 모양으로 두 줄
		const std::vector<std::vector<std::wstring>> lines = {
			{ L"HDR 재생", L"HDR 모니터 출력", L"장면별 밝기 보정" },
			{ L"그림 자막", L"최대 4배속" },
		};
		float y = 206;
		for (const auto& line : lines) {
			std::vector<float> ws;
			float total = 0;
			for (const auto& t : line) { ws.push_back(TextWidth(t, fChip.Get()) + 22); total += ws.back(); }
			total += 8.0f * (line.size() - 1);
			float x = cx - total / 2;
			for (size_t i = 0; i < line.size(); i++) {
				const D2D1_RECT_F r = D2D1::RectF(x, y, x + ws[i], y + 24);
				br->SetColor(Rgba(color::Accent, 0.14f));
				rt->FillRoundedRectangle(D2D1::RoundedRect(r, 12, 12), br.Get());
				br->SetColor(Rgba(color::Accent, 0.55f));
				rt->DrawRoundedRectangle(D2D1::RoundedRect(r, 12, 12), br.Get(), 1.0f);
				Text(rt, br.Get(), line[i], fChip.Get(), r, Rgba(color::AccentHi));
				x += ws[i] + 8;
			}
			y += 32;
		}
		Text(rt, br.Get(), L"FFmpeg " + ffmpegVersion, fSub.Get(), D2D1::RectF(16, 276, W - 16, 296), Rgba(color::TextDim));
		Text(rt, br.Get(), L"© 2026  ·  GNU GPL v3 이상", fSub.Get(), D2D1::RectF(0, 298, W, 318), Rgba(color::TextDim, 0.7f));
		return 0.0f;
	}, std::move(opt));
}

} // namespace ui
