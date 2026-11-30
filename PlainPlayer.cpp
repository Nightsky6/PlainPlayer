// PlainPlayer.cpp — FFmpeg + D3D11 + WASAPI + WinAPI 동영상 플레이어

#include "framework.h"
#include "PlainPlayer.h"
#include "Player.h"
#include "SubtitleParser.h"
#include <commdlg.h>
#include <windowsx.h>
#include <commctrl.h>
#include <string>
#include <algorithm>
#include <vector>
#include <sstream>
#include <timeapi.h>

#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "Comdlg32.lib")
#pragma comment(lib, "Comctl32.lib")

// ──────────────────────────────────────────────
// 상수
// ──────────────────────────────────────────────
#define MAX_LOADSTRING   100
#define CTRL_H           84   // 오버레이 컨트롤바 높이
#define SEEK_H           6    // 시크바 트랙 높이
#define BTN_W            76
#define BTN_H            34
#define VOL_W            88
#define TIMER_HIDE       1    // 자동 숨김 타이머 ID
#define TIMER_SEEK       2    // 시크바 부드러운 갱신 타이머 ID
#define TIMER_SUBOSD     3    // 자막 싱크 OSD 자동 숨김
#define HIDE_DELAY_MS    3000 // 3초 후 숨김
#define SEEK_INTERVAL_MS 33   // ~30fps 시크바 갱신

// 다크 테마 색상
#define CLR_BG      RGB(15,15,15)
#define CLR_BAR_TOP RGB(28,28,28)    // 컨트롤바 상단 (그라데이션 효과용)
#define CLR_BTN     RGB(38,38,42)
#define CLR_BTN_HOV RGB(58,58,68)
#define CLR_BTN_TXT RGB(235,235,235)
#define CLR_BTN_BDR RGB(70,70,80)    // 버튼 테두리
#define CLR_TRACK   RGB(55,55,60)
#define CLR_FILL    RGB(91,156,246)  // 재생 구간 강조색 (부드러운 블루)
#define CLR_FILL2   RGB(120,180,255) // 썸 강조색
#define CLR_THUMB   RGB(210,225,255)
#define CLR_TIME    RGB(210,215,225)
#define CLR_FNAME   RGB(150,155,165)
#define CLR_ACCENT  RGB(91,156,246)  // 상단 accent 라인

// 컨트롤 ID
#define ID_BTN_OPEN      201
#define ID_BTN_PLAY      202
#define ID_BTN_STOP      203
#define ID_SEEK          204
#define ID_VOL           205
#define ID_BTN_MUTE      207
#define ID_BTN_SPEED     208
#define WM_UPDATE_UI    (WM_USER + 1)
#define WM_UPDATE_SUB   (WM_USER + 2)  // 자막 갱신

// 자막 메뉴 ID
#define ID_MENU_SUB_OPEN   301
#define ID_MENU_SUB_TOGGLE 302

// ──────────────────────────────────────────────
// 전역 변수
// ──────────────────────────────────────────────
static HINSTANCE  g_hInst;
static WCHAR      g_szTitle[MAX_LOADSTRING];
static WCHAR      g_szClass[MAX_LOADSTRING];

static HWND  g_hMain     = nullptr;
static HWND  g_hVideo    = nullptr;   // D3D11 렌더 대상
static HWND  g_hBtnOpen  = nullptr;
static HWND  g_hBtnPlay  = nullptr;
static HWND  g_hBtnStop  = nullptr;
static HWND  g_hSeek     = nullptr;   // trackbar
static HWND  g_hVol      = nullptr;   // trackbar
static HWND  g_hTimeLabel= nullptr;
static HWND  g_hCtrlBar  = nullptr;   // 오버레이 컨트롤바 창
static HWND  g_hFNameLabel= nullptr;  // 파일명 레이블
static HWND  g_hVolIcon  = nullptr;   // 🔊 레이블
static HWND  g_hBtnMute  = nullptr;   // 음소거 버튼
static HWND  g_hBtnSpeed = nullptr;   // 속도 버튼
static HWND  g_hBtnA     = nullptr;   // A-B: A 마커 버튼
static HWND  g_hBtnB     = nullptr;   // A-B: B 마커 버튼
static HWND  g_hSubWnd   = nullptr;   // 자막 오버레이 창

static Player g_player;
static bool   g_seekDragging  = false;
static bool   g_seekWasPlaying = false; // 드래그 시작 전 재생 중이었는지
static double g_seekPendingPos  = -1.0; // 클릭 seek 목표 위치 (-1 = 없음)
static int    g_seekPendingTick = 0;    // pending 경과 tick 수 (타임아웃용)
static bool   g_fullscreen    = false;
static bool   g_ctrlVisible   = true;
static bool   g_muted         = false;
static int    g_prevVol       = 80;
static RECT   g_savedWinRect{};

static DWORD  g_lastSeekTick = 0;
static double g_dragTargetSec = -1.0;

static WNDPROC g_seekOrigProc = nullptr; // 시크바 서브클래스용
static WNDPROC g_volOrigProc  = nullptr; // 볼륨바 서브클래스용

// 자막 상태
static std::vector<SubtitleEntry> g_subtitles;
static bool        g_subEnabled  = true;   // 자막 표시 여부
static std::wstring g_subCurrent;           // 현재 표시 중인 자막 텍스트
static double       g_subOffset = 0.0;    // 자막 싱크 오프셋(초). + = 늦춤, − = 당김
static std::wstring g_subOsdText;           // OSD로 잠깐 띄울 문구
static bool         g_subOsdActive = false; // OSD 표시 중 여부
static HFONT        g_hFontSub   = nullptr; // 자막 폰트

// 챕터 정보
static std::vector<ChapterInfo> g_chapters;

// 재생 준비 중 오버레이 표시 여부
static std::atomic<bool> g_prebuffering{ false };

static HFONT  g_hFontBtn  = nullptr;   // 버튼 폰트
static HFONT  g_hFontTime = nullptr;   // 시간 레이블 폰트
static HFONT  g_hFontFName= nullptr;   // 파일명 폰트

// 버튼 호버 상태
static bool g_hovOpen = false, g_hovPlay = false, g_hovStop = false, g_hovMute = false, g_hovSpeed = false;
static bool g_hovA = false, g_hovB = false;

// A-B 구간 반복
static double g_abA      = -1.0;   // A 마커 (초), -1 = 미설정
static double g_abB      = -1.0;   // B 마커 (초), -1 = 미설정
static bool   g_abActive = false;  // A·B 모두 설정됐을 때 true

// 재생 속도 단계
static const double SPEED_STEPS[] = { 0.5, 0.75, 1.0, 1.25, 1.5, 2.0 };
static const int    SPEED_COUNT   = 6;
static int          g_speedIdx    = 2; // 기본 1.0x

// 시간 표시 문자열 (STATIC 대신 WM_PAINT에서 직접 그림)
static std::wstring g_timeStr = L"00:00 / 00:00";

// onProgress UI 갱신 스로틀 타임스탬프
static std::chrono::steady_clock::time_point g_lastUIUpdate{};

// 시크바 스케일 (틱/초) — 영상 길이에 따라 동적으로 결정
//  < 10분  → 100  (0.01초 정밀도)
//  < 1시간 →  10  (0.1초)
//  < 3시간 →   2  (0.5초)
//  3시간+  →   1  (1초)
static int g_seekScale = 10;

static int CalcSeekScale(double dur) {
    if (dur <   600.0) return 100;
    if (dur <  3600.0) return  10;
    if (dur < 10800.0) return   2;
    return 1;
}

// ──────────────────────────────────────────────
// GDI 브러시 캐시 (고정 색상 — 앱 수명 동안 재사용)
// ──────────────────────────────────────────────
static HBRUSH g_brBg      = nullptr; // CLR_BG
static HBRUSH g_brTrack   = nullptr; // CLR_TRACK
static HBRUSH g_brFill    = nullptr; // CLR_FILL
static HBRUSH g_brThumb   = nullptr; // CLR_THUMB
static HBRUSH g_brBtn     = nullptr; // CLR_BTN
static HBRUSH g_brBtnHov  = nullptr; // CLR_BTN_HOV

// ──────────────────────────────────────────────
// MRU (최근 파일)
// ──────────────────────────────────────────────
static const int       MRU_MAX   = 10;
static const LPCWSTR   MRU_REGKEY = L"Software\\PlainPlayer\\RecentFiles";
static std::vector<std::wstring> g_mruList;

// ──────────────────────────────────────────────
// 재생 위치 기억 (Resume)
// ──────────────────────────────────────────────
static const int     RESUME_MAX    = 50;
static const LPCWSTR RESUME_REGKEY = L"Software\\PlainPlayer\\ResumePos";
static std::wstring  g_currentPath; // 현재 열린 파일 경로

// ──────────────────────────────────────────────
// 유틸 함수
// ──────────────────────────────────────────────
static std::wstring FormatTime(double sec) {
    int s = (int)sec;
    int m = s / 60; s %= 60;
    int h = m / 60; m %= 60;
    WCHAR buf[32];
    if (h > 0) swprintf_s(buf, L"%d:%02d:%02d", h, m, s);
    else       swprintf_s(buf, L"%02d:%02d", m, s);
    return buf;
}

