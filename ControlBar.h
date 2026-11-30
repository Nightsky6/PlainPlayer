#pragma once
// ControlBar — 영상 위에 겹치는 반투명 오버레이 컨트롤바
//
// 레이어드 자식 창 하나에 시크바·버튼·볼륨을 모두 직접 그리고(Direct2D), 클릭/호버도
// 직접 판정한다. 자식 컨트롤이 없으므로 깜빡임이 없고, 아래쪽이 짙어지는 그라데이션으로
// 영상 위에서도 아이콘이 잘 보인다. 상태는 SetState()로 받고, 사용자 조작은 콜백으로 알린다.
#include "UiGfx.h"
#include <functional>
#include <vector>

namespace ui {

// 컨트롤바에 표시할 상태 (앱이 채워서 SetState로 전달)
struct BarState {
	bool   hasMedia = false;
	bool   playing  = false;
	double pos = 0.0, dur = 0.0;     // 초
	int    volume = 80;              // 0~100
	bool   muted = false;
	double speed = 1.0;
	double abA = -1.0, abB = -1.0;   // A-B 구간 (-1 = 미설정)
	bool   subsAvailable = false;
	bool   subsOn = true;
	bool   fullscreen = false;
	std::wstring title;
	std::vector<std::pair<double, std::wstring>> chapters; // (시작 초, 제목)
};

enum class BarCmd { PlayPause, Stop, Mute, Speed, AB, Subtitles, Fullscreen, More };

class ControlBar {
public:
	// ── 사용자 조작 콜백 ──
	std::function<void(BarCmd)>  onCommand;
	std::function<void(int)>     onVolume;     // 0~100, 드래그 중 연속 호출
	std::function<void(double)>  onSeekBegin;  // 초
	std::function<void(double)>  onSeekMove;   // 초 (드래그 중)
	std::function<void(double)>  onSeekEnd;    // 초
	std::function<void()>        onActivity;   // 바 위에서 마우스가 움직임 (자동 숨김 타이머 리셋용)
	// 컨트롤이 없는 빈 영역의 클릭·더블클릭·우클릭 (좌표는 바 기준 px)
	std::function<void(UINT msg, WPARAM, LPARAM)> onPassThrough;

	bool Create(HWND parent, HINSTANCE inst);
	void Layout(int parentW, int parentH);   // 부모 클라이언트 하단에 배치
	void SetState(const BarState& s);        // 바뀐 경우에만 다시 그림
	void Show(bool show);                    // 페이드 인/아웃
	bool Visible() const { return m_targetAlpha > 0; }
	bool IsDragging() const { return m_drag != Elem::None; }
	bool IsMouseOver() const { return m_mouseInside; }
	int  HeightPx() const;
	HWND Hwnd() const { return m_hwnd; }
	void Redraw();

private:
	enum class Elem { None, Seek, Play, Stop, Mute, Volume, Speed, AB, Subs, Fullscreen, More };
	struct Hit { Elem e; D2D1_RECT_F r; };

	static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
	LRESULT Handle(UINT, WPARAM, LPARAM);
	void   ComputeLayout();                  // DIP 단위 영역 계산
	Elem   HitTest(float x, float y) const;  // DIP 좌표
	double SeekSecAt(float x) const;
	int    VolumeAt(float x) const;
	void   Render();
	void   UpdateTooltips();
	std::wstring TooltipText(Elem e) const;
	float  Dip(int px) const { return px * 96.0f / m_dpi; }

	HWND   m_hwnd = nullptr, m_tip = nullptr;
	bool   m_tipsAdded = false;
	UINT   m_dpi = 96;
	LayeredSurface m_surf;
	BarState m_st;

	// 레이아웃 (DIP)
	float m_W = 0, m_H = 0;
	D2D1_RECT_F m_track{}, m_timeL{}, m_timeR{}, m_title{}, m_vol{};
	std::vector<Hit> m_hits;

	// 상호작용
	Elem   m_hover = Elem::None, m_press = Elem::None, m_drag = Elem::None;
	float  m_hoverX = 0;       // 시크바 호버 위치 (DIP)
	double m_dragSec = 0;      // 시크 드래그 중 표시 위치
	bool   m_mouseInside = false;

	// 페이드
	int  m_alpha = 255, m_targetAlpha = 255;
};

} // namespace ui
