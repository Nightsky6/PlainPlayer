#pragma once
#include <string>
#include <vector>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
}

// SRT 자막 한 항목
struct SubtitleEntry {
	double startSec = 0.0;  // 시작 시각 (초)
	double endSec   = 0.0;  // 종료 시각 (초)
	std::wstring text;       // 표시 텍스트 (개행 포함 가능)
};

// SRT 파일을 파싱해 SubtitleEntry 벡터를 반환
// 실패하거나 파일이 없으면 빈 벡터 반환
std::vector<SubtitleEntry> ParseSRT(const std::wstring& path);

// 컨테이너 내장 자막 스트림을 디코딩해 SubtitleEntry 벡터를 반환
// fmtCtx: 이미 열린 AVFormatContext, streamIdx: 자막 스트림 인덱스
std::vector<SubtitleEntry> ParseEmbedded(AVFormatContext* fmtCtx, int streamIdx);

// 현재 재생 위치(posSec)에 해당하는 자막 텍스트 반환
// 없으면 빈 문자열 반환 (이진 탐색)
const wchar_t* GetSubtitleAt(const std::vector<SubtitleEntry>& subs, double posSec);
