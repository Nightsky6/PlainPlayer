#pragma once
// InfoDialogs — 메인 화면과 같은 디자인의 정보 / 단축키 / 라이선스 팝업
//
// Windows 기본 메시지 상자 대신, 어두운 제목 표시줄 + Direct2D로 그린 내용의 모달 창.
// 열려 있는 동안 플레이어 창은 입력을 받지 않지만 재생은 계속된다. Esc·Enter로 닫힌다.
#include <windows.h>
#include <string>

namespace ui {

// 실제로 연결된 FFmpeg 빌드 정보 (av_version_info, avutil_license, avcodec_configuration)
struct FfmpegInfo {
	std::wstring version, license, configuration;
};

// 정보: 로고, 버전, 지원 기능, 사용 중인 FFmpeg 버전. "라이선스" 버튼으로 라이선스 창을 엶
void ShowAboutDialog(HWND owner, const FfmpegInfo& ff);

// 라이선스: PlainPlayer(GPL v3 이상), FFmpeg 빌드의 라이선스·외부 라이브러리, 참고 자료, GPL 전문 (스크롤)
void ShowLicenseDialog(HWND owner, const FfmpegInfo& ff);

// 단축키: 분류별 2단 목록, 키는 키보드 키 모양으로 표시
void ShowShortcutsDialog(HWND owner);

} // namespace ui
