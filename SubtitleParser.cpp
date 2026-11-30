#include "framework.h"
#include "SubtitleParser.h"
#include <fstream>
#include <sstream>
#include <algorithm>
#include <cwctype>

extern "C" {
#pragma comment(lib, "avformat.lib")
#pragma comment(lib, "avcodec.lib")
#pragma comment(lib, "avutil.lib")
}

// "HH:MM:SS,mmm" 또는 "HH:MM:SS.mmm" → 초 단위 double
static double ParseTimecode(const std::wstring& s) {
	// 구분자 정규화: '.' → ','
	std::wstring t = s;
	for (auto& c : t) if (c == L'.') c = L',';

	int h = 0, m = 0, sec = 0, ms = 0;
	swscanf_s(t.c_str(), L"%d:%d:%d,%d", &h, &m, &sec, &ms);
	return h * 3600.0 + m * 60.0 + sec + ms / 1000.0;
}

// 문자열 앞뒤 공백·BOM 제거
static std::wstring Trim(std::wstring s) {
	// UTF-8 BOM이 wstring으로 변환되면 U+FEFF
	if (!s.empty() && s[0] == L'\xFEFF') s.erase(0, 1);
	size_t b = s.find_first_not_of(L" \t\r\n");
	if (b == std::wstring::npos) return {};
	size_t e = s.find_last_not_of(L" \t\r\n");
	return s.substr(b, e - b + 1);
}

// ASS/SSA 태그 및 HTML 태그 제거: <b>, <i>, {\\an8} 등
static std::wstring StripTags(const std::wstring& in) {
	std::wstring out;
	out.reserve(in.size());
	bool inAngle = false, inBrace = false;
	for (wchar_t c : in) {
		if      (c == L'<') { inAngle = true;  continue; }
		else if (c == L'>') { inAngle = false; continue; }
		else if (c == L'{') { inBrace = true;  continue; }
		else if (c == L'}') { inBrace = false; continue; }
		if (!inAngle && !inBrace) out += c;
	}
	return out;
}

std::vector<SubtitleEntry> ParseSRT(const std::wstring& path) {
	std::vector<SubtitleEntry> result;

	// wstring 경로로 파일 열기
	std::ifstream file;
	file.open(path.c_str(), std::ios::in | std::ios::binary);
	if (!file.is_open()) return result;

	// 전체 바이트 읽기
	std::string raw((std::istreambuf_iterator<char>(file)),
					 std::istreambuf_iterator<char>());
	file.close();

	// UTF-8 → wstring 변환
	int wlen = MultiByteToWideChar(CP_UTF8, 0, raw.c_str(), (int)raw.size(), nullptr, 0);
	if (wlen <= 0) {
		// UTF-8 실패 시 ANSI(CP_ACP) 재시도
		wlen = MultiByteToWideChar(CP_ACP, 0, raw.c_str(), (int)raw.size(), nullptr, 0);
		if (wlen <= 0) return result;
		std::wstring ws(wlen, L'\0');
		MultiByteToWideChar(CP_ACP, 0, raw.c_str(), (int)raw.size(), ws.data(), wlen);
		raw.clear();
		// wstring을 다시 스트림으로
		std::wistringstream wss(ws);
		std::wstring line;
		enum State { SEEK_INDEX, SEEK_TIME, SEEK_TEXT } state = SEEK_INDEX;
		SubtitleEntry cur;
		while (std::getline(wss, line)) {
			line = Trim(line);
			if (state == SEEK_INDEX) {
				if (!line.empty() && std::iswdigit(line[0])) state = SEEK_TIME;
			} else if (state == SEEK_TIME) {
				size_t arrow = line.find(L"-->");
				if (arrow != std::wstring::npos) {
					cur.startSec = ParseTimecode(Trim(line.substr(0, arrow)));
					cur.endSec   = ParseTimecode(Trim(line.substr(arrow + 3)));
					cur.text.clear();
					state = SEEK_TEXT;
				}
			} else {
				if (line.empty()) {
					if (!cur.text.empty()) { result.push_back(cur); cur = {}; }
					state = SEEK_INDEX;
				} else {
					if (!cur.text.empty()) cur.text += L'\n';
					cur.text += StripTags(line);
				}
			}
		}
		if (!cur.text.empty()) result.push_back(cur);
		return result;
	}

	std::wstring ws(wlen, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, raw.c_str(), (int)raw.size(), ws.data(), wlen);

	std::wistringstream wss(ws);
	std::wstring line;

	enum State { SEEK_INDEX, SEEK_TIME, SEEK_TEXT } state = SEEK_INDEX;
	SubtitleEntry cur;

	while (std::getline(wss, line)) {
		line = Trim(line);
		if (state == SEEK_INDEX) {
			// 순번 숫자 행
			if (!line.empty() && std::iswdigit(line[0])) state = SEEK_TIME;
		} else if (state == SEEK_TIME) {
			size_t arrow = line.find(L"-->");
			if (arrow != std::wstring::npos) {
				cur.startSec = ParseTimecode(Trim(line.substr(0, arrow)));
				cur.endSec   = ParseTimecode(Trim(line.substr(arrow + 3)));
				cur.text.clear();
				state = SEEK_TEXT;
			}
		} else { // SEEK_TEXT
			if (line.empty()) {
				if (!cur.text.empty()) { result.push_back(cur); cur = {}; }
				state = SEEK_INDEX;
			} else {
				if (!cur.text.empty()) cur.text += L'\n';
				cur.text += StripTags(line);
			}
		}
	}
	if (!cur.text.empty()) result.push_back(cur);

	// startSec 오름차순 정렬 (대부분 이미 정렬되어 있지만 보장)
	std::sort(result.begin(), result.end(),
		[](const SubtitleEntry& a, const SubtitleEntry& b) {
			return a.startSec < b.startSec;
		});

	return result;
}

