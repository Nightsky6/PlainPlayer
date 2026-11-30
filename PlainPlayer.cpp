// PlainPlayer.cpp — FFmpeg + D3D11 + WASAPI + WinAPI 동영상 플레이어

#include "framework.h"
#include "PlainPlayer.h"
#include "Player.h"
#include "SubtitleParser.h"
#include "ControlBar.h"
#include "Osd.h"
#include "UiGfx.h"
#include <commdlg.h>
#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <string>
#include <algorithm>
#include <vector>
#include <sstream>
#include <timeapi.h>

#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "Comdlg32.lib")
#pragma comment(lib, "Comctl32.lib")
#pragma comment(lib, "dwmapi.lib")

// ──────────────────────────────────────────────
// 상수
// ──────────────────────────────────────────────
#define MAX_LOADSTRING   100
#define TIMER_HIDE       1    // 컨트롤바 자동 숨김 타이머 ID
#define TIMER_SEEK       2    // 재생 위치 표시 갱신 타이머 ID
#define HIDE_DELAY_MS    2500 // 마우스를 멈추고 2.5초 후 숨김
#define SEEK_INTERVAL_MS 33   // ~30fps 위치 갱신

// 명령 ID (컨트롤바 버튼·단축키·메뉴가 공유)
#define ID_BTN_OPEN        201
#define ID_BTN_PLAY        202
#define ID_BTN_STOP        203
#define ID_BTN_MUTE        207
#define ID_BTN_SPEED       208
#define ID_BTN_AB          209   // 구간 반복: 시작점 → 끝점 → 해제 순환
#define ID_BTN_FULLSCREEN  210
#define ID_BTN_MORE        211
#define ID_MENU_SPEED_BASE 420   // 재생 속도 메뉴 (420 ~ 427)
#define ID_MENU_SPEED_SLOWER 430 // 재생 속도 −0.1
#define ID_MENU_SPEED_FASTER 431 // 재생 속도 +0.1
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
static HWND  g_hSubWnd   = nullptr;   // 자막 오버레이 창
static ui::ControlBar g_bar;          // 반투명 오버레이 컨트롤바
static ui::Osd        g_osd;          // 화면 알림

static Player g_player;
static bool   g_seekDragging  = false;
static bool   g_seekWasPlaying = false; // 드래그 시작 전 재생 중이었는지
static double g_seekPendingPos  = -1.0; // seek 목표 위치 (-1 = 없음) — 반영될 때까지 표시 유지
static int    g_seekPendingTick = 0;    // pending 경과 tick 수 (타임아웃용)
static double g_dispPos       = 0.0;    // 컨트롤바에 표시할 재생 위치
static bool   g_fullscreen    = false;
static bool   g_ctrlVisible   = false;
static bool   g_menuOpen      = false;  // 팝업 메뉴가 열려 있는 동안 자동 숨김 보류
static int    g_volume        = 80;     // 0~100
static bool   g_muted         = false;
static RECT   g_savedWinRect{};
static std::wstring g_fileTitle;        // 컨트롤바에 표시할 파일 이름

static DWORD  g_lastSeekTick = 0;

// 자막 상태
static std::vector<SubtitleEntry> g_subtitles;
static bool        g_subEnabled  = true;   // 자막 표시 여부
static std::wstring g_subCurrent;           // 현재 표시 중인 자막 텍스트
static double       g_subOffset = 0.0;    // 자막 싱크 오프셋(초). + = 늦춤, − = 당김
static HFONT        g_hFontSub   = nullptr; // 자막 폰트

// 챕터 정보
static std::vector<ChapterInfo> g_chapters;

// 재생 준비 중 화면 표시 여부
static std::atomic<bool> g_prebuffering{ false };

// A-B 구간 반복
static double g_abA      = -1.0;   // A 마커 (초), -1 = 미설정
static double g_abB      = -1.0;   // B 마커 (초), -1 = 미설정
static bool   g_abActive = false;  // A·B 모두 설정됐을 때 true

// 재생 속도 단계
static const double SPEED_STEPS[] = { 0.5, 0.75, 1.0, 1.25, 1.5, 2.0, 3.0, 4.0 };
static const int    SPEED_COUNT   = 8;
static const double SPEED_MIN       = 0.5;  // 측정으로 검증한 범위
static const double SPEED_MAX       = 4.0;  // 일반 PC 플레이어(팟플레이어·VLC) 수준
static const double SPEED_FINE_STEP = 0.1;  // X / C: 0.1배씩 (팟플레이어 방식)
static double       g_speed         = 1.0;  // 현재 배속 (단계 사이 값도 가능)

// onProgress UI 갱신 스로틀 타임스탬프
static std::chrono::steady_clock::time_point g_lastUIUpdate{};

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
// 컨트롤바 상태 반영
// ──────────────────────────────────────────────
static bool HasMedia() {
    return g_player.state() != PlayerState::Idle;
}

// 현재 앱 상태를 컨트롤바에 전달 (바뀐 경우에만 다시 그려짐)
static void PushBarState() {
    ui::BarState s;
    s.hasMedia      = HasMedia();
    s.playing       = g_player.state() == PlayerState::Playing;
    s.pos           = g_dispPos;
    s.dur           = g_player.duration();
    s.volume        = g_volume;
    s.muted         = g_muted;
    s.speed         = g_speed;
    s.abA           = g_abA;
    s.abB           = g_abActive ? g_abB : -1.0;
    s.subsAvailable = !g_subtitles.empty();
    s.subsOn        = g_subEnabled;
    s.fullscreen    = g_fullscreen;
    s.title         = g_fileTitle;
    s.chapters.reserve(g_chapters.size());
    for (const auto& c : g_chapters) s.chapters.emplace_back(c.startSec, c.title);
    g_bar.SetState(s);
}