// 컨트롤바 표시/숨김
static void ShowCtrlBar(bool show) {
    if (!g_hCtrlBar) return;
    if (show == g_ctrlVisible) return;
    if (show) {
        // 보여줄 때: 정상 repaint 허용
        SetWindowPos(g_hCtrlBar, nullptr, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    } else {
        // 숨길 때: SWP_NOREDRAW로 부모 창 불필요한 repaint 억제
        SetWindowPos(g_hCtrlBar, nullptr, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_HIDEWINDOW | SWP_NOREDRAW);
    }
    g_ctrlVisible = show;
}

// HDR 출력 중에는 영상이 flip-model 스왑체인으로 DWM에서 따로 합성되어, 일반 자식 창인
// 컨트롤바(부모 창 GDI 표면에 그려짐)를 덮어버린다. 레이어드 창으로 바꾸면 컨트롤바가
// 자기 표면을 갖게 되어 영상 위에 정상적으로 표시된다. SDR 출력에선 원래대로 되돌림.
static void ApplyHdrOverlayMode() {
    if (!g_hCtrlBar) return;
    bool hdr = g_player.isHdrOutput();
    LONG ex = GetWindowLongW(g_hCtrlBar, GWL_EXSTYLE);
    bool layered = (ex & WS_EX_LAYERED) != 0;
    if (hdr == layered) return;
    if (hdr) {
        SetWindowLongW(g_hCtrlBar, GWL_EXSTYLE, ex | WS_EX_LAYERED);
        SetLayeredWindowAttributes(g_hCtrlBar, 0, 255, LWA_ALPHA);
    } else {
        SetWindowLongW(g_hCtrlBar, GWL_EXSTYLE, ex & ~WS_EX_LAYERED);
    }
    RedrawWindow(g_hCtrlBar, nullptr, nullptr,
        RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
}

// 시간 문자열 갱신 — 시간 영역만 선택적으로 무효화 (버튼 깜빡임 방지)
static void UpdateTimeStr(double pos, double dur) {
    g_timeStr = FormatTime(pos) + L" / " + FormatTime(dur);
    if (!g_hCtrlBar) return;
    // g_hTimeLabel 위치를 기준으로 컨트롤바 내 시간 영역만 무효화
    if (g_hTimeLabel) {
        RECT wr; GetWindowRect(g_hTimeLabel, &wr);
        POINT pt = { wr.left, wr.top };
        ScreenToClient(g_hCtrlBar, &pt);
        RECT timeRc = { pt.x, pt.y,
                        pt.x + (wr.right - wr.left),
                        pt.y + (wr.bottom - wr.top) };
        InvalidateRect(g_hCtrlBar, &timeRc, FALSE);
    } else {
        InvalidateRect(g_hCtrlBar, nullptr, FALSE);
    }
}

// 시크바 위치(0~range)를 계산해 즉시 seek 수행
static void DoSeekFromBar(bool resumePlay) {
    if (!g_hSeek) return;
    int pos = (int)SendMessage(g_hSeek, TBM_GETPOS, 0, 0);
    double sec = pos / (double)g_seekScale;
    g_seekPendingPos  = sec;  // prebuffer 완료까지 이 위치를 슬라이더에 표시
    g_seekPendingTick = 0;
    g_player.seek(sec);
    UpdateTimeStr(sec, g_player.duration());
    if (resumePlay) {
        g_player.play();
        SetWindowTextW(g_hBtnPlay, L"⏸ 일시정지");
    }
}

// 배속 인덱스를 적용하고 버튼 텍스트까지 갱신 (버튼 클릭·단축키 공용)
static void ApplySpeedIndex(int idx) {
    g_speedIdx = (idx % SPEED_COUNT + SPEED_COUNT) % SPEED_COUNT; // 음수도 순환
    double spd = SPEED_STEPS[g_speedIdx];
    g_player.setSpeed(spd);
    WCHAR spdTxt[16];
    swprintf_s(spdTxt, L"%.2gx", spd);
    if (g_hBtnSpeed) {
        SetWindowTextW(g_hBtnSpeed, spdTxt);
        InvalidateRect(g_hBtnSpeed, nullptr, FALSE);
    }
}

static void DoSeekTo(double sec) {
    sec = std::max(0.0, std::min(sec, g_player.duration()));
    g_seekPendingPos  = sec;
    g_seekPendingTick = 0;
    g_player.seek(sec);
    UpdateTimeStr(sec, g_player.duration());
    if (g_hSeek) {
        SendMessage(g_hSeek, TBM_SETPOS, TRUE, (int)(sec * g_seekScale));
        InvalidateRect(g_hSeek, nullptr, FALSE);
    }
}

// 커스텀 시크바/볼륨바 공용 그리기 함수 (메모리 DC 더블버퍼링, 백버퍼 캐싱)
static void DrawTrackBar(HWND hWnd, bool isSeek) {
    RECT rc; GetClientRect(hWnd, &rc);
    int W = rc.right, H = rc.bottom;
    int range = (int)SendMessage(hWnd, TBM_GETRANGEMAX, 0, 0);
    int pos   = (int)SendMessage(hWnd, TBM_GETPOS, 0, 0);
    double ratio = (range > 0) ? (double)pos / range : 0.0;

    PAINTSTRUCT ps;
    HDC hdcReal = BeginPaint(hWnd, &ps);

    // 백버퍼 캐싱: 창 크기가 바뀔 때만 재생성
    static HDC     s_hdc[2]    = {};   // [0]=seek, [1]=vol
    static HBITMAP s_hbmp[2]   = {};
    static int     s_cacheW[2] = {};
    static int     s_cacheH[2] = {};
    int slot = isSeek ? 0 : 1;

    if (!s_hdc[slot] || s_cacheW[slot] != W || s_cacheH[slot] != H) {
        if (s_hbmp[slot]) { DeleteObject(s_hbmp[slot]); s_hbmp[slot] = nullptr; }
        if (s_hdc[slot])  { DeleteDC(s_hdc[slot]);       s_hdc[slot]  = nullptr; }
        s_hdc[slot]    = CreateCompatibleDC(hdcReal);
        s_hbmp[slot]   = CreateCompatibleBitmap(hdcReal, W, H);
        s_cacheW[slot] = W;
        s_cacheH[slot] = H;
    }
    HDC hdc = s_hdc[slot];
    SelectObject(hdc, s_hbmp[slot]);

    // 배경 (캐시 브러시)
    FillRect(hdc, &rc, g_brBg);

    // 트랙
    int trackH = isSeek ? 5 : 4;
    int trackY = (H - trackH) / 2;
    RECT trackRc = { 8, trackY, W - 8, trackY + trackH };
    int trackW = trackRc.right - trackRc.left;

    // 빈 구간: 라운드 사각형 (캐시 브러시)
    {
        HPEN noPen2 = (HPEN)GetStockObject(NULL_PEN);
        HPEN oldP2 = (HPEN)SelectObject(hdc, noPen2);
        HBRUSH oldB2 = (HBRUSH)SelectObject(hdc, g_brTrack);
        RoundRect(hdc, trackRc.left, trackY, trackRc.right, trackY + trackH, trackH, trackH);
        SelectObject(hdc, oldP2);
        SelectObject(hdc, oldB2);
    }

    // 채워진 구간: 라운드 사각형 (캐시 브러시)
    int fillW = (int)(trackW * ratio);
    if (fillW > trackH) {
        HPEN noPen3 = (HPEN)GetStockObject(NULL_PEN);
        HPEN oldP3 = (HPEN)SelectObject(hdc, noPen3);
        HBRUSH oldB3 = (HBRUSH)SelectObject(hdc, g_brFill);
        RoundRect(hdc, trackRc.left, trackY, trackRc.left + fillW, trackY + trackH, trackH, trackH);
        SelectObject(hdc, oldP3);
        SelectObject(hdc, oldB3);
    }

    // 썸: 3× 오버샘플링 후 HALFTONE 다운스케일 → 안티앨리어싱 효과
    int thumbX  = trackRc.left + fillW;
    int thumbR  = isSeek ? 6 : 5;
    int thumbCY = H / 2;
    {
        constexpr int S = 3; // 오버샘플 배율
        int D  = thumbR * 2 + 2;
        int DS = D * S;

        // 오버샘플 DC/Bitmap 캐시 — 슬롯당 1회 생성, 색상 고정이므로 재렌더 불필요
        static HDC     s_hdcThumb[2]  = {};
        static HBITMAP s_hbmpThumb[2] = {};
        if (!s_hdcThumb[slot]) {
            s_hdcThumb[slot]  = CreateCompatibleDC(hdc);
            s_hbmpThumb[slot] = CreateCompatibleBitmap(hdc, DS, DS);
            SelectObject(s_hdcThumb[slot], s_hbmpThumb[slot]);

            RECT rcS = { 0, 0, DS, DS };
            FillRect(s_hdcThumb[slot], &rcS, g_brBg);

            HPEN penBorder = CreatePen(PS_SOLID, S * 2, CLR_FILL);
            HPEN   oldP = (HPEN)  SelectObject(s_hdcThumb[slot], penBorder);
            HBRUSH oldB = (HBRUSH)SelectObject(s_hdcThumb[slot], g_brThumb);
            Ellipse(s_hdcThumb[slot], S, S, DS - S, DS - S);
            SelectObject(s_hdcThumb[slot], oldB);
            SelectObject(s_hdcThumb[slot], oldP);
            DeleteObject(penBorder);
        }

        int dstX = thumbX - thumbR - 1;
        int dstY = thumbCY - thumbR - 1;
        SetStretchBltMode(hdc, HALFTONE);
        SetBrushOrgEx(hdc, dstX, dstY, nullptr);
        StretchBlt(hdc, dstX, dstY, D, D, s_hdcThumb[slot], 0, 0, DS, DS, SRCCOPY);
        SetStretchBltMode(hdc, COLORONCOLOR);
    }

    // A-B 마커 (시크바에만 표시)
    if (isSeek && range > 0) {
        // A-B 마커 펜/브러시 캐시
        static HPEN   s_mPenA = nullptr; static HBRUSH s_mBrA = nullptr;
        static HPEN   s_mPenB = nullptr; static HBRUSH s_mBrB = nullptr;
        static HPEN   s_chPen = nullptr;
        if (!s_mPenA) { s_mPenA = CreatePen(PS_SOLID, 1, RGB(80, 200, 80));   s_mBrA = CreateSolidBrush(RGB(80, 200, 80)); }
        if (!s_mPenB) { s_mPenB = CreatePen(PS_SOLID, 1, RGB(220, 100, 60));  s_mBrB = CreateSolidBrush(RGB(220, 100, 60)); }
        if (!s_chPen) { s_chPen = CreatePen(PS_SOLID, 1, RGB(200, 200, 200)); }

        double dur = range / (double)g_seekScale;
        auto drawMarker = [&](double sec, HPEN mPen, HBRUSH mBr) {
            if (sec < 0.0) return;
            int mx = trackRc.left + (int)(trackW * (sec * g_seekScale) / range);
            mx = std::max((int)trackRc.left, std::min((int)trackRc.right, mx));
            HPEN   oldP = (HPEN)  SelectObject(hdc, mPen);
            HBRUSH oldB = (HBRUSH)SelectObject(hdc, mBr);
            POINT pts[3] = {
                { mx - 4, trackY - 1 },
                { mx + 4, trackY - 1 },
                { mx,     trackY + 5 }
            };
            Polygon(hdc, pts, 3);
            SelectObject(hdc, oldP);
            SelectObject(hdc, oldB);
        };
        drawMarker(g_abA, s_mPenA, s_mBrA);
        drawMarker(g_abB, s_mPenB, s_mBrB);

        // 챕터 마커: 트랙 위아래로 짧은 수직 눈금선
        if (!g_chapters.empty()) {
            HPEN oldCP = (HPEN)SelectObject(hdc, s_chPen);
            for (size_t ci = 1; ci < g_chapters.size(); ++ci) { // 0번(시작)은 생략
                double sec = g_chapters[ci].startSec;
                int cx = trackRc.left + (int)(trackW * (sec * g_seekScale) / range);
                cx = std::max((int)trackRc.left, std::min((int)trackRc.right, cx));
                MoveToEx(hdc, cx, trackY - 3, nullptr);
                LineTo(hdc,   cx, trackY + trackH + 3);
            }
            SelectObject(hdc, oldCP);
        }
    }

    // 백버퍼를 화면에 한 번에 출력
    BitBlt(hdcReal, 0, 0, W, H, hdc, 0, 0, SRCCOPY);

    EndPaint(hWnd, &ps);
}

// 시크바 서브클래스
static LRESULT CALLBACK SeekBarProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    // 챕터 툴팁 (WM_CREATE 시점에 생성, 이후 WM_MOUSEMOVE에서 갱신)
    static HWND s_hTip = nullptr;
    if (!s_hTip && msg != WM_DESTROY) {
        s_hTip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
            WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
            CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
            hWnd, nullptr, g_hInst, nullptr);
        if (s_hTip) {
            TOOLINFOW ti{};
            ti.cbSize   = sizeof(ti);
            ti.uFlags   = TTF_IDISHWND | TTF_SUBCLASS;
            ti.hwnd     = hWnd;
            ti.uId      = (UINT_PTR)hWnd;
            ti.lpszText = LPSTR_TEXTCALLBACKW;
            GetClientRect(hWnd, &ti.rect);
            SendMessageW(s_hTip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
            SendMessageW(s_hTip, TTM_SETMAXTIPWIDTH, 0, 300);
        }
    }

    if (msg == WM_NOTIFY) {
        auto* hdr = reinterpret_cast<NMHDR*>(lParam);
        if (hdr->code == TTN_GETDISPINFOW) {
            auto* di = reinterpret_cast<NMTTDISPINFOW*>(lParam);
            // 마우스 x 위치 → 재생 시간 → 챕터 이름
            static wchar_t s_buf[256] = {};
            s_buf[0] = L'\0';
            di->lpszText = s_buf;
            POINT pt; GetCursorPos(&pt); ScreenToClient(hWnd, &pt);
            RECT rc; GetClientRect(hWnd, &rc);
            int range = (int)SendMessageW(hWnd, TBM_GETRANGEMAX, 0, 0);
            if (range > 0 && !g_chapters.empty()) {
                double hoverSec = (double)pt.x / (rc.right - rc.left)
                                  * range / g_seekScale;
                for (int i = (int)g_chapters.size() - 1; i >= 0; --i) {
                    if (hoverSec >= g_chapters[i].startSec) {
                        wcsncpy_s(s_buf, g_chapters[i].title.c_str(), 255);
                        break;
                    }
                }
            }
            return 0;
        }
    }

    if (msg == WM_PAINT) {
        DrawTrackBar(hWnd, true);
        return 0;
    }
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) {
        RECT rc; GetClientRect(hWnd, &rc);
        int x = GET_X_LPARAM(lParam);
        int range = (int)SendMessage(hWnd, TBM_GETRANGEMAX, 0, 0);
        int pos = (int)((double)x / (rc.right - rc.left) * range + 0.5);
        pos = std::max(0, std::min(pos, range));
        SendMessage(hWnd, TBM_SETPOS, TRUE, pos);
        g_seekWasPlaying = (g_player.state() == PlayerState::Playing);
        g_seekDragging = true;
        // 드래그 중 연속 seek으로 인한 prebuffer 스팸을 막기 위해 즉시 pause
        if (g_seekWasPlaying) g_player.pause();
        // 드래그 중 컨트롤바 숨김 방지: 타이머 리셋
        SetTimer(g_hMain, TIMER_HIDE, HIDE_DELAY_MS, nullptr);
        // 클릭 즉시 실시간 seek (영상 화면 바로 반영)
        DoSeekFromBar(false);
        SetCapture(hWnd);
        InvalidateRect(hWnd, nullptr, FALSE);
        return 0;
    }
    if (msg == WM_LBUTTONUP) {
        ReleaseCapture();
        if (g_seekDragging) {
            g_seekDragging = false;
            // 마지막 위치로 seek 후 재생 중이었으면 재생 재개
            DoSeekFromBar(g_seekWasPlaying);
            // 재생 재개 여부와 무관하게 시크바 갱신 타이머 재시작
            if (g_hMain) SetTimer(g_hMain, TIMER_SEEK, SEEK_INTERVAL_MS, nullptr);
        }
        InvalidateRect(hWnd, nullptr, FALSE);
        return 0;
    }
    if (msg == WM_MOUSEMOVE && (wParam & MK_LBUTTON) && g_seekDragging) {
        RECT rc; GetClientRect(hWnd, &rc);
        int x = std::max(0, std::min(GET_X_LPARAM(lParam), (int)rc.right));
        int range = (int)SendMessage(hWnd, TBM_GETRANGEMAX, 0, 0);
        int pos = (int)((double)x / (rc.right - rc.left) * range + 0.5);
        pos = std::max(0, std::min(pos, range));

        SendMessage(hWnd, TBM_SETPOS, TRUE, pos);   // 썸네일은 항상 즉시 반응
        InvalidateRect(hWnd, nullptr, FALSE);

        g_dragTargetSec = pos / (double)g_seekScale;

        DWORD now = GetTickCount();
        if (now - g_lastSeekTick >= 100) {          // 최대 초당 ~10회로 제한
            g_lastSeekTick = now;
            DoSeekTo(g_dragTargetSec);
        }
        SetTimer(g_hMain, TIMER_HIDE, HIDE_DELAY_MS, nullptr);
        return 0;
    }
    if (msg == TBM_SETPOS) {
        return CallWindowProcW(g_seekOrigProc, hWnd, msg, wParam, lParam);
    }
    return CallWindowProcW(g_seekOrigProc, hWnd, msg, wParam, lParam);
}