const wchar_t* GetSubtitleAt(const std::vector<SubtitleEntry>& subs, double posSec) {
	if (subs.empty()) return L"";

	// startSec 기준 이진 탐색: posSec 이하인 마지막 항목
	int lo = 0, hi = (int)subs.size() - 1, found = -1;
	while (lo <= hi) {
		int mid = (lo + hi) / 2;
		if (subs[mid].startSec <= posSec) { found = mid; lo = mid + 1; }
		else hi = mid - 1;
	}
	if (found < 0) return L"";
	const auto& e = subs[found];
	if (posSec >= e.startSec && posSec < e.endSec) return e.text.c_str();
	return L"";
}

// ── UTF-8 문자열 → wstring 변환 헬퍼 ──────────────────────────────────────
static std::wstring Utf8ToWide(const char* str, int len = -1) {
	if (!str || (len == 0)) return {};
	int wlen = MultiByteToWideChar(CP_UTF8, 0, str, len, nullptr, 0);
	if (wlen <= 0) return {};
	std::wstring ws(wlen, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, str, len, ws.data(), wlen);
	// 널 터미네이터 제거
	while (!ws.empty() && ws.back() == L'\0') ws.pop_back();
	return ws;
}

// ── ASS/SSA Dialogue 행에서 텍스트 필드만 추출 ─────────────────────────────
// Dialogue: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
// 필드는 쉼표 구분, Text는 9번째 쉼표 이후 전체
static std::wstring ExtractAssText(const std::wstring& line) {
	int commas = 0;
	size_t i = 0;
	for (; i < line.size(); ++i) {
		if (line[i] == L',') {
			++commas;
			if (commas == 9) { ++i; break; }
		}
	}
	if (commas < 9) return {};
	return StripTags(line.substr(i));
}

// ── ASS 헤더의 [Events] 섹션 파싱으로 전체 자막 추출 ─────────────────────
static std::vector<SubtitleEntry> ParseAssHeader(const char* header) {
	std::vector<SubtitleEntry> result;
	if (!header) return result;

	std::wstring ws = Utf8ToWide(header);
	std::wistringstream ss(ws);
	std::wstring line;
	bool inEvents = false;

	while (std::getline(ss, line)) {
		// 앞뒤 공백/CR 제거
		while (!line.empty() && (line.back() == L'\r' || line.back() == L' ')) line.pop_back();

		if (line == L"[Events]") { inEvents = true; continue; }
		if (!line.empty() && line[0] == L'[') { inEvents = false; continue; }
		if (!inEvents) continue;
		if (line.rfind(L"Dialogue:", 0) != 0) continue;

		// "Dialogue: " 이후 내용 파싱
		std::wstring data = line.substr(9); // "Dialogue:" 길이
		if (!data.empty() && data[0] == L' ') data.erase(0, 1);

		// 쉼표로 분리된 필드 중 Start(1), End(2), Text(9번째 이후)
		// Start/End: H:MM:SS.cc 형식
		auto getField = [&](int idx) -> std::wstring {
			int c = 0; size_t s = 0;
			for (size_t k = 0; k < data.size(); ++k) {
				if (data[k] == L',') {
					if (c == idx) return data.substr(s, k - s);
					++c; s = k + 1;
				}
			}
			if (c == idx) return data.substr(s);
			return {};
		};

		auto parseAssTime = [](const std::wstring& t) -> double {
			int h = 0, m = 0, s = 0, cs = 0;
			swscanf_s(t.c_str(), L"%d:%d:%d.%d", &h, &m, &s, &cs);
			return h * 3600.0 + m * 60.0 + s + cs / 100.0;
		};

		std::wstring startStr = getField(1);
		std::wstring endStr   = getField(2);
		std::wstring text     = ExtractAssText(data);
		// \N → 줄바꿈, \n → 줄바꿈
		for (size_t k = 0; k + 1 < text.size(); ++k) {
			if (text[k] == L'\\' && (text[k+1] == L'N' || text[k+1] == L'n')) {
				text.replace(k, 2, L"\n"); 
			}
		}
		text = StripTags(text);
		if (text.empty()) continue;

		SubtitleEntry e;
		e.startSec = parseAssTime(startStr);
		e.endSec   = parseAssTime(endStr);
		e.text     = std::move(text);
		result.push_back(std::move(e));
	}
	return result;
}