// 자막 창: 컨트롤바가 보일 때는 그 위로 올라가도록 높이를 맞춤
static void LayoutSubtitleWindow() {
    if (!g_hSubWnd || !g_hMain) return;
    RECT rc; GetClientRect(g_hMain, &rc);
    const int W = rc.right, H = rc.bottom;
    const int vidH = std::max(1, H - (g_ctrlVisible ? g_bar.HeightPx() * 3 / 5 : 0));
    SetWindowPos(g_hSubWnd, nullptr, 0, 0, W, vidH, SWP_NOZORDER | SWP_NOACTIVATE);
    // 폰트 크기를 창 높이에 비례 (4.5%)
    if (g_hFontSub) { DeleteObject(g_hFontSub); g_hFontSub = nullptr; }
    const int fontSize = std::max(16, H * 45 / 1000);
    g_hFontSub = CreateFontW(fontSize, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"맑은 고딕");
    g_subCurrent = L"\x1";   // 다음 갱신 때 강제로 다시 그리기
    PostMessage(g_hSubWnd, WM_UPDATE_SUB, 0, 0);
}

// 컨트롤바 표시/숨김 (페이드)
static void ShowCtrlBar(bool show) {
    if (show && !HasMedia()) show = false;   // 파일이 없을 땐 안내 화면만
    if (show == g_ctrlVisible) return;
    g_ctrlVisible = show;
    if (show) PushBarState();
    g_bar.Show(show);
    LayoutSubtitleWindow();
    // 전체 화면에서 컨트롤바가 숨으면 마우스 커서도 숨김
    if (g_fullscreen && !show) SetCursor(nullptr);
}

// 마우스 움직임 등 사용자 활동 → 컨트롤바 표시 + 숨김 타이머 재시작
static void NoteActivity() {
    if (!g_ctrlVisible) ShowCtrlBar(true);
    if (g_hMain) SetTimer(g_hMain, TIMER_HIDE, HIDE_DELAY_MS, nullptr);
}

// 배속 적용 (버튼·단축키·메뉴 공용).
// 0.01 단위로 반올림해 0.1씩 더하고 빼도 부동소수 오차가 쌓이지 않게 한다.
static void ApplySpeed(double spd) {
    spd = std::clamp(std::round(spd * 100.0) / 100.0, SPEED_MIN, SPEED_MAX);
    g_speed = spd;
    g_player.setSpeed(spd);
    WCHAR txt[32]; swprintf_s(txt, L"재생 속도  %.3gx", spd);
    g_osd.Show(txt);
    PushBarState();
}

// 현재 배속의 바로 위/아래 기본 단계 (단계 사이 값이면 그 방향의 가장 가까운 단계)
static double NextSpeedStep(bool up) {
    if (up) {
        for (double s : SPEED_STEPS) if (s > g_speed + 1e-6) return s;
        return SPEED_STEPS[SPEED_COUNT - 1];
    }
    for (int i = SPEED_COUNT - 1; i >= 0; --i)
        if (SPEED_STEPS[i] < g_speed - 1e-6) return SPEED_STEPS[i];
    return SPEED_STEPS[0];
}

static void DoSeekTo(double sec) {
    sec = std::max(0.0, std::min(sec, g_player.duration()));
    g_seekPendingPos  = sec;
    g_seekPendingTick = 0;
    g_dispPos = sec;
    g_player.seek(sec);
    PushBarState();
}

// 볼륨 설정 (0~100). osd=true면 화면 알림 표시
static void SetVolume(int v, bool osd) {
    g_volume = std::clamp(v, 0, 100);
    if (g_muted && g_volume > 0) g_muted = false;   // 볼륨을 올리면 음소거 해제
    g_player.setVolume(g_muted ? 0.0 : g_volume / 100.0);
    if (osd) {
        WCHAR txt[32]; swprintf_s(txt, L"볼륨  %d%%", g_volume);
        g_osd.Show(txt, g_volume / 100.0);
    }
    PushBarState();
}