// 볼륨바 서브클래스
static LRESULT CALLBACK VolBarProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_PAINT) {
        DrawTrackBar(hWnd, false);
        return 0;
    }
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) {
        RECT rc; GetClientRect(hWnd, &rc);
        int x = GET_X_LPARAM(lParam);
        int range = (int)SendMessage(hWnd, TBM_GETRANGEMAX, 0, 0);
        int pos = (int)((double)x / (rc.right - rc.left) * range + 0.5);
        pos = std::max(0, std::min(pos, range));
        SendMessage(hWnd, TBM_SETPOS, TRUE, pos);
        g_player.setVolume(pos / 100.0);
        InvalidateRect(hWnd, nullptr, FALSE);
        SetCapture(hWnd);
        return 0;
    }
    if (msg == WM_LBUTTONUP) {
        ReleaseCapture();
        return 0;
    }
    if (msg == WM_MOUSEMOVE && (wParam & MK_LBUTTON)) {
        RECT rc; GetClientRect(hWnd, &rc);
        int x = std::max(0, std::min(GET_X_LPARAM(lParam), (int)rc.right));
        int range = (int)SendMessage(hWnd, TBM_GETRANGEMAX, 0, 0);
        int pos = (int)((double)x / (rc.right - rc.left) * range + 0.5);
        pos = std::max(0, std::min(pos, range));
        SendMessage(hWnd, TBM_SETPOS, TRUE, pos);
        g_player.setVolume(pos / 100.0);
        InvalidateRect(hWnd, nullptr, FALSE);
        return 0;
    }
    if (msg == TBM_SETPOS) {
        return CallWindowProcW(g_volOrigProc, hWnd, msg, wParam, lParam);
    }
    return CallWindowProcW(g_volOrigProc, hWnd, msg, wParam, lParam);
}

// 버튼 하나를 owner-draw로 그리는 헬퍼 (메모리 DC 더블버퍼링, 둥근 모서리)
static void DrawDarkButton(LPDRAWITEMSTRUCT dis, bool hovered, LPCWSTR text) {
    RECT rc  = dis->rcItem;
    int W = rc.right - rc.left, H = rc.bottom - rc.top;
    bool pressed = (dis->itemState & ODS_SELECTED) != 0;

    // 백버퍼
    HDC hdcReal = dis->hDC;
    HDC hdc = CreateCompatibleDC(hdcReal);
    HBITMAP hBmp = CreateCompatibleBitmap(hdcReal, W, H);
    HBITMAP hOldBmp = (HBITMAP)SelectObject(hdc, hBmp);

    RECT rcLocal = { 0, 0, W, H };

    // 배경: 버튼 외부를 컨트롤바 배경색으로 채움 (둥근 모서리 주변)
    FillRect(hdc, &rcLocal, g_brBg);

    // 버튼 배경색 선택
    COLORREF bgClr = pressed ? CLR_FILL : (hovered ? CLR_BTN_HOV : CLR_BTN);
    HBRUSH bgBr = CreateSolidBrush(bgClr);

    // 둥근 모서리 버튼 (반경 6px)
    HPEN borderPen = CreatePen(PS_SOLID, 1, pressed ? CLR_FILL2 : (hovered ? CLR_BTN_BDR : RGB(55,55,65)));
    HPEN oldPen = (HPEN)SelectObject(hdc, borderPen);
    HBRUSH oldBr = (HBRUSH)SelectObject(hdc, bgBr);
    RoundRect(hdc, 1, 1, W - 1, H - 1, 8, 8);
    SelectObject(hdc, oldBr);
    SelectObject(hdc, oldPen);
    DeleteObject(bgBr);
    DeleteObject(borderPen);

    // 텍스트
    SetBkMode(hdc, TRANSPARENT);
    COLORREF txtClr = pressed ? RGB(255, 255, 255) : (hovered ? RGB(255, 255, 255) : CLR_BTN_TXT);
    SetTextColor(hdc, txtClr);
    if (dis->hDC) SelectObject(hdc, (HFONT)SendMessage(dis->hwndItem, WM_GETFONT, 0, 0));
    // pressed 시 텍스트를 1px 아래로 살짝 이동
    RECT rcTxt = { 0, pressed ? 1 : 0, W, H + (pressed ? 1 : 0) };
    DrawTextW(hdc, text, -1, &rcTxt, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    BitBlt(hdcReal, rc.left, rc.top, W, H, hdc, 0, 0, SRCCOPY);
    SelectObject(hdc, hOldBmp);
    DeleteObject(hBmp);
    DeleteDC(hdc);
}

// CtrlBarProc — 오버레이 컨트롤바 창 프로시저
LRESULT CALLBACK CtrlBarProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_ERASEBKGND:
        // 배경 지우기 억제 — WM_PAINT에서 전체를 한 번에 그림
        return 1;
    case WM_PAINT: {
        RECT rc; GetClientRect(hWnd, &rc);
        PAINTSTRUCT ps;
        HDC hdcReal = BeginPaint(hWnd, &ps);

        // 시간 텍스트 영역 계산
        RECT timeRc;
        bool hasTimeLabel = false;
        if (g_hTimeLabel) {
            RECT wr; GetWindowRect(g_hTimeLabel, &wr);
            POINT pt = { wr.left, wr.top }; ScreenToClient(hWnd, &pt);
            timeRc = { pt.x, pt.y, pt.x + (wr.right - wr.left), pt.y + (wr.bottom - wr.top) };
            hasTimeLabel = true;
        } else {
            int btnY = (rc.bottom - BTN_H) / 2 + 4;
            timeRc = { rc.right - 136, btnY, rc.right - 8, btnY + BTN_H };
        }

        // 무효화 영역이 시크바/버튼 행을 포함하지 않으면 시간 영역만 갱신
        // (WS_CLIPCHILDREN 덕분에 버튼·트랙바 위에는 어차피 그려지지 않음)
        int seekBottom = 8 + 22; // seekY + seekH (LayoutControls 기준)
        RECT inter{};
        bool onlyTimeRegion = hasTimeLabel &&
            ps.rcPaint.top >= seekBottom &&   // 시크바 아래 영역
            IntersectRect(&inter, &ps.rcPaint, &timeRc) &&
            EqualRect(&inter, &ps.rcPaint);

        // 백버퍼 크기: 실제로 그릴 영역
        RECT drawRc = onlyTimeRegion ? timeRc : rc;
        int W = drawRc.right - drawRc.left, H = drawRc.bottom - drawRc.top;

        HDC hdc = CreateCompatibleDC(hdcReal);
        HBITMAP hBmp = CreateCompatibleBitmap(hdcReal, W, H);
        HBITMAP hOldBmp = (HBITMAP)SelectObject(hdc, hBmp);

        // 배경 (캐시 브러시)
        RECT local = { 0, 0, W, H };
        FillRect(hdc, &local, g_brBg);

        // 상단 accent 라인 (1px, 블루 강조)
        if (!onlyTimeRegion) {
            HPEN accentPen = CreatePen(PS_SOLID, 1, CLR_ACCENT);
            HPEN oldAP = (HPEN)SelectObject(hdc, accentPen);
            MoveToEx(hdc, 0, 0, nullptr);
            LineTo(hdc, W, 0);
            SelectObject(hdc, oldAP);
            DeleteObject(accentPen);
        }

        // 시간 텍스트
        if (g_hFontTime) SelectObject(hdc, g_hFontTime);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, CLR_TIME);
        RECT localTimeRc = {
            timeRc.left  - drawRc.left, timeRc.top    - drawRc.top,
            timeRc.right - drawRc.left, timeRc.bottom - drawRc.top
        };
        DrawTextW(hdc, g_timeStr.c_str(), -1, &localTimeRc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

        BitBlt(hdcReal, drawRc.left, drawRc.top, W, H, hdc, 0, 0, SRCCOPY);
        SelectObject(hdc, hOldBmp);
        DeleteObject(hBmp);
        DeleteDC(hdc);
        EndPaint(hWnd, &ps);
        return 0;
    }
    case WM_DRAWITEM: {
        LPDRAWITEMSTRUCT dis = (LPDRAWITEMSTRUCT)lParam;
        int id = dis->CtlID;
        WCHAR txt[64]; GetWindowTextW(dis->hwndItem, txt, 64);
        bool hov = (id == ID_BTN_OPEN)  ? g_hovOpen  :
                   (id == ID_BTN_PLAY)  ? g_hovPlay  :
                   (id == ID_BTN_STOP)  ? g_hovStop  :
                   (id == ID_BTN_MUTE)  ? g_hovMute  :
                   (id == ID_BTN_SPEED) ? g_hovSpeed :
                   (id == ID_BTN_A)     ? g_hovA     :
                   (id == ID_BTN_B)     ? g_hovB     : false;
        DrawDarkButton(dis, hov, txt);
        return TRUE;
    }
    case WM_MOUSEMOVE: {
        // 자동 숨김 타이머 리셋
        SetTimer(g_hMain, TIMER_HIDE, HIDE_DELAY_MS, nullptr);
        if (!g_ctrlVisible) ShowCtrlBar(true);
        return 0;
    }
    case WM_COMMAND:
        // 자식 버튼 이벤트를 메인 창으로 전달
        return SendMessage(g_hMain, WM_COMMAND, wParam, lParam);
    case WM_CTLCOLORSTATIC: {
        HDC hdc = (HDC)wParam;
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, (HWND)lParam == g_hFNameLabel ? CLR_FNAME : CLR_TIME);
        SetBkColor(hdc, CLR_BG);
        static HBRUSH s_bgBr = nullptr;
        if (!s_bgBr) s_bgBr = CreateSolidBrush(CLR_BG);
        return (LRESULT)s_bgBr;
    }
    case WM_HSCROLL: {
        // 컨트롤바 내부 트랙바 이벤트 → 메인 창으로 전달
        return SendMessage(g_hMain, WM_HSCROLL, wParam, lParam);
    }
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

// 버튼 서브클래스: 호버 상태 추적
struct BtnHoverData { bool* pHov; };
static LRESULT CALLBACK BtnSubProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                   UINT_PTR uIdSubclass, DWORD_PTR dwRefData) {
    bool* pHov = reinterpret_cast<bool*>(dwRefData);
    if (msg == WM_MOUSEMOVE && !*pHov) {
        *pHov = true;
        TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hWnd, 0 };
        TrackMouseEvent(&tme);
        InvalidateRect(hWnd, nullptr, FALSE);
    }
    if (msg == WM_MOUSELEAVE) {
        *pHov = false;
        InvalidateRect(hWnd, nullptr, FALSE);
    }
    return DefSubclassProc(hWnd, msg, wParam, lParam);
}