// ── 내장 자막 스트림 전체 디코딩 ─────────────────────────────────────────
std::vector<SubtitleEntry> ParseEmbedded(AVFormatContext* fmtCtx, int streamIdx) {
	std::vector<SubtitleEntry> result;
	if (!fmtCtx || streamIdx < 0 || streamIdx >= (int)fmtCtx->nb_streams)
		return result;

	AVStream* st = fmtCtx->streams[streamIdx];
	const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
	if (!codec) return result;

	AVCodecContext* ctx = avcodec_alloc_context3(codec);
	if (!ctx) return result;
	avcodec_parameters_to_context(ctx, st->codecpar);
	if (avcodec_open2(ctx, codec, nullptr) < 0) {
		avcodec_free_context(&ctx);
		return result;
	}

	AVRational tb = st->time_base;

	// ASS/SSA: 코덱 extradata에 [Script Info] + [Events] 헤더 포함
	// Dialogue 행들은 패킷 데이터로 들어옴 — 헤더와 합쳐서 파싱
	bool isAss = (ctx->codec_id == AV_CODEC_ID_ASS ||
				  ctx->codec_id == AV_CODEC_ID_SSA);

	// ASS 헤더 파싱 (extradata에 [Events] 섹션까지 있는 경우 처리)
	std::wstring assHeader;
	if (isAss && ctx->extradata && ctx->extradata_size > 0) {
		// 헤더만으로 전체 자막이 파싱되는 경우는 없으므로
		// 헤더를 문자열로 보관 후 패킷과 결합
		assHeader = Utf8ToWide(reinterpret_cast<const char*>(ctx->extradata),
							   ctx->extradata_size);
	}

	// 현재 읽기 위치를 저장 후 스트림 시작으로 이동
	int64_t origPos = avio_tell(fmtCtx->pb);
	avformat_seek_file(fmtCtx, streamIdx, INT64_MIN, 0, INT64_MAX, 0);

	AVPacket* pkt = av_packet_alloc();
	AVSubtitle sub{};

	while (av_read_frame(fmtCtx, pkt) >= 0) {
		if (pkt->stream_index != streamIdx) { av_packet_unref(pkt); continue; }

		int gotSub = 0;
		if (avcodec_decode_subtitle2(ctx, &sub, &gotSub, pkt) >= 0 && gotSub) {
			double pts = (pkt->pts != AV_NOPTS_VALUE)
				? pkt->pts * av_q2d(tb) : 0.0;
			double dur = (pkt->duration > 0)
				? pkt->duration * av_q2d(tb)
				: (sub.end_display_time > 0
					? sub.end_display_time / 1000.0 : 3.0);

			for (unsigned r = 0; r < sub.num_rects; ++r) {
				AVSubtitleRect* rect = sub.rects[r];
				std::wstring text;

				if (rect->type == SUBTITLE_ASS && rect->ass) {
					// ASS Dialogue 행: "Dialogue: ..." 형식으로 들어옴
					std::wstring assLine = Utf8ToWide(rect->ass);
					// "Dialogue:" 접두사가 없으면 붙여서 ExtractAssText 재사용
					if (assLine.rfind(L"Dialogue:", 0) != 0)
						assLine = L"Dialogue: " + assLine;
					text = ExtractAssText(assLine.substr(9));
					// \N, \n → 줄바꿈
					for (size_t k = 0; k + 1 < text.size(); ++k) {
						if (text[k] == L'\\' && (text[k+1]==L'N' || text[k+1]==L'n')) {
							text.replace(k, 2, L"\n");
						}
					}
					text = StripTags(text);
				} else if (rect->type == SUBTITLE_TEXT && rect->text) {
					text = StripTags(Utf8ToWide(rect->text));
				}

				if (text.empty()) continue;
				SubtitleEntry e;
				e.startSec = pts + sub.start_display_time / 1000.0;
				e.endSec   = pts + dur;
				e.text     = std::move(text);
				result.push_back(std::move(e));
			}
			avsubtitle_free(&sub);
		}
		av_packet_unref(pkt);
	}

	av_packet_free(&pkt);
	avcodec_free_context(&ctx);

	// 읽기 위치 복원
	avformat_seek_file(fmtCtx, -1, INT64_MIN, origPos, INT64_MAX, AVSEEK_FLAG_BYTE);

	// 시작 시각 기준 정렬
	std::sort(result.begin(), result.end(),
		[](const SubtitleEntry& a, const SubtitleEntry& b) {
			return a.startSec < b.startSec;
		});

	return result;
}