static void LayoutControls(HWND hWnd) {
    RECT rc; GetClientRect(hWnd, &rc);
    const int W = rc.right, H = rc.bottom;
    // 비디오 창은 전체 크기 (오버레이들은 그 위에 겹침)
    if (g_hVideo) SetWindowPos(g_hVideo, HWND_BOTTOM, 0, 0, W, H, SWP_NOACTIVATE);
    g_bar.Layout(W, H);
    g_osd.Layout(W, H);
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
    hr = frame->Commit();
    if (SUCCEEDED(hr)) hr = encoder->Commit();

    if (frame)   frame->Release();
    if (props)   props->Release();
    if (encoder) encoder->Release();
    if (stream)  stream->Release();
    if (wic)     wic->Release();

    if (FAILED(hr)) {
        MessageBoxW(hWnd, L"이미지를 저장하지 못했습니다.", L"캡처", MB_ICONERROR);
        return;
    }
    // 저장 완료: 확인 버튼이 필요한 대화상자 대신 화면 알림
    std::wstring name = path;
    size_t slash = name.find_last_of(L"\\/");
    if (slash != std::wstring::npos) name = name.substr(slash + 1);
    g_osd.Show(L"캡처 저장됨  ·  " + name);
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

// 자막 싱크 값을 화면 알림으로 표시
static void ShowSubOffsetOsd() {
    WCHAR buf[48];
    swprintf_s(buf, L"자막 싱크  %+.1f초", g_subOffset);  // + 늦춤 / − 당김
    g_osd.Show(buf);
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

// ──────────────────────────────────────────────
// 메뉴 (⋯ 버튼 · 우클릭) — 메뉴바 대신 팝업으로
// ──────────────────────────────────────────────
static void ShowMainMenu(HWND hWnd, POINT screenPt, bool fromBar) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, IDM_OPEN, L"열기...\tCtrl+O");

    HMENU recent = CreatePopupMenu();
    if (g_mruList.empty()) {
        AppendMenuW(recent, MF_STRING | MF_GRAYED, IDM_RECENT_0, L"(없음)");
    } else {
        for (int i = 0; i < (int)g_mruList.size(); i++) {
            std::wstring fname = g_mruList[i];
            size_t slash = fname.find_last_of(L"\\/");
            if (slash != std::wstring::npos) fname = fname.substr(slash + 1);
            WCHAR label[MAX_PATH + 8];
            swprintf_s(label, L"&%d  %s", (i + 1) % 10, fname.c_str());
            AppendMenuW(recent, MF_STRING, IDM_RECENT_BASE + i, label);
        }
    }
    AppendMenuW(m, MF_POPUP, (UINT_PTR)recent, L"최근 파일");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);

    const UINT media = HasMedia() ? 0 : MF_GRAYED;
    AppendMenuW(m, MF_STRING | media, ID_MENU_SUB_OPEN, L"자막 파일 열기...");
    AppendMenuW(m, MF_STRING | (g_subtitles.empty() ? MF_GRAYED : 0) | (g_subEnabled ? MF_CHECKED : 0),
        ID_MENU_SUB_TOGGLE, L"자막 표시\tV");

    HMENU speed = CreatePopupMenu();
    int checked = -1;
    for (int i = 0; i < SPEED_COUNT; i++)
        if (std::abs(SPEED_STEPS[i] - g_speed) < 1e-6) checked = i;
    if (checked < 0) {   // 단계 사이 값(X/C로 조절)이면 맨 위에 현재 값 표시
        WCHAR cur[32]; swprintf_s(cur, L"현재  %.3gx", g_speed);
        AppendMenuW(speed, MF_STRING | MF_GRAYED, 0, cur);
        AppendMenuW(speed, MF_SEPARATOR, 0, nullptr);
    }
    for (int i = 0; i < SPEED_COUNT; i++) {
        WCHAR t[48];
        if (SPEED_STEPS[i] == 1.0) swprintf_s(t, L"%.3gx (보통)\tZ", SPEED_STEPS[i]);
        else                       swprintf_s(t, L"%.3gx", SPEED_STEPS[i]);
        AppendMenuW(speed, MF_STRING, ID_MENU_SPEED_BASE + i, t);
    }
    if (checked >= 0)
        CheckMenuRadioItem(speed, ID_MENU_SPEED_BASE, ID_MENU_SPEED_BASE + SPEED_COUNT - 1,
            ID_MENU_SPEED_BASE + checked, MF_BYCOMMAND);
    AppendMenuW(speed, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(speed, MF_STRING, ID_MENU_SPEED_SLOWER, L"느리게  −0.1\tX");
    AppendMenuW(speed, MF_STRING, ID_MENU_SPEED_FASTER, L"빠르게  +0.1\tC");
    AppendMenuW(m, MF_POPUP | media, (UINT_PTR)speed, L"재생 속도");
    AppendMenuW(m, MF_STRING | media, IDM_CAPTURE, L"화면 캡처 저장...\tCtrl+S");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g_fullscreen ? MF_CHECKED : 0), ID_BTN_FULLSCREEN, L"전체 화면\tF");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_ABOUT, L"정보 · 단축키");
    AppendMenuW(m, MF_STRING, IDM_EXIT, L"끝내기");

    g_menuOpen = true;
    // ⋯ 버튼에서 열면 버튼 위쪽으로 펼침
    const UINT flags = TPM_RIGHTBUTTON | (fromBar ? (TPM_BOTTOMALIGN | TPM_RIGHTALIGN) : 0);
    TrackPopupMenuEx(m, flags, screenPt.x, screenPt.y, hWnd, nullptr);
    g_menuOpen = false;
    DestroyMenu(m);   // 하위 메뉴도 함께 해제됨
    NoteActivity();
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
        g_currentPath.clear();
        ShowCtrlBar(false);
        if (g_hVideo) InvalidateRect(g_hVideo, nullptr, FALSE);
        return;
    }
    g_currentPath = path;
    MruAdd(path);
    g_lastUIUpdate = {};   // 스로틀 타임스탬프 초기화
    g_dispPos = 0.0;
    g_seekPendingPos = -1.0;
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
        // UI 스레드에서 비디오 창 갱신 (준비 중 화면 제거)
        if (g_hVideo) InvalidateRect(g_hVideo, nullptr, FALSE);
    };

    // 창 제목·컨트롤바 제목: 파일 이름
    g_fileTitle = path;
    size_t slash = g_fileTitle.find_last_of(L"\\/");
    if (slash != std::wstring::npos) g_fileTitle = g_fileTitle.substr(slash + 1);
    SetWindowTextW(hWnd, (g_fileTitle + L" — PlainPlayer").c_str());

    // A-B 마커 초기화
    g_abA = -1.0; g_abB = -1.0; g_abActive = false;

    // 속도 1.0x 로 초기화 — play() 전에 설정해야 재생 시작 직후 큐 flush가 발생하지 않음
    g_speed = 1.0;
    g_player.setSpeed(1.0);
    g_player.setVolume(g_muted ? 0.0 : g_volume / 100.0);
    g_prebuffering.store(true);
    if (g_hVideo) {
        InvalidateRect(g_hVideo, nullptr, FALSE);
        UpdateWindow(g_hVideo);
    }
    // 저장된 재생 위치가 있으면 play() 전에 seek → play() 한 번만 호출
    double resumePos = ResumePosLoad(path);
    if (resumePos > 5.0) {
        g_player.seek(resumePos);
        g_dispPos = resumePos;
        g_osd.Show(L"이어서 재생  ·  " + ui::FormatTime(resumePos));
    }

    g_player.play();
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
    // 자막창 초기화
    if (g_hSubWnd) DrawSubtitle(g_hSubWnd, L"");

    PushBarState();
    NoteActivity();   // 파일을 열면 컨트롤바를 잠깐 보여줌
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
        SetWindowLongW(hWnd, GWL_STYLE, WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN);
        SetWindowPos(hWnd, HWND_TOP,
            mi.rcMonitor.left, mi.rcMonitor.top,
            mi.rcMonitor.right  - mi.rcMonitor.left,
            mi.rcMonitor.bottom - mi.rcMonitor.top,
            SWP_NOZORDER | SWP_FRAMECHANGED);
        g_fullscreen = true;
        // 전체화면 진입 시 컨트롤바를 숨기고 마우스를 움직이면 다시 표시
        ShowCtrlBar(false);
    } else {
        SetWindowLongW(hWnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN);
        SetWindowPos(hWnd, nullptr,
            g_savedWinRect.left, g_savedWinRect.top,
            g_savedWinRect.right  - g_savedWinRect.left,
            g_savedWinRect.bottom - g_savedWinRect.top,
            SWP_NOZORDER | SWP_FRAMECHANGED);
        g_fullscreen = false;
        NoteActivity();
    }
    PushBarState();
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
        if (!g_subEnabled || g_subtitles.empty()) {
            if (!g_subCurrent.empty()) { g_subCurrent.clear(); DrawSubtitle(hWnd, L""); }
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
    // 자막 창은 WS_EX_TRANSPARENT라 보통 마우스를 받지 않음 — 받으면 영상 창으로 넘김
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
        RECT rc; GetClientRect(hWnd, &rc);
        const auto st = g_player.state();
        if (st == PlayerState::Idle) {
            ui::PaintIdleScreen(ps.hdc, rc, GetDpiForWindow(hWnd), false);   // 안내 화면
        } else if (g_prebuffering.load()) {
            ui::PaintIdleScreen(ps.hdc, rc, GetDpiForWindow(hWnd), true);    // 재생 준비 중
        } else if (st == PlayerState::Stopped) {
            HBRUSH br = CreateSolidBrush(RGB(14, 14, 16));
            FillRect(ps.hdc, &rc, br);
            DeleteObject(br);
        }
        EndPaint(hWnd, &ps);
        return 0;
    }
    case WM_LBUTTONUP:
        // 파일이 없을 때 안내 화면을 클릭하면 열기
        if (!HasMedia()) OpenFile(g_hMain);
        return 0;
    case WM_LBUTTONDBLCLK:
        if (HasMedia()) ToggleFullscreen(GetParent(hWnd));
        return 0;
    case WM_RBUTTONUP: {
        POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ClientToScreen(hWnd, &pt);
        ShowMainMenu(g_hMain, pt, false);
        return 0;
    }
    case WM_MOUSEMOVE: {
        // 같은 위치에서 반복되는 WM_MOUSEMOVE(커서 숨김 등으로 발생)는 무시
        static LPARAM s_last = -1;
        if (lParam != s_last) { s_last = lParam; NoteActivity(); }
        return 0;
    }
    case WM_SETCURSOR:
        // 전체 화면에서 컨트롤바가 숨어 있으면 커서도 숨김
        if (LOWORD(lParam) == HTCLIENT && g_fullscreen && !g_ctrlVisible) {
            SetCursor(nullptr);
            return TRUE;
        }
        break;
    case WM_KEYDOWN:
        SendMessage(g_hMain, WM_KEYDOWN, wParam, lParam);
        return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

