#include "framework.h"
#include "InfoDialogs.h"
#include "UiGfx.h"
#include <windowsx.h>
#include <functional>
#include <vector>
#include <algorithm>

namespace ui {
namespace {

// ─────────────────────────── 공용 팝업 틀 ───────────────────────────

constexpr float kFooterH = 58;   // 아래 "닫기" 버튼 영역 (DIP)
const wchar_t* kSheetClass = L"PPInfoSheet";

using DrawFn = std::function<void(ID2D1RenderTarget*, float W, float H)>;

struct Sheet {
	HWND   hwnd = nullptr, owner = nullptr;
	DrawFn draw;
	LayeredSurface surf;
	D2D1_RECT_F closeBtn{};
	bool   hover = false, press = false;
	bool   closing = false;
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

void PaintSheet(Sheet* s, HDC hdc) {
	RECT rc; GetClientRect(s->hwnd, &rc);
	const UINT dpi = GetDpiForWindow(s->hwnd);
	ID2D1RenderTarget* rt = s->surf.Begin(rc.right, rc.bottom, dpi);
	if (!rt) return;
	const float W = rc.right * 96.0f / dpi, H = rc.bottom * 96.0f / dpi;
	rt->Clear(Rgba(color::Window));

	if (s->draw) s->draw(rt, W, H - kFooterH);

	// 아래 영역: 구분선 + 닫기 버튼 (강조색 알약 모양)
	ComPtr<ID2D1SolidColorBrush> br;
	rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.07f), &br);
	rt->FillRectangle(D2D1::RectF(0, H - kFooterH, W, H - kFooterH + 1), br.Get());
	s->closeBtn = D2D1::RectF(W - 24 - 96, H - kFooterH / 2 - 17, W - 24, H - kFooterH / 2 + 17);
	const float a = s->press ? 0.75f : (s->hover ? 1.0f : 0.88f);
	br->SetColor(Rgba(s->hover ? color::AccentHi : color::Accent, a));
	rt->FillRoundedRectangle(D2D1::RoundedRect(s->closeBtn, 9, 9), br.Get());
	static auto fBtn = MakeFont(13.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
	br->SetColor(Rgba(0x0B1220));
	const wchar_t* t = L"닫기";
	rt->DrawText(t, (UINT32)wcslen(t), fBtn.Get(), s->closeBtn, br.Get());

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

	auto inClose = [&](LPARAM l) {
		const float x = DipOf(h, GET_X_LPARAM(l)), y = DipOf(h, GET_Y_LPARAM(l));
		const auto& r = s->closeBtn;
		return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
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
		const bool over = inClose(lp);
		if (over != s->hover) {
			s->hover = over;
			TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, h, 0 };
			TrackMouseEvent(&tme);
			InvalidateRect(h, nullptr, FALSE);
		}
		return 0;
	}
	case WM_MOUSELEAVE:
		if (s->hover || s->press) { s->hover = s->press = false; InvalidateRect(h, nullptr, FALSE); }
		return 0;
	case WM_SETCURSOR:
		if (LOWORD(lp) == HTCLIENT) {
			POINT pt; GetCursorPos(&pt); ScreenToClient(h, &pt);
			SetCursor(LoadCursor(nullptr, inClose(MAKELPARAM(pt.x, pt.y)) ? IDC_HAND : IDC_ARROW));
			return TRUE;
		}
		break;
	case WM_LBUTTONDOWN:
		if (inClose(lp)) { s->press = true; SetCapture(h); InvalidateRect(h, nullptr, FALSE); }
		return 0;
	case WM_LBUTTONUP:
		if (s->press) {
			s->press = false;
			ReleaseCapture();
			if (inClose(lp)) { CloseSheet(s); return 0; }
			InvalidateRect(h, nullptr, FALSE);
		}
		return 0;
	case WM_KEYDOWN:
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
void RunSheet(HWND owner, const wchar_t* title, float wDip, float contentHDip, DrawFn draw) {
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

	const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
	const DWORD exStyle = WS_EX_DLGMODALFRAME;
	const UINT dpi = GetDpiForWindow(owner);
	RECT r{ 0, 0, Px(wDip, dpi), Px(contentHDip + kFooterH, dpi) };
	AdjustWindowRectExForDpi(&r, style, FALSE, exStyle, dpi);
	const int w = r.right - r.left, h = r.bottom - r.top;
	RECT orc; GetWindowRect(owner, &orc);
	int x = orc.left + ((orc.right - orc.left) - w) / 2;
	int y = orc.top + ((orc.bottom - orc.top) - h) / 2;
	// 플레이어 창보다 팝업이 크면 화면 밖으로 나갈 수 있으므로 모니터 작업 영역 안으로
	MONITORINFO mi{ sizeof(mi) };
	if (GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &mi)) {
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
	});
}

// ─────────────────────────── 정보 ───────────────────────────

void ShowAboutDialog(HWND owner, const std::wstring& ffmpegVersion) {
	RunSheet(owner, L"정보", 440, 330, [ffmpegVersion](ID2D1RenderTarget* rt, float W, float) {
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
			{ L"HDR10", L"HDR10+", L"Dolby Vision 5" },
			{ L"HDR 모니터 출력", L"최대 4배속" },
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
		Text(rt, br.Get(), L"© 2026", fSub.Get(), D2D1::RectF(0, 298, W, 318), Rgba(color::TextDim, 0.7f));
	});
}

} // namespace ui