static void LayoutControls(HWND hWnd) {
    RECT rc; GetClientRect(hWnd, &rc);
    int W = rc.right, H = rc.bottom;

    // 비디오 창은 전체 크기 (컨트롤바 뒤에 위치)
    if (g_hVideo) SetWindowPos(g_hVideo, HWND_BOTTOM, 0, 0, W, H, 0);

    // 컨트롤바 오버레이: 비디오 창보다 항상 위, 하단에 배치
    if (!g_hCtrlBar) return;
    SetWindowPos(g_hCtrlBar, HWND_TOP, 0, H - CTRL_H, W, CTRL_H, SWP_NOACTIVATE);

    // 컨트롤바 내부 레이아웃 (컨트롤바 기준 좌표)
    int barW = W;
    int margin = 10;
    int btnY  = (CTRL_H - BTN_H) / 2 + 8;

    // 시크바 — 상단 행
    int seekY = 8;
    int seekH = 22;
    // 파일명 레이블 너비 (가변)
    int fnW = barW / 3;
    int timeW = 128;
    int seekX  = margin;
    int seekW  = barW - margin * 2;

    if (g_hSeek)
        SetWindowPos(g_hSeek, nullptr, seekX, seekY, seekW, seekH, SWP_NOZORDER);

    // 하단 행: 버튼들
    int x = margin;
    if (g_hBtnOpen)  { SetWindowPos(g_hBtnOpen,  nullptr, x, btnY, BTN_W, BTN_H, SWP_NOZORDER); x += BTN_W + 4; }
    if (g_hBtnPlay)  { SetWindowPos(g_hBtnPlay,  nullptr, x, btnY, BTN_W, BTN_H, SWP_NOZORDER); x += BTN_W + 4; }
    if (g_hBtnStop)  { SetWindowPos(g_hBtnStop,  nullptr, x, btnY, BTN_W, BTN_H, SWP_NOZORDER); x += BTN_W + 4; }
    if (g_hBtnSpeed) { SetWindowPos(g_hBtnSpeed, nullptr, x, btnY, 52,    BTN_H, SWP_NOZORDER); x += 52    + 4; }
    if (g_hBtnA)     { SetWindowPos(g_hBtnA,     nullptr, x, btnY, 36,    BTN_H, SWP_NOZORDER); x += 36    + 2; }
    if (g_hBtnB)     { SetWindowPos(g_hBtnB,     nullptr, x, btnY, 36,    BTN_H, SWP_NOZORDER); x += 36    + 4; }

    // 오른쪽: 볼륨아이콘 + 볼륨바 + 시간
    int rx = barW - margin;
    if (g_hTimeLabel) {
        SetWindowPos(g_hTimeLabel, nullptr, rx - timeW, btnY, timeW, BTN_H, SWP_NOZORDER);
        rx -= timeW + 4;
    }
    if (g_hVol) {
        SetWindowPos(g_hVol, nullptr, rx - VOL_W, btnY, VOL_W, BTN_H, SWP_NOZORDER);
        rx -= VOL_W + 4;
    }
    if (g_hBtnMute) {
        SetWindowPos(g_hBtnMute, nullptr, rx - 36, btnY, 36, BTN_H, SWP_NOZORDER);
        rx -= 36 + 4;
    }
    // 파일명 레이블 — 버튼 오른쪽, 볼륨 왼쪽
    if (g_hFNameLabel) {
        int fnX = x + 4;
        int fnW2 = rx - fnX - 8;
        if (fnW2 > 40)
            SetWindowPos(g_hFNameLabel, nullptr, fnX, btnY, fnW2, BTN_H, SWP_NOZORDER);
    }
}

// ──────────────────────────────────────────────
// 캡처 저장 (WIC PNG)
// ──────────────────────────────────────────────
#include <wincodec.h>
#pragma comment(lib, "Windowscodecs.lib")

static void SaveCapture(HWND hWnd) {
    // 재생 중이 아니면 캡처 불가
    auto st = g_player.state();
    if (st == PlayerState::Idle) {
        MessageBoxW(hWnd, L"재생 중인 영상이 없습니다.", L"캡처", MB_ICONINFORMATION);
        return;
    }

    // 프레임 픽셀 데이터 가져오기
    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
    if (!g_player.captureFrame(rgba, w, h)) {
        MessageBoxW(hWnd, L"프레임 캡처에 실패했습니다.", L"캡처", MB_ICONERROR);
        return;
    }

    // 저장 경로 선택
    WCHAR path[MAX_PATH] = L"capture.png";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = hWnd;
    ofn.lpstrFilter = L"PNG 이미지\0*.png\0모든 파일\0*.*\0";
    ofn.lpstrFile   = path;
    ofn.nMaxFile    = MAX_PATH;
    ofn.lpstrDefExt = L"png";
    ofn.Flags       = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    if (!GetSaveFileNameW(&ofn)) return;

    // WIC로 PNG 저장
    IWICImagingFactory* wic = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                     IID_PPV_ARGS(&wic));
    if (FAILED(hr) || !wic) {
        MessageBoxW(hWnd, L"WIC 초기화 실패.", L"캡처", MB_ICONERROR);
        return;
    }

    IWICStream* stream = nullptr;
    wic->CreateStream(&stream);
    stream->InitializeFromFilename(path, GENERIC_WRITE);

    IWICBitmapEncoder* encoder = nullptr;
    wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    encoder->Initialize(stream, WICBitmapEncoderNoCache);

    IWICBitmapFrameEncode* frame = nullptr;
    IPropertyBag2* props = nullptr;
    encoder->CreateNewFrame(&frame, &props);
    frame->Initialize(props);
    frame->SetSize((UINT)w, (UINT)h);

    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppRGBA;
    frame->SetPixelFormat(&fmt);
    frame->WritePixels((UINT)h, (UINT)w * 4, (UINT)rgba.size(), rgba.data());
    frame->Commit();
    encoder->Commit();

    if (frame)   frame->Release();
    if (props)   props->Release();
    if (encoder) encoder->Release();
    if (stream)  stream->Release();
    if (wic)     wic->Release();

    // 저장 완료 알림
    std::wstring msg = std::wstring(L"저장 완료:\n") + path;
    MessageBoxW(hWnd, msg.c_str(), L"캡처", MB_ICONINFORMATION);
}

// MRU 레지스트리 불러오기
static void MruLoad() {
    g_mruList.clear();
    HKEY hk;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, MRU_REGKEY, 0, KEY_READ, &hk) != ERROR_SUCCESS)
        return;
    for (int i = 0; i < MRU_MAX; i++) {
        WCHAR name[8], val[MAX_PATH] = {};
        swprintf_s(name, L"%d", i);
        DWORD type = REG_NONE, sz = sizeof(val);
        if (RegQueryValueExW(hk, name, nullptr, &type,
            reinterpret_cast<BYTE*>(val), &sz) != ERROR_SUCCESS) continue;
        // REG_SZ 이외 타입이거나 비어있으면 건너뜀
        if (type != REG_SZ) continue;
        val[MAX_PATH - 1] = L'\0'; // 안전 null 종료
        if (val[0] == L'\0') continue;
        // 실제 존재하는 파일만 등록
        if (GetFileAttributesW(val) == INVALID_FILE_ATTRIBUTES) continue;
        g_mruList.push_back(val);
    }
    RegCloseKey(hk);
}

// MRU 레지스트리 저장
static void MruSave() {
    // 키를 삭제 후 재생성해 불필요한 기존 값을 완전히 제거
    RegDeleteKeyW(HKEY_CURRENT_USER, MRU_REGKEY);
    HKEY hk;
    RegCreateKeyExW(HKEY_CURRENT_USER, MRU_REGKEY, 0, nullptr,
        REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &hk, nullptr);
    for (int i = 0; i < (int)g_mruList.size(); i++) {
        WCHAR name[8];
        swprintf_s(name, L"%d", i);
        RegSetValueExW(hk, name, 0, REG_SZ,
            reinterpret_cast<const BYTE*>(g_mruList[i].c_str()),
            (DWORD)((g_mruList[i].size() + 1) * sizeof(WCHAR)));
    }
    RegCloseKey(hk);
}

// MRU 목록에 파일 추가 (중복 제거 + 맨 앞에 삽입)
static void MruAdd(const std::wstring& path) {
    auto it = std::find(g_mruList.begin(), g_mruList.end(), path);
    if (it != g_mruList.end()) g_mruList.erase(it);
    g_mruList.insert(g_mruList.begin(), path);
    if ((int)g_mruList.size() > MRU_MAX)
        g_mruList.resize(MRU_MAX);
    MruSave();
}

// ──────────────────────────────────────────────
// 자막 오버레이 창 프로시저
static void DrawSubtitle(HWND hWnd, const std::wstring& text);

// 자막 싱크 값을 자막 오버레이에 잠깐 표시
static void ShowSubOffsetOsd() {
    WCHAR buf[48];
    swprintf_s(buf, L"자막 싱크 %+.1fs", g_subOffset);  // + 늦춤 / − 당김
    g_subOsdText = buf;
    g_subOsdActive = true;
    if (g_hSubWnd) {
        DrawSubtitle(g_hSubWnd, g_subOsdText);
        g_subCurrent = L"\x1";  // OSD 종료 후 실제 자막을 강제로 다시 그리게 하는 표식
    }
    if (g_hMain) SetTimer(g_hMain, TIMER_SUBOSD, 1200, nullptr);
}

// 재생 위치 저장/불러오기
// ──────────────────────────────────────────────

// 파일 경로를 레지스트리 값 이름으로 사용하기 위해 ':','\\' 등을 '_'로 치환
static std::wstring ResumeKey(const std::wstring& path) {
    std::wstring key = path;
    for (auto& c : key)
        if (c == L'\\' || c == L'/' || c == L':' || c == L'*' ||
            c == L'?' || c == L'"' || c == L'<' || c == L'>' || c == L'|')
            c = L'_';
    // 레지스트리 값 이름 최대 16383자 제한
    if (key.size() > 200) key = key.substr(key.size() - 200);
    return key;
}

// 현재 파일의 재생 위치를 레지스트리에 저장
// pos < 0 이거나 duration 의 95% 이상이면 항목 삭제 (끝까지 본 파일은 처음부터 재생)
static void ResumePosSave(const std::wstring& path, double pos, double duration) {
    if (path.empty()) return;
    HKEY hk;
    RegCreateKeyExW(HKEY_CURRENT_USER, RESUME_REGKEY, 0, nullptr,
        REG_OPTION_NON_VOLATILE, KEY_WRITE | KEY_READ, nullptr, &hk, nullptr);

    std::wstring key = ResumeKey(path);

    // 끝까지 본 경우(95% 이상) 또는 5초 미만이면 항목 제거
    if (duration > 0.0 && (pos / duration >= 0.95 || pos < 5.0)) {
        RegDeleteValueW(hk, key.c_str());
        RegCloseKey(hk);
        return;
    }

    // 오래된 항목 정리: RESUME_MAX 초과 시 가장 오래된 값 삭제
    DWORD valueCount = 0;
    RegQueryInfoKeyW(hk, nullptr, nullptr, nullptr, nullptr, nullptr,
        nullptr, &valueCount, nullptr, nullptr, nullptr, nullptr);
    if ((int)valueCount >= RESUME_MAX) {
        // 인덱스 0부터 순서대로 조회해 가장 오래된 값 하나 제거
        WCHAR firstName[512] = {};
        DWORD nameLen = 512;
        if (RegEnumValueW(hk, 0, firstName, &nameLen,
            nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS)
            RegDeleteValueW(hk, firstName);
    }

    // 위치를 소수점 2자리 문자열로 저장 (REG_SZ)
    WCHAR val[32];
    swprintf_s(val, L"%.2f", pos);
    RegSetValueExW(hk, key.c_str(), 0, REG_SZ,
        reinterpret_cast<const BYTE*>(val),
        (DWORD)((wcslen(val) + 1) * sizeof(WCHAR)));
    RegCloseKey(hk);
}

// 저장된 재생 위치를 반환. 없으면 0.0 반환
static double ResumePosLoad(const std::wstring& path) {
    if (path.empty()) return 0.0;
    HKEY hk;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RESUME_REGKEY,
        0, KEY_READ, &hk) != ERROR_SUCCESS) return 0.0;
    std::wstring key = ResumeKey(path);
    WCHAR val[32] = {};
    DWORD type = REG_NONE, sz = sizeof(val);
    LSTATUS st = RegQueryValueExW(hk, key.c_str(), nullptr, &type,
        reinterpret_cast<BYTE*>(val), &sz);
    RegCloseKey(hk);
    if (st != ERROR_SUCCESS || type != REG_SZ) return 0.0;
    return _wtof(val);
}