// ──────────────────────────────────────────────
// 어두운 테마
// ──────────────────────────────────────────────
static DWORD WindowsBuild() {
    using RtlGetVersion_t = LONG (WINAPI*)(OSVERSIONINFOW*);
    static DWORD build = 0;
    if (!build) {
        OSVERSIONINFOW vi{ sizeof(vi) };
        if (auto fn = (RtlGetVersion_t)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"))
            if (fn(&vi) == 0) build = vi.dwBuildNumber;
    }
    return build;
}

// 팝업 메뉴를 어둡게: Windows가 공식 API로 제공하지 않아, 탐색기·메모장 등이 쓰는
// uxtheme의 비공개 함수(서수 135 SetPreferredAppMode, 136 FlushMenuThemes)를 사용.
// Windows 10 1903(빌드 18362) 이상에서만 시도하고, 실패하면 밝은 메뉴로 남는다.
static void EnableDarkMenus() {
    if (WindowsBuild() < 18362) return;
    HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!ux) return;
    using SetPreferredAppMode_t = int (WINAPI*)(int);
    using FlushMenuThemes_t     = void (WINAPI*)();
    auto setMode = (SetPreferredAppMode_t)GetProcAddress(ux, MAKEINTRESOURCEA(135));
    auto flush   = (FlushMenuThemes_t)GetProcAddress(ux, MAKEINTRESOURCEA(136));
    if (setMode) setMode(2 /* ForceDark */);
    if (flush) flush();
}

