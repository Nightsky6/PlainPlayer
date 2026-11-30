#pragma once
// InfoDialogs — 메인 화면과 같은 디자인의 정보 / 단축키 팝업
//
// Windows 기본 메시지 상자 대신, 어두운 제목 표시줄 + Direct2D로 그린 내용의 모달 창.
// 열려 있는 동안 플레이어 창은 입력을 받지 않지만 재생은 계속된다. Esc·Enter로 닫힌다.
#include <windows.h>
#include <string>

namespace ui {

// 정보: 로고, 버전, 지원 기능, 사용 중인 FFmpeg 버전
void ShowAboutDialog(HWND owner, const std::wstring& ffmpegVersion);

// 단축키: 분류별 2단 목록, 키는 키보드 키 모양으로 표시
void ShowShortcutsDialog(HWND owner);

} // namespace ui
