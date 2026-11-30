#pragma once
#include <string>
#include <vector>
#include <atomic>
#include <functional>

// 자막 한 항목
struct SubtitleEntry {
	double startSec = 0.0;  // 시작 시각 (초)
	double endSec   = 0.0;  // 종료 시각 (초)
	std::wstring text;       // 표시 텍스트 (개행 포함 가능)
};

// 자막 파일 확장자인지 (.srt / .smi / .sami / .ass / .ssa)
bool IsSubtitleFile(const std::wstring& path);

// 외부 자막 파일을 읽음. 확장자로 형식을 고르고, 인코딩은 자동 판별
// (BOM: UTF-8 / UTF-16 LE·BE → BOM 없으면 UTF-8 → CP949 → 시스템 기본 코드 페이지)
// 실패하거나 파일이 없으면 빈 벡터
std::vector<SubtitleEntry> LoadSubtitleFile(const std::wstring& path);

// 동영상과 같은 이름의 자막 파일을 찾음. 한국어 표시가 붙은 파일을 우선
// (movie.ko.srt, movie.kor.smi, … → movie.srt, movie.smi, movie.ass). 없으면 빈 문자열
std::wstring FindSubtitleForVideo(const std::wstring& videoPath);

// 동영상에 내장된 track번째 자막 스트림을 읽음.
// 재생 중인 디코더와 독립된 파일 핸들을 따로 열므로 백그라운드 스레드에서 호출해도 안전.
// cancel이 true가 되면 중단. progress가 있으면 읽는 도중 지금까지의 결과를 주기적으로 전달
// (영상 앞부분 자막을 전체 스캔이 끝나기 전에 먼저 보여주기 위함).
// 텍스트 자막만 지원 (PGS·VobSub 같은 그림 자막은 빈 결과).
std::vector<SubtitleEntry> ParseEmbeddedFile(const std::wstring& videoPath, int track,
	const std::atomic<bool>& cancel,
	const std::function<void(const std::vector<SubtitleEntry>&)>& progress = nullptr);

// 현재 위치(posSec)에 보여야 할 자막. 동시에 보이는 자막이 여럿이면 줄바꿈으로 합침
std::wstring GetSubtitleAt(const std::vector<SubtitleEntry>& subs, double posSec);