// "최근 파일" 서브메뉴 갱신
static void MruUpdateMenu(HWND hWnd) {
    HMENU hMain = GetMenu(hWnd);
    // 파일 메뉴(인덱스 0) 가져오기
    HMENU hFile = GetSubMenu(hMain, 0);
    // "최근 파일" 서브메뉴는 파일 메뉴의 2번째 항목 (0-based: 열기, sep, 최근파일)
    HMENU hRecent = GetSubMenu(hFile, 2);
    if (!hRecent) return;

    // 기존 항목 모두 제거
    while (GetMenuItemCount(hRecent) > 0)
        DeleteMenu(hRecent, 0, MF_BYPOSITION);

    if (g_mruList.empty()) {
        AppendMenuW(hRecent, MF_STRING | MF_GRAYED, IDM_RECENT_0, L"(없음)");
    } else {
        for (int i = 0; i < (int)g_mruList.size(); i++) {
            // 번호 + 파일명만 표시 (&1 ~ &9, &0)
            WCHAR label[MAX_PATH + 8];
            int num = (i + 1) % 10;
            // 경로에서 파일명만 추출
            std::wstring fname = g_mruList[i];
            size_t slash = fname.find_last_of(L"\\/");
            if (slash != std::wstring::npos) fname = fname.substr(slash + 1);
            swprintf_s(label, L"&%d  %s", num, fname.c_str());
            AppendMenuW(hRecent, MF_STRING, IDM_RECENT_BASE + i, label);
        }
    }
    DrawMenuBar(hWnd);
}

// 파일 경로를 받아 열기 (구다이얼로그 없이)
static void OpenPath(HWND hWnd, const std::wstring& path) {
    // 현재 파일 재생 위치 저장 후 닫기
    if (!g_currentPath.empty())
        ResumePosSave(g_currentPath, g_player.position(), g_player.duration());
    // 콜백을 먼저 비워 close() 중 발생하는 낡은 이벤트가 UI로 전달되지 않게 함
    g_player.onProgress = nullptr;
    g_player.onFinished = nullptr;
    g_player.onPrebufferDone = nullptr;
    g_player.close();
    if (!g_player.open(path, g_hVideo)) {
        MessageBoxW(hWnd, L"파일을 열 수 없습니다.", L"오류", MB_ICONERROR);
        return;
    }
    g_currentPath = path;
    ApplyHdrOverlayMode();   // HDR 영상 + HDR 모니터면 컨트롤바를 레이어드로
    MruAdd(path);
    MruUpdateMenu(hWnd);
    g_seekScale = CalcSeekScale(g_player.duration());
    SendMessage(g_hSeek, TBM_SETRANGE, TRUE,
        MAKELPARAM(0, (int)(g_player.duration() * g_seekScale)));
    SendMessage(g_hSeek, TBM_SETPOS, TRUE, 0);
    g_lastUIUpdate = {};   // 스로틀 타임스탬프 초기화
    g_player.onProgress = [hWnd](double pos, double dur) {
        // A-B 구간 반복 체크 (재생 스레드에서 호출됨 — seek는 스레드 안전)
        if (g_abActive && g_abA >= 0.0 && g_abB > g_abA && pos >= g_abB) {
            g_player.seek(g_abA);
            return;
        }
        // 자막 갱신 (UI 스레드에서 처리) — 100ms 스로틀 유지
        auto now = std::chrono::steady_clock::now();
        if (now - g_lastUIUpdate >= std::chrono::milliseconds(100)) {
            g_lastUIUpdate = now;
            if (g_hSubWnd) PostMessage(g_hSubWnd, WM_UPDATE_SUB, 0, 0);
        }
    };
    g_player.onFinished = [hWnd]() {
        PostMessage(hWnd, WM_UPDATE_UI, 0, 0);
        PostMessage(hWnd, WM_COMMAND, MAKEWPARAM(ID_BTN_STOP, BN_CLICKED), 0);
    };
    g_player.onPrebufferDone = [hWnd]() {
        g_prebuffering.store(false);
        // UI 스레드에서 비디오 창 갱신 (오버레이 제거)
        if (g_hVideo) InvalidateRect(g_hVideo, nullptr, FALSE);
    };
    SetWindowTextW(hWnd, (std::wstring(L"PlainPlayer — ") + path).c_str());
    // 파일명 레이블 갱신
    if (g_hFNameLabel) {
        std::wstring fname = path;
        size_t slash = fname.find_last_of(L"\\/");
        if (slash != std::wstring::npos) fname = fname.substr(slash + 1);
        SetWindowTextW(g_hFNameLabel, fname.c_str());
    }
    // A-B 마커 초기화
    g_abA = -1.0; g_abB = -1.0; g_abActive = false;
    if (g_hBtnA) { SetWindowTextW(g_hBtnA, L"[A]"); InvalidateRect(g_hBtnA, nullptr, FALSE); }
    if (g_hBtnB) { SetWindowTextW(g_hBtnB, L"[B]"); InvalidateRect(g_hBtnB, nullptr, FALSE); }

    // 속도 1.0x 로 초기화 — play() 전에 설정해야 재생 시작 직후 큐 flush가 발생하지 않음
    g_speedIdx = 2;
    g_player.setSpeed(1.0);
    if (g_hBtnSpeed) SetWindowTextW(g_hBtnSpeed, L"1x");
    g_prebuffering.store(true);
    if (g_hVideo) {
        InvalidateRect(g_hVideo, nullptr, FALSE);
        UpdateWindow(g_hVideo);
    }
    // 저장된 재생 위치가 있으면 play() 전에 seek → play() 한 번만 호출
    double resumePos = ResumePosLoad(path);
    if (resumePos > 5.0)
        g_player.seek(resumePos);

    g_player.play();
    SetWindowTextW(g_hBtnPlay, L"⏸ 일시정지");
    SetTimer(g_hMain, TIMER_SEEK, SEEK_INTERVAL_MS, nullptr);

    // 자막 자동 로드: 외부 SRT 우선, 없으면 내장 자막 스트림 사용
    g_subtitles.clear();
    g_subCurrent.clear();
    g_subOffset = 0.0;  // 자막 싱크 초기화
    {
        std::wstring srtPath = path;
        size_t dot = srtPath.find_last_of(L'.');
        if (dot != std::wstring::npos) srtPath = srtPath.substr(0, dot);
        srtPath += L".srt";
        if (GetFileAttributesW(srtPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
            g_subtitles = ParseSRT(srtPath);
        } else if (g_player.subtitleStreamCount() > 0) {
            // 외부 SRT 없을 때 내장 자막 스트림 디코딩 (첫 번째 트랙)
            g_subtitles = g_player.extractEmbeddedSubtitles(0);
        }
    }

    // 챕터 로드
    g_chapters.clear();
    for (int i = 0; i < g_player.chapterCount(); ++i)
        g_chapters.push_back(g_player.chapterAt(i));
    // 시크바 챕터 마커 갱신
    if (g_hSeek) InvalidateRect(g_hSeek, nullptr, FALSE);
    // 자막창 초기화
    if (g_hSubWnd) {
        DrawSubtitle(g_hSubWnd, L"");
        LONG ex = GetWindowLongW(g_hSubWnd, GWL_EXSTYLE);
        if (!g_subtitles.empty() && g_subEnabled)
            SetWindowLongW(g_hSubWnd, GWL_EXSTYLE, ex | WS_EX_LAYERED);
    }
}

static void OpenFile(HWND hWnd) {
    WCHAR path[MAX_PATH] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = hWnd;
    ofn.lpstrFilter = L"동영상 파일\0*.mp4;*.mkv;*.avi;*.mov;*.wmv;*.flv;*.ts;*.webm\0모든 파일\0*.*\0";
    ofn.lpstrFile   = path;
    ofn.nMaxFile    = MAX_PATH;
    ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!GetOpenFileNameW(&ofn)) return;
    OpenPath(hWnd, path);
}