// 제목 표시줄을 어둡게 (Windows 10 2004+ 공식 속성, Windows 11은 색까지 지정)
static void ApplyDarkTitleBar(HWND hWnd) {
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hWnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    if (WindowsBuild() >= 22000) {
        COLORREF caption = RGB(14, 14, 16), text = RGB(225, 228, 235);
        DwmSetWindowAttribute(hWnd, 35 /* DWMWA_CAPTION_COLOR */, &caption, sizeof(caption));
        DwmSetWindowAttribute(hWnd, 36 /* DWMWA_TEXT_COLOR */, &text, sizeof(text));
    }
}

// ──────────────────────────────────────────────
// 메인 창 프로시저
// ──────────────────────────────────────────────
LRESULT CALLBACK WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE: {
        g_hMain = hWnd;
        ApplyDarkTitleBar(hWnd);

        INITCOMMONCONTROLSEX icce{ sizeof(icce), ICC_WIN95_CLASSES };
        InitCommonControlsEx(&icce);

        // ── 비디오 창 ──
        WNDCLASSEXW vcx{sizeof(vcx)};
        vcx.lpfnWndProc   = VideoWndProc;
        vcx.hInstance     = g_hInst;
        vcx.hCursor       = LoadCursor(nullptr, IDC_ARROW);
        vcx.lpszClassName = L"PPVideoWnd";
        vcx.style         = CS_DBLCLKS;
        RegisterClassExW(&vcx);
        g_hVideo = CreateWindowExW(0, L"PPVideoWnd", nullptr,
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
            0, 0, 1280, 720, hWnd, nullptr, g_hInst, nullptr);

        // ── 자막 오버레이 창 (레이어드, 비디오 위에 올림, 마우스 통과) ──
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
        SetLayeredWindowAttributes(g_hSubWnd, 0, 0, LWA_ALPHA); // 초기 투명

        // ── 컨트롤바 · 화면 알림 ──
        g_bar.Create(hWnd, g_hInst);
        g_osd.Create(hWnd, g_hInst);

        g_bar.onCommand = [hWnd](ui::BarCmd c) {
            switch (c) {
            case ui::BarCmd::PlayPause:  SendMessage(hWnd, WM_COMMAND, ID_BTN_PLAY, 0); break;
            case ui::BarCmd::Stop:       SendMessage(hWnd, WM_COMMAND, ID_BTN_STOP, 0); break;
            case ui::BarCmd::Mute:       SendMessage(hWnd, WM_COMMAND, ID_BTN_MUTE, 0); break;
            case ui::BarCmd::Speed:      SendMessage(hWnd, WM_COMMAND, ID_BTN_SPEED, 0); break;
            case ui::BarCmd::AB:         SendMessage(hWnd, WM_COMMAND, ID_BTN_AB, 0); break;
            case ui::BarCmd::Subtitles:  SendMessage(hWnd, WM_COMMAND, ID_MENU_SUB_TOGGLE, 0); break;
            case ui::BarCmd::Fullscreen: SendMessage(hWnd, WM_COMMAND, ID_BTN_FULLSCREEN, 0); break;
            case ui::BarCmd::More:       SendMessage(hWnd, WM_COMMAND, ID_BTN_MORE, 0); break;
            }
        };
        g_bar.onVolume = [](int v) { SetVolume(v, false); };
        g_bar.onSeekBegin = [](double sec) {
            g_seekWasPlaying = (g_player.state() == PlayerState::Playing);
            g_seekDragging = true;
            // 드래그 중 연속 seek로 인한 prebuffer 반복을 막기 위해 일시정지
            if (g_seekWasPlaying) g_player.pause();
            g_lastSeekTick = GetTickCount();
            DoSeekTo(sec);
        };
        g_bar.onSeekMove = [](double sec) {
            DWORD now = GetTickCount();
            if (now - g_lastSeekTick >= 100) {          // 최대 초당 ~10회로 제한
                g_lastSeekTick = now;
                DoSeekTo(sec);
            }
        };
        g_bar.onSeekEnd = [hWnd](double sec) {
            g_seekDragging = false;
            DoSeekTo(sec);
            if (g_seekWasPlaying) g_player.play();
            SetTimer(hWnd, TIMER_SEEK, SEEK_INTERVAL_MS, nullptr);
            PushBarState();
        };
        g_bar.onActivity = []() { NoteActivity(); };
        g_bar.onPassThrough = [](UINT msg, WPARAM wp, LPARAM lp) {
            // 빈 그라데이션 영역 → 영상 창 좌표로 바꿔서 전달
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            MapWindowPoints(g_bar.Hwnd(), g_hVideo, &pt, 1);
            SendMessage(g_hVideo, msg, wp, MAKELPARAM(pt.x, pt.y));
        };

        MruLoad();
        g_player.setVolume(g_volume / 100.0);
        LayoutControls(hWnd);
        return 0;
    }

    case WM_DISPLAYCHANGE:   // 해상도/모니터 구성 변경, Windows HDR 켜기·끄기
    case WM_EXITSIZEMOVE:    // 창을 다른 모니터로 옮겼을 수 있음
        if (g_player.updateOutputMode() && g_hVideo)
            InvalidateRect(g_hVideo, nullptr, FALSE);
        return DefWindowProc(hWnd, message, wParam, lParam);

    case WM_DPICHANGED: {
        // 다른 배율의 모니터로 옮김 → Windows가 제안한 크기로 조정 (자식들은 WM_SIZE에서 재배치)
        const RECT* r = reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(hWnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
            SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }

    case WM_SIZE:
        if (wParam != SIZE_MINIMIZED) {
            RECT rc; GetClientRect(hWnd, &rc);
            LayoutControls(hWnd);
            g_player.resizeRenderer(rc.right, rc.bottom);
            LayoutSubtitleWindow();
            if (g_hVideo) InvalidateRect(g_hVideo, nullptr, FALSE);
        }
        return 0;

    case WM_COMMAND: {
        int id = LOWORD(wParam);
        if (id == ID_BTN_OPEN || id == IDM_OPEN) {
            OpenFile(hWnd);
        } else if (id == ID_BTN_PLAY) {
            auto st = g_player.state();
            if (st == PlayerState::Playing) {
                g_player.pause();
                KillTimer(hWnd, TIMER_SEEK);
            } else if (st == PlayerState::Paused) {
                g_player.play();
                SetTimer(hWnd, TIMER_SEEK, SEEK_INTERVAL_MS, nullptr);
            } else if (st == PlayerState::Stopped || st == PlayerState::Finished) {
                // 정지/종료 후 재생: 처음부터 다시 시작
                g_player.seek(0.0);
                g_player.play();
                SetTimer(hWnd, TIMER_SEEK, SEEK_INTERVAL_MS, nullptr);
                if (g_hVideo) InvalidateRect(g_hVideo, nullptr, FALSE);
            }
            PushBarState();
        } else if (id == ID_BTN_STOP) {
            // Idle/Stopped 상태에서 onFinished가 남긴 낡은 메시지가 처리될 경우 무시
            auto stNow = g_player.state();
            if (stNow == PlayerState::Idle || stNow == PlayerState::Stopped) {
                KillTimer(hWnd, TIMER_SEEK);
                PushBarState();
                return 0;
            }
            // A-B 마커 초기화
            g_abA = -1.0; g_abB = -1.0; g_abActive = false;
            // 정지 = 처음부터 다시 시작 의사 → 저장된 위치 삭제
            if (!g_currentPath.empty())
                ResumePosSave(g_currentPath, 0.0, g_player.duration());
            g_player.stop();
            KillTimer(hWnd, TIMER_SEEK);
            g_dispPos = 0.0;
            g_seekPendingPos = -1.0;
            if (g_hVideo) InvalidateRect(g_hVideo, nullptr, FALSE);
            PushBarState();
            NoteActivity();   // 정지하면 다시 재생할 수 있게 컨트롤바 표시
        } else if (id == IDM_ABOUT) {
            MessageBoxW(hWnd,
                L"PlainPlayer\nFFmpeg + D3D11 + WASAPI + WinAPI\n\n"
                L"Space\t재생 / 일시정지\n"
                L"← →\t5초 이동  (Shift: 챕터 이동)\n"
                L"↑ ↓ · 휠\t볼륨\n"
                L"M\t음소거\n"
                L"[ ]  < >\t재생 속도 한 단계 느리게 / 빠르게\n"
                L"X / C\t0.1배씩 느리게 / 빠르게\n"
                L"Z · Backspace\t보통 속도 (1.0x)로\n"
                L", .\t프레임 단위 이동 (일시정지 중)\n"
                L"A / B\t구간 반복 시작점 / 끝점\n"
                L"V\t자막 켜기·끄기\n"
                L"G / H\t자막 싱크 앞당김 / 늦춤 (Shift+H: 초기화)\n"
                L"F · Enter · 더블클릭\t전체 화면\n"
                L"Ctrl+O\t열기       Ctrl+S\t화면 캡처",
                L"정보 · 단축키", MB_OK);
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
                g_subCurrent = L"\x1";
                g_subEnabled = true;
                if (g_hSubWnd) PostMessage(g_hSubWnd, WM_UPDATE_SUB, 0, 0);
                g_osd.Show(g_subtitles.empty() ? L"자막을 읽지 못했습니다" : L"자막 불러옴");
                PushBarState();
            }
        } else if (id == ID_MENU_SUB_TOGGLE) {
            if (g_subtitles.empty()) {
                g_osd.Show(L"자막 없음");
            } else {
                g_subEnabled = !g_subEnabled;
                g_subCurrent = L"\x1";
                if (g_hSubWnd) PostMessage(g_hSubWnd, WM_UPDATE_SUB, 0, 0);
                g_osd.Show(g_subEnabled ? L"자막 켜짐" : L"자막 꺼짐");
            }
            PushBarState();
        } else if (id == ID_BTN_MUTE) {
            g_muted = !g_muted;
            g_player.setVolume(g_muted ? 0.0 : g_volume / 100.0);
            if (g_muted) g_osd.Show(L"음소거");
            else { WCHAR t[32]; swprintf_s(t, L"볼륨  %d%%", g_volume); g_osd.Show(t, g_volume / 100.0); }
            PushBarState();
        } else if (id == ID_BTN_SPEED) {
            // 클릭: 다음 단계, 마지막 단계에서는 처음으로 순환
            ApplySpeed(g_speed >= SPEED_MAX - 1e-6 ? SPEED_STEPS[0] : NextSpeedStep(true));
        } else if (id >= ID_MENU_SPEED_BASE && id < ID_MENU_SPEED_BASE + SPEED_COUNT) {
            ApplySpeed(SPEED_STEPS[id - ID_MENU_SPEED_BASE]);
        } else if (id == ID_MENU_SPEED_SLOWER || id == ID_MENU_SPEED_FASTER) {
            ApplySpeed(g_speed + (id == ID_MENU_SPEED_FASTER ? SPEED_FINE_STEP : -SPEED_FINE_STEP));
        } else if (id == ID_BTN_AB) {
            // 시작점 → 끝점 → 해제 순환
            if (g_abA < 0.0)       PostMessage(hWnd, WM_COMMAND, ID_BTN_A, 0);
            else if (!g_abActive)  PostMessage(hWnd, WM_COMMAND, ID_BTN_B, 0);
            else {
                g_abA = -1.0; g_abB = -1.0; g_abActive = false;
                g_osd.Show(L"구간 반복 해제");
                PushBarState();
            }
        } else if (id == ID_BTN_A) {
            // A 마커 설정: 현재 재생 위치
            double pos = g_player.position();
            if (g_abA >= 0.0 && g_abB < 0.0 && pos >= g_abA) {
                // A가 이미 있고 B가 없는 상태에서 다시 A 누르면 → 전체 초기화
                g_abA = -1.0; g_abB = -1.0; g_abActive = false;
                g_osd.Show(L"구간 반복 해제");
            } else {
                g_abA = pos;
                g_abB = -1.0;
                g_abActive = false;
                g_osd.Show(L"구간 반복 시작  " + ui::FormatTime(g_abA));
            }
            PushBarState();
        } else if (id == ID_BTN_B) {
            // B 마커 설정: A가 설정된 경우에만 유효
            if (g_abA >= 0.0) {
                double pos = g_player.position();
                if (pos > g_abA) {
                    g_abB = pos;
                    g_abActive = true;
                    g_osd.Show(L"구간 반복  " + ui::FormatTime(g_abA) + L" – " + ui::FormatTime(g_abB));
                    PushBarState();
                }
            }
        } else if (id == ID_BTN_FULLSCREEN) {
            ToggleFullscreen(hWnd);
        } else if (id == ID_BTN_MORE) {
            POINT pt; GetCursorPos(&pt);
            ShowMainMenu(hWnd, pt, true);
        }
        SetFocus(g_hMain);   // 클릭 후 키보드 포커스를 메인 창으로
        return 0;
    }

    case WM_UPDATE_UI:
        PushBarState();
        return 0;

    case WM_MOUSEMOVE:
        NoteActivity();
        return 0;

    case WM_MOUSEWHEEL: {
        // 휠: 볼륨 (한 칸에 5%)
        const int steps = GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA;
        if (steps && HasMedia()) SetVolume(g_volume + steps * 5, true);
        return 0;
    }

    case WM_TIMER:
        if (wParam == TIMER_SEEK) {
            // 재생 위치 표시 갱신 (~30fps)
            if (!g_seekDragging) {
                auto st = g_player.state();
                if (st == PlayerState::Playing || st == PlayerState::Paused) {
                    double pos = g_player.position();
                    // seek 목표 위치에 실제 재생 위치가 근접하거나 타임아웃(~2초)이면 해제
                    if (g_seekPendingPos >= 0.0) {
                        ++g_seekPendingTick;
                        bool nearTarget = std::abs(pos - g_seekPendingPos) < 2.0;
                        bool timedOut   = g_seekPendingTick > 60; // 60 * 33ms ≈ 2초
                        if (nearTarget || timedOut)
                            g_seekPendingPos = -1.0;
                        else
                            pos = g_seekPendingPos; // 아직 멀면 목표 위치 유지
                    }
                    g_dispPos = pos;
                    if (g_ctrlVisible) PushBarState();
                }
            }
            return 0;
        }
        if (wParam == TIMER_HIDE) {
            KillTimer(hWnd, TIMER_HIDE);
            // 드래그 중·메뉴 열림·커서가 바 위에 있음·일시정지/정지 → 숨기지 않음
            const auto st = g_player.state();
            if (g_bar.IsDragging() || g_menuOpen || g_bar.IsMouseOver() ||
                st != PlayerState::Playing) {
                SetTimer(hWnd, TIMER_HIDE, HIDE_DELAY_MS, nullptr);
                return 0;
            }
            ShowCtrlBar(false);
        }
        return 0;

    case WM_KEYDOWN: {
        const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        if (wParam == VK_SPACE) {
            PostMessage(hWnd, WM_COMMAND, MAKEWPARAM(ID_BTN_PLAY, BN_CLICKED), 0);
        }
        else if (wParam == 'F' || wParam == VK_RETURN) {
            if (HasMedia() || g_fullscreen) ToggleFullscreen(hWnd);
        }
        else if (wParam == 'M') {
            PostMessage(hWnd, WM_COMMAND, MAKEWPARAM(ID_BTN_MUTE, BN_CLICKED), 0);
        }
        else if (wParam == VK_ESCAPE && g_fullscreen) {
            ToggleFullscreen(hWnd);
        }
        else if (wParam == 'V') {
            PostMessage(hWnd, WM_COMMAND, MAKEWPARAM(ID_MENU_SUB_TOGGLE, 0), 0);
        }
        else if (wParam == 'A') {
            PostMessage(hWnd, WM_COMMAND, MAKEWPARAM(ID_BTN_A, BN_CLICKED), 0);
        }
        else if (wParam == 'B') {
            PostMessage(hWnd, WM_COMMAND, MAKEWPARAM(ID_BTN_B, BN_CLICKED), 0);
        }
        else if ((wParam == VK_RIGHT || wParam == VK_LEFT) && HasMedia()) {
            const bool fwd = (wParam == VK_RIGHT);
            if (shift) {
                // Shift+→/←: 다음/이전 챕터로 이동
                const double pos = g_player.position();
                if (fwd) {
                    for (size_t i = 0; i < g_chapters.size(); ++i)
                        if (g_chapters[i].startSec > pos + 0.5) {
                            DoSeekTo(g_chapters[i].startSec);
                            g_osd.Show(g_chapters[i].title);
                            break;
                        }
                } else {
                    for (int i = (int)g_chapters.size() - 1; i >= 0; --i)
                        if (g_chapters[i].startSec < pos - 1.0) {
                            DoSeekTo(g_chapters[i].startSec);
                            g_osd.Show(g_chapters[i].title);
                            break;
                        }
                }
            } else {
                const double target = g_player.position() + (fwd ? 5.0 : -5.0);
                DoSeekTo(target);
                g_osd.Show((fwd ? L"+5초   " : L"−5초   ") + ui::FormatTime(std::max(0.0, target)));
            }
        }
        else if (wParam == VK_OEM_PERIOD) {
            // Shift + . (>) : 배속 증가 / . : 다음 프레임 (일시정지 중)
            if (shift) ApplySpeed(NextSpeedStep(true));
            else if (g_player.state() == PlayerState::Paused) { g_player.stepForward(); g_dispPos = g_player.position(); PushBarState(); }
        }
        else if (wParam == VK_OEM_COMMA) {
            // Shift + , (<) : 배속 감소 / , : 이전 프레임 (일시정지 중)
            if (shift) ApplySpeed(NextSpeedStep(false));
            else if (g_player.state() == PlayerState::Paused) { g_player.stepBackward(); g_dispPos = g_player.position(); PushBarState(); }
        }
        else if (wParam == VK_OEM_4) {
            ApplySpeed(NextSpeedStep(false));  // '[' : 한 단계 느리게
        }
        else if (wParam == VK_OEM_6) {
            ApplySpeed(NextSpeedStep(true));   // ']' : 한 단계 빠르게
        }
        else if ((wParam == VK_BACK || wParam == 'Z') && HasMedia()) {
            // Backspace(mpv) · Z(팟플레이어): 보통 속도(1.0x)로 한 번에 복귀
            ApplySpeed(1.0);
        }
        else if ((wParam == 'X' || wParam == 'C') && HasMedia()) {
            // X / C (팟플레이어): 0.1배씩 느리게 / 빠르게
            ApplySpeed(g_speed + (wParam == 'C' ? SPEED_FINE_STEP : -SPEED_FINE_STEP));
        }
        else if (wParam == 'H') {
            // H: 자막 0.1초 늦춤 (Shift+H: 싱크 초기화)
            if (shift) g_subOffset = 0.0;
            else       g_subOffset += 0.1;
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
            SetVolume(g_volume + 5, true);
        }
        else if (wParam == VK_DOWN) {
            SetVolume(g_volume - 5, true);
        }
        return 0;
    }

    case WM_ERASEBKGND: {
        // WS_CLIPCHILDREN으로 자식 창 영역은 제외됨 — 나머지 여백만 칠함
        RECT rcErase; GetClientRect(hWnd, &rcErase);
        HBRUSH br = CreateSolidBrush(RGB(14, 14, 16));
        FillRect((HDC)wParam, &rcErase, br);
        DeleteObject(br);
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
        if (g_hFontSub) { DeleteObject(g_hFontSub); g_hFontSub = nullptr; }
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hWnd, message, wParam, lParam);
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
    wcex.lpszMenuName  = nullptr; // 메뉴바 없음 — ⋯ 버튼·우클릭 팝업 메뉴 사용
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
    EnableDarkMenus();

    g_hInst = hInstance;
    LoadStringW(hInstance, IDS_APP_TITLE,    g_szTitle, MAX_LOADSTRING);
    LoadStringW(hInstance, IDC_PLAINPLAYER,  g_szClass, MAX_LOADSTRING);
    MyRegisterClass(hInstance);

    HWND hWnd = CreateWindowExW(WS_EX_ACCEPTFILES,
        g_szClass, L"PlainPlayer",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, 0, 1280, 760,
        nullptr, nullptr, hInstance, nullptr);
    if (!hWnd) return 1;

    // 모니터 배율에 맞춰 초기 크기 조정: 영상 영역 1120×630 DIP (작업 영역의 90% 이내)
    {
        const UINT dpi = GetDpiForWindow(hWnd);
        RECT r{ 0, 0, ui::Px(1120, dpi), ui::Px(630, dpi) };
        AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, WS_EX_ACCEPTFILES, dpi);
        MONITORINFO mi{ sizeof(mi) };
        GetMonitorInfoW(MonitorFromWindow(hWnd, MONITOR_DEFAULTTONEAREST), &mi);
        const RECT& wa = mi.rcWork;
        const int w = std::min<int>(r.right - r.left, (wa.right - wa.left) * 9 / 10);
        const int h = std::min<int>(r.bottom - r.top, (wa.bottom - wa.top) * 9 / 10);
        SetWindowPos(hWnd, nullptr, wa.left + ((wa.right - wa.left) - w) / 2,
            wa.top + ((wa.bottom - wa.top) - h) / 2, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    }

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
        if (!TranslateAccelerator(hWnd, hAccel, &msg)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
    }

    timeEndPeriod(1);
    CoUninitialize();
    return (int)msg.wParam;
}
