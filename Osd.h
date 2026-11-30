#pragma once
// Osd — 화면 위쪽 가운데에 잠깐 떴다 사라지는 알림 (볼륨, 탐색, 배속, 자막 싱크 등)
// 마우스 입력은 통과시키는 레이어드 자식 창.
#include "UiGfx.h"

namespace ui {

class Osd {
public:
	bool Create(HWND parent, HINSTANCE inst);
	void Layout(int parentW, int parentH);
	// progress: 0~1이면 문구 아래에 막대 표시 (볼륨 등), 음수면 문구만
	void Show(const std::wstring& text, double progress = -1.0);
	HWND Hwnd() const { return m_hwnd; }

private:
	static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
	void Render();
	HWND m_hwnd = nullptr;
	LayeredSurface m_surf;
	std::wstring m_text;
	double m_progress = -1.0;
	int  m_parentW = 0, m_parentH = 0;
	int  m_alpha = 0;
	bool m_fading = false;
};

} // namespace ui