static void ToggleFullscreen(HWND hWnd) {
    if (!g_fullscreen) {
        GetWindowRect(hWnd, &g_savedWinRect);
        HMONITOR hm = MonitorFromWindow(hWnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{ sizeof(mi) };
        GetMonitorInfo(hm, &mi);
        SetWindowLongW(hWnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(hWnd, HWND_TOP,
            mi.rcMonitor.left, mi.rcMonitor.top,
            mi.rcMonitor.right  - mi.rcMonitor.left,
            mi.rcMonitor.bottom - mi.rcMonitor.top,
            SWP_NOZORDER | SWP_FRAMECHANGED);
        // 전체화면 진입 시 컨트롤바를 숨기고 자동 숨김 타이머로 관리
        ShowCtrlBar(false);
        g_fullscreen = true;
    } else {
        SetWindowLongW(hWnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
        SetWindowPos(hWnd, nullptr,
            g_savedWinRect.left, g_savedWinRect.top,
            g_savedWinRect.right  - g_savedWinRect.left,
            g_savedWinRect.bottom - g_savedWinRect.top,
            SWP_NOZORDER | SWP_FRAMECHANGED);
        // 컨트롤바가 오버레이이므로 개별 컨트롤 show/hide 불필요
        ShowCtrlBar(true);
        g_fullscreen = false;
    }
}

// ──────────────────────────────────────────────
// 자막 오버레이 창 프로시저
// ──────────────────────────────────────────────
static void DrawSubtitle(HWND hWnd, const std::wstring& text) {
    if (text.empty()) {
        // 자막 없으면 투명하게 비움
        HDC hdc = GetDC(hWnd);
        RECT rc; GetClientRect(hWnd, &rc);
        HBRUSH br = CreateSolidBrush(RGB(0, 0, 0)); // colorkey 색
        FillRect(hdc, &rc, br);
        DeleteObject(br);
        ReleaseDC(hWnd, hdc);
        // UpdateLayeredWindow로 완전 투명
        BLENDFUNCTION bf{ AC_SRC_OVER, 0, 0, AC_SRC_ALPHA };
        UpdateLayeredWindow(hWnd, nullptr, nullptr, nullptr, nullptr, nullptr, 0, &bf, ULW_ALPHA);
        return;
    }

    RECT rc; GetClientRect(hWnd, &rc);
    int W = rc.right, H = rc.bottom;
    if (W <= 0 || H <= 0) return;

    HDC hdcScreen = GetDC(nullptr);
    HDC hdc = CreateCompatibleDC(hdcScreen);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = W;
    bmi.bmiHeader.biHeight      = -H; // top-down
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP hBmp = CreateDIBSection(hdcScreen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!hBmp) {
        DeleteDC(hdc);
        ReleaseDC(nullptr, hdcScreen);
        return;
    }
    HBITMAP hOld = (HBITMAP)SelectObject(hdc, hBmp);

    // 투명 배경 (alpha=0)
    memset(bits, 0, (size_t)W * H * 4);

    if (g_hFontSub) SelectObject(hdc, g_hFontSub);
    SetBkMode(hdc, TRANSPARENT);

    // 글자 크기 측정
    int margin = W / 20;
    RECT measRc = { margin, 0, W - margin, H };
    DrawTextW(hdc, text.c_str(), -1, &measRc,
        DT_CENTER | DT_WORDBREAK | DT_CALCRECT);
    int textH = measRc.bottom - measRc.top;
    int textW = measRc.right  - measRc.left;

    // 하단 중앙 배치 (하단에서 8% 위)
    int baseY = H - textH - H / 12;
    int baseX = (W - textW) / 2;
    RECT drawRc = { baseX, baseY, baseX + textW, baseY + textH };

    // 외곽선 (검은색, alpha=200): 상하좌우 각 2px
    // RGB(0,0,0) 대신 RGB(1,1,1) 사용 — 순수 검정은 "빈 픽셀"과 구분이 안 돼
    // 아래 alpha 루프의 (r|g2|b) != 0 조건을 통과시키기 위함.
    // Pre-multiplied 계산 후 (0,0,0,200)이 되므로 시각적으로 동일한 검정 외곽선.
    int offsets[][2] = { {-2,0},{2,0},{0,-2},{0,2},{-2,-2},{2,-2},{-2,2},{2,2} };
    SetTextColor(hdc, RGB(1, 1, 1));
    for (auto& o : offsets) {
        RECT oRc = { drawRc.left + o[0], drawRc.top + o[1],
                     drawRc.right + o[0], drawRc.bottom + o[1] };
        DrawTextW(hdc, text.c_str(), -1, &oRc, DT_CENTER | DT_WORDBREAK);
    }

    // 본문 (흰색)
    SetTextColor(hdc, RGB(255, 255, 255));
    DrawTextW(hdc, text.c_str(), -1, &drawRc, DT_CENTER | DT_WORDBREAK);

    // DIBSection alpha 채널 설정: GDI DrawText는 alpha=0으로 두므로 직접 설정
    // 외곽선 픽셀 (R≤1): alpha=200, 본문 흰색 픽셀 (R=255): alpha=230
    // pre-multiplied alpha 적용
    if (bits) {
        BYTE* p = (BYTE*)bits;
        for (int i = 0; i < W * H; i++) {
            BYTE b  = p[i * 4 + 0];
            BYTE g2 = p[i * 4 + 1];
            BYTE r  = p[i * 4 + 2];
            if (r == 255 && g2 == 255 && b == 255) {
                // 본문 흰색 — alpha 230
                const BYTE a = 230;
                p[i * 4 + 0] = (BYTE)(b  * a / 255);
                p[i * 4 + 1] = (BYTE)(g2 * a / 255);
                p[i * 4 + 2] = (BYTE)(r  * a / 255);
                p[i * 4 + 3] = a;
            } else if (r != 0 || g2 != 0 || b != 0) {
                // 외곽선 (RGB(1,1,1) → 검정처럼 표시) — alpha 200
                const BYTE a = 200;
                p[i * 4 + 0] = 0;
                p[i * 4 + 1] = 0;
                p[i * 4 + 2] = 0;
                p[i * 4 + 3] = a;
            }
        }
    }

    // UpdateLayeredWindow로 투명 합성
    POINT ptSrc = { 0, 0 };
    SIZE  szWnd = { W, H };
    BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(hWnd, hdcScreen, nullptr, &szWnd, hdc, &ptSrc, 0, &bf, ULW_ALPHA);

    SelectObject(hdc, hOld);
    DeleteObject(hBmp);
    DeleteDC(hdc);
    ReleaseDC(nullptr, hdcScreen);
}

LRESULT CALLBACK SubWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_UPDATE_SUB: {
        if (g_subOsdActive) {                 // OSD 표시 중엔 싱크 값을 우선 표시
            DrawSubtitle(hWnd, g_subOsdText);
            g_subCurrent = L"\x1";            // OSD 후 강제 갱신용 표식
        }
        else if (!g_subEnabled || g_subtitles.empty()) {
            DrawSubtitle(hWnd, L"");
        }
        else {
            double pos = g_player.position();
            const wchar_t* t = GetSubtitleAt(g_subtitles, pos - g_subOffset);  // ← 오프셋 적용
            std::wstring cur(t ? t : L"");
            if (cur != g_subCurrent) {
                g_subCurrent = cur;
                DrawSubtitle(hWnd, g_subCurrent);
            }
        }
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps; BeginPaint(hWnd, &ps); EndPaint(hWnd, &ps);
        return 0;
    }
    // 마우스·키보드 이벤트를 비디오 창으로 통과
    case WM_LBUTTONDBLCLK:
    case WM_LBUTTONDOWN:
    case WM_MOUSEMOVE:
        return SendMessage(g_hVideo, msg, wParam, lParam);
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

// ──────────────────────────────────────────────
// 비디오 창 프로시저 (D3D11 렌더 대상)
// ──────────────────────────────────────────────
LRESULT CALLBACK VideoWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hWnd, &ps);
        if (g_player.state() == PlayerState::Idle ||
            g_player.state() == PlayerState::Stopped)
        {
            RECT rc; GetClientRect(hWnd, &rc);
            FillRect(ps.hdc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
        }
        // 재생 준비 중 오버레이
        if (g_prebuffering.load()) {
            RECT rc; GetClientRect(hWnd, &rc);
            // 반투명 검정 배경
            HDC hdc = ps.hdc;
            HBRUSH hBg = CreateSolidBrush(RGB(0, 0, 0));
            RECT bgRc = { rc.left, rc.top, rc.right, rc.bottom };
            FillRect(hdc, &bgRc, hBg);
            DeleteObject(hBg);
            // 텍스트 출력
            HFONT hFont = CreateFontW(22, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
            HFONT hOld = (HFONT)SelectObject(hdc, hFont);
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, RGB(200, 200, 200));
            const wchar_t* msg2 = L"재생 준비 중...";
            DrawTextW(hdc, msg2, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(hdc, hOld);
            DeleteObject(hFont);
        }
        EndPaint(hWnd, &ps);
        return 0;
    }
    case WM_LBUTTONDBLCLK:
        ToggleFullscreen(GetParent(hWnd));
        return 0;
    case WM_MOUSEMOVE:
        // 비디오 창 위 마우스 이동을 메인 창으로 전달 → 컨트롤바 자동 표시
        SendMessage(g_hMain, WM_MOUSEMOVE, wParam, lParam);
        return 0;
    case WM_KEYDOWN:                                     // ← 추가
        SendMessage(g_hMain, WM_KEYDOWN, wParam, lParam);
        return 0;
    }    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

// ──────────────────────────────────────────────
// 메인 창 프로시저
// ──────────────────────────────────────────────
LRESULT CALLBACK WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE: {
        g_hMain = hWnd;

        // 공통 컨트롤 초기화 (Trackbar)
        INITCOMMONCONTROLSEX icce{ sizeof(icce), ICC_BAR_CLASSES };
        InitCommonControlsEx(&icce);

        // ── 폰트 생성 ──
        g_hFontBtn  = CreateFontW(15, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        g_hFontTime = CreateFontW(14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        g_hFontFName = CreateFontW(13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

        // ── 비디오 창 (검정 배경) ──
        WNDCLASSEXW vcx{sizeof(vcx)};
        vcx.lpfnWndProc   = VideoWndProc;
        vcx.hInstance     = g_hInst;
        vcx.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
        vcx.lpszClassName = L"PPVideoWnd";
        vcx.style         = CS_DBLCLKS;
        RegisterClassExW(&vcx);
        g_hVideo = CreateWindowExW(0, L"PPVideoWnd", nullptr,
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
            0, 0, 1280, 720, hWnd, nullptr, g_hInst, nullptr);

        // ── 자막 오버레이 창 (레이어드, 비디오 위에 올림) ──
        WNDCLASSEXW scx{sizeof(scx)};
        scx.lpfnWndProc   = SubWndProc;
        scx.hInstance     = g_hInst;
        scx.hbrBackground = nullptr;
        scx.lpszClassName = L"PPSubWnd";
        scx.style         = CS_DBLCLKS;
        RegisterClassExW(&scx);
        g_hSubWnd = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
            L"PPSubWnd", nullptr,
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
            0, 0, 1280, 720, hWnd, nullptr, g_hInst, nullptr);
        // 자막 폰트 (비디오 높이의 약 4.5%)
        g_hFontSub = CreateFontW(32, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"맑은 고딕");
        // 초기 투명 상태 설정
        SetLayeredWindowAttributes(g_hSubWnd, 0, 0, LWA_ALPHA);

        // ── 오버레이 컨트롤바 창 ──
        WNDCLASSEXW ccx{sizeof(ccx)};
        ccx.lpfnWndProc   = CtrlBarProc;
        ccx.hInstance     = g_hInst;
        ccx.hbrBackground = CreateSolidBrush(CLR_BG);
        ccx.lpszClassName = L"PPCtrlBar";
        RegisterClassExW(&ccx);
        g_hCtrlBar = CreateWindowExW(0, L"PPCtrlBar", nullptr,
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
            0, 0, 1280, CTRL_H, hWnd, nullptr, g_hInst, nullptr);

        // ── 버튼들 (컨트롤바의 자식) ──
        g_hBtnOpen = CreateWindowW(L"BUTTON", L"📂 열기",
            WS_CHILD|WS_VISIBLE|BS_OWNERDRAW,
            0,0,0,0, g_hCtrlBar, (HMENU)ID_BTN_OPEN, g_hInst, nullptr);
        g_hBtnPlay = CreateWindowW(L"BUTTON", L"▶ 재생",
            WS_CHILD|WS_VISIBLE|BS_OWNERDRAW,
            0,0,0,0, g_hCtrlBar, (HMENU)ID_BTN_PLAY, g_hInst, nullptr);
        g_hBtnStop = CreateWindowW(L"BUTTON", L"⏹ 정지",
            WS_CHILD|WS_VISIBLE|BS_OWNERDRAW,
            0,0,0,0, g_hCtrlBar, (HMENU)ID_BTN_STOP, g_hInst, nullptr);
        g_hBtnMute = CreateWindowW(L"BUTTON", L"🔊",
            WS_CHILD|WS_VISIBLE|BS_OWNERDRAW,
            0,0,0,0, g_hCtrlBar, (HMENU)ID_BTN_MUTE, g_hInst, nullptr);
        g_hBtnSpeed = CreateWindowW(L"BUTTON", L"1.0x",
            WS_CHILD|WS_VISIBLE|BS_OWNERDRAW,
            0,0,0,0, g_hCtrlBar, (HMENU)ID_BTN_SPEED, g_hInst, nullptr);
        g_hBtnA = CreateWindowW(L"BUTTON", L"[A]",
            WS_CHILD|WS_VISIBLE|BS_OWNERDRAW,
            0,0,0,0, g_hCtrlBar, (HMENU)ID_BTN_A, g_hInst, nullptr);
        g_hBtnB = CreateWindowW(L"BUTTON", L"[B]",
            WS_CHILD|WS_VISIBLE|BS_OWNERDRAW,
            0,0,0,0, g_hCtrlBar, (HMENU)ID_BTN_B, g_hInst, nullptr);

        // 폰트 적용
        SendMessage(g_hBtnOpen, WM_SETFONT, (WPARAM)g_hFontBtn, TRUE);
        SendMessage(g_hBtnPlay, WM_SETFONT, (WPARAM)g_hFontBtn, TRUE);
        SendMessage(g_hBtnStop, WM_SETFONT, (WPARAM)g_hFontBtn, TRUE);
        SendMessage(g_hBtnMute, WM_SETFONT, (WPARAM)g_hFontBtn, TRUE);
        SendMessage(g_hBtnSpeed, WM_SETFONT, (WPARAM)g_hFontBtn, TRUE);
        SendMessage(g_hBtnA, WM_SETFONT, (WPARAM)g_hFontBtn, TRUE);
        SendMessage(g_hBtnB, WM_SETFONT, (WPARAM)g_hFontBtn, TRUE);

        // 호버 서브클래스
        SetWindowSubclass(g_hBtnOpen, BtnSubProc, 0, (DWORD_PTR)&g_hovOpen);
        SetWindowSubclass(g_hBtnPlay, BtnSubProc, 0, (DWORD_PTR)&g_hovPlay);
        SetWindowSubclass(g_hBtnStop, BtnSubProc, 0, (DWORD_PTR)&g_hovStop);
        SetWindowSubclass(g_hBtnMute, BtnSubProc, 0, (DWORD_PTR)&g_hovMute);
        SetWindowSubclass(g_hBtnSpeed, BtnSubProc, 0, (DWORD_PTR)&g_hovSpeed);
        SetWindowSubclass(g_hBtnA, BtnSubProc, 0, (DWORD_PTR)&g_hovA);
        SetWindowSubclass(g_hBtnB, BtnSubProc, 0, (DWORD_PTR)&g_hovB);

        // ── 시크바 (컨트롤바의 자식) ──
        g_hSeek = CreateWindowW(TRACKBAR_CLASSW, nullptr,
            WS_CHILD|WS_VISIBLE|TBS_HORZ|TBS_NOTICKS,
            0,0,0,0, g_hCtrlBar, (HMENU)ID_SEEK, g_hInst, nullptr);
        SendMessage(g_hSeek, TBM_SETRANGE, TRUE, MAKELPARAM(0, 1000));
        g_seekOrigProc = (WNDPROC)SetWindowLongPtrW(g_hSeek, GWLP_WNDPROC, (LONG_PTR)SeekBarProc);

        // ── 볼륨 바 (컨트롤바의 자식) ──
        g_hVol = CreateWindowW(TRACKBAR_CLASSW, nullptr,
            WS_CHILD|WS_VISIBLE|TBS_HORZ|TBS_NOTICKS,
            0,0,0,0, g_hCtrlBar, (HMENU)ID_VOL, g_hInst, nullptr);
        SendMessage(g_hVol, TBM_SETRANGE, TRUE, MAKELPARAM(0, 100));
        SendMessage(g_hVol, TBM_SETPOS,   TRUE, 80);
        g_player.setVolume(0.8);
        g_volOrigProc = (WNDPROC)SetWindowLongPtrW(g_hVol, GWLP_WNDPROC, (LONG_PTR)VolBarProc);

        // 시간 레이블 — 위치 참조용으로만 유지, 실제 그리기는 CtrlBarProc WM_PAINT
        g_hTimeLabel = CreateWindowW(L"STATIC", L"00:00 / 00:00",
            WS_CHILD,   // WS_VISIBLE 제거 → STATIC 자체는 숨김
            0,0,0,0, g_hCtrlBar, nullptr, g_hInst, nullptr);

        // ── 파일명 레이블 ──
        g_hFNameLabel = CreateWindowW(L"STATIC", L"",
            WS_CHILD|WS_VISIBLE|SS_LEFT|SS_ENDELLIPSIS,
            0,0,0,0, g_hCtrlBar, nullptr, g_hInst, nullptr);
        SendMessage(g_hFNameLabel, WM_SETFONT, (WPARAM)g_hFontFName, TRUE);

        // MRU 불러오기 및 메뉴 초기화
        MruLoad();
        MruUpdateMenu(hWnd);

        // GDI 브러시 캐시 초기화
        g_brBg     = CreateSolidBrush(CLR_BG);
        g_brTrack  = CreateSolidBrush(CLR_TRACK);
        g_brFill   = CreateSolidBrush(CLR_FILL);
        g_brThumb  = CreateSolidBrush(CLR_THUMB);
        g_brBtn    = CreateSolidBrush(CLR_BTN);
        g_brBtnHov = CreateSolidBrush(CLR_BTN_HOV);

        // 자동 숨김 타이머는 마우스 이동 시 시작 (앱 열릴 때는 컨트롤바 표시 유지)

        LayoutControls(hWnd);
        return 0;
    }

    case WM_DISPLAYCHANGE:   // 해상도/모니터 구성 변경, Windows HDR 켜기·끄기
    case WM_EXITSIZEMOVE:    // 창을 다른 모니터로 옮겼을 수 있음
        if (g_player.updateOutputMode()) {
            ApplyHdrOverlayMode();
            if (g_hVideo) InvalidateRect(g_hVideo, nullptr, FALSE);
        }
        return DefWindowProc(hWnd, message, wParam, lParam);

    case WM_SIZE:
        if (wParam != SIZE_MINIMIZED) {
            RECT rc; GetClientRect(hWnd, &rc);
            int W = rc.right, H = rc.bottom;
            LayoutControls(hWnd);
            g_player.resizeRenderer(W, H);
            // 자막창도 비디오 영역과 동일하게 리사이즈
            if (g_hSubWnd) {
                int vidH = H - (g_ctrlVisible ? CTRL_H : 0);
                SetWindowPos(g_hSubWnd, HWND_TOP, 0, 0, W, vidH, SWP_NOZORDER);
                // 폰트 크기를 창 높이에 비례 (4.5%)
                if (g_hFontSub) { DeleteObject(g_hFontSub); g_hFontSub = nullptr; }
                int fontSize = std::max(16, vidH * 45 / 1000);
                g_hFontSub = CreateFontW(fontSize, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                    CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"맑은 고딕");
            }
        }
        return 0;

    case WM_COMMAND: {
        int id = LOWORD(wParam);
        if (id == ID_BTN_OPEN) {
            OpenFile(hWnd);
        } else if (id == ID_BTN_PLAY) {
            auto st = g_player.state();
            if (st == PlayerState::Playing) {
                g_player.pause();
                SetWindowTextW(g_hBtnPlay, L"▶ 재생");
                KillTimer(hWnd, TIMER_SEEK);
            } else if (st == PlayerState::Paused) {
                g_player.play();
                SetWindowTextW(g_hBtnPlay, L"⏸ 일시정지");
                SetTimer(hWnd, TIMER_SEEK, SEEK_INTERVAL_MS, nullptr);
            } else if (st == PlayerState::Stopped || st == PlayerState::Finished) {
                // 정지/종료 후 재생: 처음부터 다시 시작
                g_player.seek(0.0);
                g_player.play();
                SetWindowTextW(g_hBtnPlay, L"⏸ 일시정지");
                SetTimer(hWnd, TIMER_SEEK, SEEK_INTERVAL_MS, nullptr);
            }
        } else if (id == ID_BTN_STOP) {
            // 드래그 중 정지 시 캡처/드래그 상태 먼저 해제
            if (g_seekDragging) {
                g_seekDragging = false;
                ReleaseCapture();
            }
            // Idle/Stopped 상태에서 onFinished가 남긴 낡은 메시지가 처리될 경우 무시
            auto stNow = g_player.state();
            if (stNow == PlayerState::Idle || stNow == PlayerState::Stopped) {
                KillTimer(hWnd, TIMER_SEEK);
                SetWindowTextW(g_hBtnPlay, L"▶ 재생");
                return 0;
            }
            // A-B 마커 초기화
            g_abA = -1.0; g_abB = -1.0; g_abActive = false;
            if (g_hBtnA) { SetWindowTextW(g_hBtnA, L"[A]"); InvalidateRect(g_hBtnA, nullptr, FALSE); }
            if (g_hBtnB) { SetWindowTextW(g_hBtnB, L"[B]"); InvalidateRect(g_hBtnB, nullptr, FALSE); }
            if (g_hSeek) InvalidateRect(g_hSeek, nullptr, FALSE);
            // 정지 = 처음부터 다시 시작 의사 → 저장된 위치 삭제
            if (!g_currentPath.empty())
                ResumePosSave(g_currentPath, 0.0, g_player.duration());
            g_player.stop();
            KillTimer(hWnd, TIMER_SEEK);
            SetWindowTextW(g_hBtnPlay, L"▶ 재생");
            SendMessage(g_hSeek, TBM_SETPOS, TRUE, 0);
            InvalidateRect(g_hSeek, nullptr, FALSE);
            UpdateTimeStr(0, g_player.duration());
        } else if (id == IDM_ABOUT) {
            MessageBoxW(hWnd,
                L"PlainPlayer\nFFmpeg + D3D11 + WASAPI + WinAPI\n\n더블클릭: 전체화면\nF: 전체화면 토글",
                L"정보", MB_OK);
        } else if (id == IDM_OPEN) {
            OpenFile(hWnd);
        } else if (id >= IDM_RECENT_BASE && id < IDM_RECENT_BASE + MRU_MAX) {
            int idx = id - IDM_RECENT_BASE;
            if (idx < (int)g_mruList.size())
                OpenPath(hWnd, g_mruList[idx]);
        } else if (id == IDM_EXIT) {
            DestroyWindow(hWnd);
        } else if (id == IDM_CAPTURE) {
            SaveCapture(hWnd);
        } else if (id == ID_MENU_SUB_OPEN) {
            // 자막 파일 열기 다이얼로그
            WCHAR srtPath[MAX_PATH] = {};
            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner   = hWnd;
            ofn.lpstrFilter = L"자막 파일\0*.srt\0모든 파일\0*.*\0";
            ofn.lpstrFile   = srtPath;
            ofn.nMaxFile    = MAX_PATH;
            ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
            if (GetOpenFileNameW(&ofn)) {
                g_subtitles  = ParseSRT(srtPath);
                g_subCurrent.clear();
                g_subEnabled = true;
                if (g_hSubWnd) DrawSubtitle(g_hSubWnd, L"");
            }
        } else if (id == ID_MENU_SUB_TOGGLE) {
            g_subEnabled = !g_subEnabled;
            if (g_hSubWnd) {
                if (!g_subEnabled) DrawSubtitle(g_hSubWnd, L"");
                // 체크 표시 갱신
                HMENU hMenu = GetMenu(hWnd);
                if (hMenu) CheckMenuItem(hMenu, ID_MENU_SUB_TOGGLE,
                    MF_BYCOMMAND | (g_subEnabled ? MF_CHECKED : MF_UNCHECKED));
            }
        } else if (id == ID_BTN_MUTE) {
            g_muted = !g_muted;
            if (g_muted) {
                g_prevVol = (int)SendMessage(g_hVol, TBM_GETPOS, 0, 0);
                g_player.setVolume(0.0);
                SendMessage(g_hVol, TBM_SETPOS, TRUE, 0);
                SetWindowTextW(g_hBtnMute, L"🔇");
            } else {
                g_player.setVolume(g_prevVol / 100.0);
                SendMessage(g_hVol, TBM_SETPOS, TRUE, g_prevVol);
                SetWindowTextW(g_hBtnMute, L"🔊");
            }
            InvalidateRect(g_hBtnMute, nullptr, FALSE);
        } else if (id == ID_BTN_SPEED) {
            ApplySpeedIndex(g_speedIdx + 1);
        } else if (id == ID_BTN_A) {
            // A 마커 설정: 현재 재생 위치
            double pos = g_player.position();
            if (g_abA >= 0.0 && g_abB < 0.0 && pos >= g_abA) {
                // A가 이미 있고 B가 없는 상태에서 다시 A 누르면 → 전체 초기화
                g_abA = -1.0; g_abB = -1.0; g_abActive = false;
                SetWindowTextW(g_hBtnA, L"[A]");
                SetWindowTextW(g_hBtnB, L"[B]");
            } else {
                g_abA = pos;
                g_abB = -1.0;
                g_abActive = false;
                WCHAR buf[16]; swprintf_s(buf, L"A:%.1f", g_abA);
                SetWindowTextW(g_hBtnA, buf);
                SetWindowTextW(g_hBtnB, L"[B]");
            }
            InvalidateRect(g_hBtnA, nullptr, FALSE);
            InvalidateRect(g_hBtnB, nullptr, FALSE);
            InvalidateRect(g_hSeek, nullptr, FALSE);
        } else if (id == ID_BTN_B) {
            // B 마커 설정: A가 설정된 경우에만 유효
            if (g_abA >= 0.0) {
                double pos = g_player.position();
                if (pos > g_abA) {
                    g_abB = pos;
                    g_abActive = true;
                    WCHAR buf[16]; swprintf_s(buf, L"B:%.1f", g_abB);
                    SetWindowTextW(g_hBtnB, buf);
                    InvalidateRect(g_hBtnB, nullptr, FALSE);
                    InvalidateRect(g_hSeek, nullptr, FALSE);
                }
            }
        }
        SetFocus(g_hMain);   // 버튼 클릭 후 포커스를 메인 창으로 복귀
        return 0;
    }

    case WM_HSCROLL: {
        HWND hCtrl = (HWND)lParam;
        if (hCtrl == g_hSeek) {
            // 마우스 클릭/드래그는 SeekBarProc에서 처리
            // 키보드(방향키) 조작만 여기서 처리
            int code = LOWORD(wParam);
            if (code != TB_THUMBTRACK && code != TB_THUMBPOSITION && code != TB_ENDTRACK) {
                // TB_LINEUP / TB_LINEDOWN / TB_PAGEUP / TB_PAGEDOWN 등 키 입력
                int pos = (int)SendMessage(g_hSeek, TBM_GETPOS, 0, 0);
                double sec = pos / (double)g_seekScale;
                bool wasPlaying = (g_player.state() == PlayerState::Playing);
                g_player.seek(sec);
                if (wasPlaying) {
                    g_player.play();
                    SetWindowTextW(g_hBtnPlay, L"⏸ 일시정지");
                }
                UpdateTimeStr(sec, g_player.duration());
            }
        } else if (hCtrl == g_hVol) {
            int vol = (int)SendMessage(g_hVol, TBM_GETPOS, 0, 0);
            g_player.setVolume(vol / 100.0);
        }
        return 0;
    }

    case WM_UPDATE_UI: {
        if (g_seekDragging) break;
        // 정지/종료 상태에서는 큐에 남은 오래된 메시지 무시
        {
            auto st = g_player.state();
            if (st == PlayerState::Stopped || st == PlayerState::Idle) break;
        }
        int pos = (int)wParam;   // pos * g_seekScale
        int dur = (int)lParam;   // dur * g_seekScale
        // 시크바 위치가 바뀐 경우에만 다시 그리기 (불필요한 repaint 방지)
        int curPos = (int)SendMessage(g_hSeek, TBM_GETPOS, 0, 0);
        if (pos != curPos) {
            SendMessage(g_hSeek, TBM_SETPOS, FALSE, pos);
            InvalidateRect(g_hSeek, nullptr, FALSE);
        }
        // 시간 문자열 갱신 (컨트롤바 WM_PAINT에서 직접 그림)
        UpdateTimeStr(pos / (double)g_seekScale, dur / (double)g_seekScale);
        return 0;
    }

    case WM_MOUSEMOVE: {
        // 메인 창 위에서 마우스 이동 시 컨트롤바 표시 + 타이머 리셋
        if (!g_ctrlVisible) ShowCtrlBar(true);
        SetTimer(hWnd, TIMER_HIDE, HIDE_DELAY_MS, nullptr);
        return 0;
    }

    case WM_TIMER:
        if (wParam == TIMER_SEEK) {
            // 시크바 부드러운 갱신 (~60fps)
            if (!g_seekDragging && g_hSeek) {
                auto st = g_player.state();
                if (st == PlayerState::Playing || st == PlayerState::Paused) {
                    double pos = g_player.position();
                    double dur = g_player.duration();
                    // seek 목표 위치에 실제 재생 위치가 근접하거나 타임아웃(~2초)이면 해제
                    if (g_seekPendingPos >= 0.0) {
                        ++g_seekPendingTick;
                        bool nearTarget = std::abs(pos - g_seekPendingPos) < 2.0;
                        bool timedOut   = g_seekPendingTick > 120; // 120 * 16ms ≈ 2초
                        if (nearTarget || timedOut)
                            g_seekPendingPos = -1.0;
                        else
                            pos = g_seekPendingPos; // 아직 멀면 목표 위치 유지
                    }
                    int ipos = (int)(pos * g_seekScale);
                    int cur  = (int)SendMessage(g_hSeek, TBM_GETPOS, 0, 0);
                    if (ipos != cur) {
                        SendMessage(g_hSeek, TBM_SETPOS, FALSE, ipos);
                        InvalidateRect(g_hSeek, nullptr, FALSE);
                    }
                    UpdateTimeStr(pos, dur);
                }
            }
            return 0;
        }
        if (wParam == TIMER_HIDE && g_hCtrlBar) {
            // 시크바 드래그 중이면 숨기지 않고 타이머 재시작
            if (g_seekDragging) {
                SetTimer(hWnd, TIMER_HIDE, HIDE_DELAY_MS, nullptr);
                return 0;
            }
            // 메뉴가 열려 있으면 숨기지 않고 타이머 재설정
            if (GetMenu(hWnd) && GetMenuState(GetMenu(hWnd), 0, MF_BYPOSITION) & MF_HILITE) {
                SetTimer(hWnd, TIMER_HIDE, HIDE_DELAY_MS, nullptr);
                return 0;
            }
            // 마우스 커서가 컨트롤바 위에 있으면 숨기지 않고 타이머 재시작
            {
                POINT pt; GetCursorPos(&pt);
                RECT rcBar; GetWindowRect(g_hCtrlBar, &rcBar);
                if (PtInRect(&rcBar, pt)) {
                    SetTimer(hWnd, TIMER_HIDE, HIDE_DELAY_MS, nullptr);
                    return 0;
                }
            }
            ShowCtrlBar(false);
        }
        if (wParam == TIMER_SUBOSD) {
            KillTimer(hWnd, TIMER_SUBOSD);
            g_subOsdActive = false;
            if (g_hSubWnd) PostMessage(g_hSubWnd, WM_UPDATE_SUB, 0, 0); // 실제 자막 복원
            return 0;
        }
        return 0;

    case WM_KEYDOWN:
        if (wParam == VK_SPACE) {
            PostMessage(hWnd, WM_COMMAND, MAKEWPARAM(ID_BTN_PLAY, BN_CLICKED), 0);
        }
        else if (wParam == 'F' || wParam == VK_RETURN) {
            ToggleFullscreen(hWnd);
        }
        else if (wParam == 'M') {
            // M 키: 음소거 토글
            PostMessage(hWnd, WM_COMMAND, MAKEWPARAM(ID_BTN_MUTE, BN_CLICKED), 0);
        }
        else if (wParam == VK_ESCAPE && g_fullscreen) {
            ToggleFullscreen(hWnd);
        }
        else if (wParam == 'V') {
            // V 키: 자막 켜기/끄기
            PostMessage(hWnd, WM_COMMAND, MAKEWPARAM(ID_MENU_SUB_TOGGLE, 0), 0);
        }
        else if (wParam == 'A') {
            // A 키: A 마커 설정
            PostMessage(hWnd, WM_COMMAND, MAKEWPARAM(ID_BTN_A, BN_CLICKED), 0);
        }
        else if (wParam == 'B') {
            // B 키: B 마커 설정
            PostMessage(hWnd, WM_COMMAND, MAKEWPARAM(ID_BTN_B, BN_CLICKED), 0);
        }
        else if (wParam == VK_RIGHT) {
            if (GetKeyState(VK_SHIFT) & 0x8000) {
                // Shift+Right: 다음 챕터로 이동
                if (!g_chapters.empty()) {
                    double pos = g_player.position();
                    for (const auto& ch : g_chapters) {
                        if (ch.startSec > pos + 0.5) {
                            DoSeekTo(ch.startSec);
                            break;
                        }
                    }
                }
            }
            else {
                DoSeekTo(g_player.position() + 5.0);
            }
        }
        else if (wParam == VK_LEFT) {
            if (GetKeyState(VK_SHIFT) & 0x8000) {
                // Shift+Left: 이전 챕터로 이동
                if (!g_chapters.empty()) {
                    double pos = g_player.position();
                    for (int i = (int)g_chapters.size() - 1; i >= 0; --i) {
                        if (g_chapters[i].startSec < pos - 1.0) {
                            DoSeekTo(g_chapters[i].startSec);
                            break;
                        }
                    }
                }
            }
            else {
                DoSeekTo(g_player.position() - 5.0);
            }
        }
        else if (wParam == VK_OEM_PERIOD) {
            // Shift + . (>) : 배속 증가 / . : 다음 프레임 (일시정지 중)
            if (GetKeyState(VK_SHIFT) & 0x8000)
                ApplySpeedIndex(g_speedIdx + 1);
            else if (g_player.state() == PlayerState::Paused)
                g_player.stepForward();
        }
        else if (wParam == VK_OEM_COMMA) {
            // Shift + , (<) : 배속 감소 / , : 이전 프레임 (일시정지 중)
            if (GetKeyState(VK_SHIFT) & 0x8000)
                ApplySpeedIndex(g_speedIdx - 1);
            else if (g_player.state() == PlayerState::Paused)
                g_player.stepBackward();
        }
        else if (wParam == VK_OEM_4) {
            // '[' : 배속 감소
            ApplySpeedIndex(g_speedIdx - 1);
        }
        else if (wParam == VK_OEM_6) {
            // ']' : 배속 증가
            ApplySpeedIndex(g_speedIdx + 1);
        }
        else if (wParam == 'H') {
            // H: 자막 0.1초 늦춤 (Shift+H: 싱크 초기화)
            if (GetKeyState(VK_SHIFT) & 0x8000) g_subOffset = 0.0;
            else                                g_subOffset += 0.1;
            ShowSubOffsetOsd();
            if (g_hSubWnd) PostMessage(g_hSubWnd, WM_UPDATE_SUB, 0, 0);
        }
        else if (wParam == 'G') {
            // G: 자막 0.1초 앞당김
            g_subOffset -= 0.1;
            ShowSubOffsetOsd();
            if (g_hSubWnd) PostMessage(g_hSubWnd, WM_UPDATE_SUB, 0, 0);
        }
        else if (wParam == VK_UP) {
            int v = (int)SendMessage(g_hVol, TBM_GETPOS, 0, 0);
            v = std::min(v + 5, 100);
            SendMessage(g_hVol, TBM_SETPOS, TRUE, v);
            g_player.setVolume(v / 100.0);
        }
        else if (wParam == VK_DOWN) {
            int v = (int)SendMessage(g_hVol, TBM_GETPOS, 0, 0);
            v = std::max(v - 5, 0);
            SendMessage(g_hVol, TBM_SETPOS, TRUE, v);
            g_player.setVolume(v / 100.0);
        }
        return 0;

    case WM_ERASEBKGND: {
        // WS_CLIPCHILDREN으로 자식 창 영역은 제외됨 — 나머지 여백만 검정
        RECT rcErase; GetClientRect(hWnd, &rcErase);
        FillRect((HDC)wParam, &rcErase, (HBRUSH)GetStockObject(BLACK_BRUSH));
        return 1;
    }
    case WM_PAINT: {
        // 자식 창(비디오·컨트롤바)이 전체를 덮으므로 BeginPaint/EndPaint만 처리
        PAINTSTRUCT ps;
        BeginPaint(hWnd, &ps);
        EndPaint(hWnd, &ps);
        return 0;
    }

    case WM_DROPFILES: {
        WCHAR path[MAX_PATH] = {};
        DragQueryFileW((HDROP)wParam, 0, path, MAX_PATH);
        DragFinish((HDROP)wParam);
        OpenPath(hWnd, path);
        return 0;
    }

    case WM_DESTROY:
        KillTimer(hWnd, TIMER_HIDE);
        KillTimer(hWnd, TIMER_SEEK);
        // 종료 전 현재 재생 위치 저장
        if (!g_currentPath.empty())
            ResumePosSave(g_currentPath, g_player.position(), g_player.duration());
        g_player.close();
        if (g_hFontBtn)   { DeleteObject(g_hFontBtn);   g_hFontBtn   = nullptr; }
        if (g_hFontTime)  { DeleteObject(g_hFontTime);  g_hFontTime  = nullptr; }
        if (g_hFontFName) { DeleteObject(g_hFontFName); g_hFontFName = nullptr; }
        if (g_hFontSub)   { DeleteObject(g_hFontSub);   g_hFontSub   = nullptr; }
        // GDI 브러시 캐시 해제
        if (g_brBg)     { DeleteObject(g_brBg);     g_brBg     = nullptr; }
        if (g_brTrack)  { DeleteObject(g_brTrack);  g_brTrack  = nullptr; }
        if (g_brFill)   { DeleteObject(g_brFill);   g_brFill   = nullptr; }
        if (g_brThumb)  { DeleteObject(g_brThumb);  g_brThumb  = nullptr; }
        if (g_brBtn)    { DeleteObject(g_brBtn);    g_brBtn    = nullptr; }
        if (g_brBtnHov) { DeleteObject(g_brBtnHov); g_brBtnHov = nullptr; }
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hWnd, message, wParam, lParam);
}

// ──────────────────────────────────────────────
// About 대화상자
// ──────────────────────────────────────────────
INT_PTR CALLBACK About(HWND hDlg, UINT message, WPARAM wParam, LPARAM lParam) {
    UNREFERENCED_PARAMETER(lParam);
    switch (message) {
    case WM_INITDIALOG: return (INT_PTR)TRUE;
    case WM_COMMAND:
        if (LOWORD(wParam) == IDOK || LOWORD(wParam) == IDCANCEL) {
            EndDialog(hDlg, LOWORD(wParam));
            return (INT_PTR)TRUE;
        }
        break;
    }
    return (INT_PTR)FALSE;
}

// ──────────────────────────────────────────────
// 창 등록
// ──────────────────────────────────────────────
ATOM MyRegisterClass(HINSTANCE hInstance) {
    WNDCLASSEXW wcex{ sizeof(wcex) };
    wcex.style         = CS_DBLCLKS;  // CS_HREDRAW|CS_VREDRAW 제거 — 리사이즈 시 전체 재그리기 방지
    wcex.lpfnWndProc   = WndProc;
    wcex.hInstance     = hInstance;
    wcex.hIcon         = LoadIcon(hInstance, MAKEINTRESOURCE(IDI_PLAINPLAYER));
    wcex.hCursor       = LoadCursor(nullptr, IDC_ARROW);
    wcex.hbrBackground = nullptr; // 자식 창이 전체를 덮으므로 자동 배경 지우기 불필요
    wcex.lpszMenuName  = MAKEINTRESOURCEW(IDC_PLAINPLAYER);
    wcex.lpszClassName = g_szClass;
    wcex.hIconSm       = LoadIcon(hInstance, MAKEINTRESOURCE(IDI_SMALL));
    return RegisterClassExW(&wcex);
}

// ──────────────────────────────────────────────
// 엔트리 포인트
// ──────────────────────────────────────────────
int APIENTRY wWinMain(_In_ HINSTANCE hInstance,
                      _In_opt_ HINSTANCE,
                      _In_ LPWSTR lpCmdLine,
                      _In_ int nCmdShow)
{
    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    (void)hrCom; // S_OK 또는 S_FALSE(이미 초기화) 모두 정상

    // 기본 타이머 해상도(~15.6ms)에서는 sleep_for(1~2ms)가 실제로 최대 15ms까지
    // 잠들어 프레임 표시 타이밍이 흔들린다. 프로세스 동안 1ms 해상도를 요청.
    timeBeginPeriod(1);

    g_hInst = hInstance;
    LoadStringW(hInstance, IDS_APP_TITLE,    g_szTitle, MAX_LOADSTRING);
    LoadStringW(hInstance, IDC_PLAINPLAYER,  g_szClass, MAX_LOADSTRING);
    MyRegisterClass(hInstance);

    HWND hWnd = CreateWindowExW(WS_EX_ACCEPTFILES,
        g_szClass, L"PlainPlayer",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, 0, 1280, 780,
        nullptr, nullptr, hInstance, nullptr);
    if (!hWnd) return 1;

    ShowWindow(hWnd, nCmdShow);
    UpdateWindow(hWnd);

    // 커맨드라인 인수로 파일 경로가 전달된 경우 바로 열기
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        if (argc >= 2 && argv[1][0] != L'\0')
            OpenPath(hWnd, argv[1]);
        LocalFree(argv);
    }

    HACCEL hAccel = LoadAccelerators(hInstance, MAKEINTRESOURCE(IDC_PLAINPLAYER));
    MSG msg{};
    while (GetMessage(&msg, nullptr, 0, 0)) {
        if (!TranslateAccelerator(msg.hwnd, hAccel, &msg)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
    }

    timeEndPeriod(1);
    CoUninitialize();
    return (int)msg.wParam;
}
