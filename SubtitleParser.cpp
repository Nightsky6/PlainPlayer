#include "framework.h"
#include "SubtitleParser.h"
#include <fstream>
#include <algorithm>
#include <cwctype>
#include <chrono>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
}
#pragma comment(lib, "avformat.lib")
#pragma comment(lib, "avcodec.lib")
#pragma comment(lib, "avutil.lib")

// ─────────────────────────── 공통 도우미 ───────────────────────────

static std::wstring ToWide(UINT cp, const char* s, int n, bool strict) {
	if (n <= 0) return {};
	const DWORD flags = strict ? MB_ERR_INVALID_CHARS : 0;
	int w = MultiByteToWideChar(cp, flags, s, n, nullptr, 0);
	if (w <= 0) return {};
	std::wstring out(w, L'\0');
	MultiByteToWideChar(cp, flags, s, n, out.data(), w);
	return out;
}

// 바이트 → 문자열 (인코딩 자동 판별)
static std::wstring DecodeText(const std::string& raw) {
	const auto* b = reinterpret_cast<const unsigned char*>(raw.data());
	const size_t n = raw.size();
	if (n >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF)
		return ToWide(CP_UTF8, raw.data() + 3, (int)n - 3, false);
	if (n >= 2 && b[0] == 0xFF && b[1] == 0xFE)              // UTF-16 LE
		return std::wstring(reinterpret_cast<const wchar_t*>(raw.data() + 2), (n - 2) / 2);
	if (n >= 2 && b[0] == 0xFE && b[1] == 0xFF) {            // UTF-16 BE
		std::wstring w((n - 2) / 2, L'\0');
		for (size_t i = 0; i < w.size(); i++) w[i] = (wchar_t)((b[2 + i * 2] << 8) | b[3 + i * 2]);
		return w;
	}
	// BOM 없음: 올바른 UTF-8이면 UTF-8, 아니면 한국어 자막에 흔한 CP949, 마지막으로 시스템 기본
	std::wstring w = ToWide(CP_UTF8, raw.data(), (int)n, true);
	if (!w.empty()) return w;
	w = ToWide(949, raw.data(), (int)n, true);
	if (!w.empty()) return w;
	return ToWide(CP_ACP, raw.data(), (int)n, false);
}

static bool ReadFileBytes(const std::wstring& path, std::string& out) {
	std::ifstream f(path.c_str(), std::ios::in | std::ios::binary);
	if (!f.is_open()) return false;
	out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
	return true;
}

static std::vector<std::wstring> SplitLines(const std::wstring& text) {
	std::vector<std::wstring> lines;
	size_t s = 0;
	for (size_t i = 0; i <= text.size(); i++) {
		if (i == text.size() || text[i] == L'\n') {
			std::wstring l = text.substr(s, i - s);
			if (!l.empty() && l.back() == L'\r') l.pop_back();
			lines.push_back(std::move(l));
			s = i + 1;
		}
	}
	return lines;
}

static std::wstring Trim(const std::wstring& s) {
	size_t b = 0, e = s.size();
	while (b < e && (std::iswspace(s[b]) || s[b] == 0xFEFF)) b++;
	while (e > b && std::iswspace(s[e - 1])) e--;
	return s.substr(b, e - b);
}

static std::wstring Lower(std::wstring s) {
	for (auto& c : s) if (c < 128) c = (wchar_t)std::towlower(c);
	return s;
}

// HTML 태그(<i> 등)와 ASS 효과 블록({\an8} 등) 제거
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

// 줄마다 앞뒤 공백 정리하고 빈 줄 제거
static std::wstring TidyLines(const std::wstring& text) {
	std::wstring out;
	for (const auto& l : SplitLines(text)) {
		std::wstring t = Trim(l);
		if (t.empty()) continue;
		if (!out.empty()) out += L'\n';
		out += t;
	}
	return out;
}

// "H:MM:SS,mmm", "MM:SS.mmm", "H:MM:SS.cc" 등 → 초
static double ParseClock(const std::wstring& s) {
	double parts[3] = {}; int np = 0;
	double frac = 0; bool inFrac = false; double fracScale = 0.1;
	double cur = 0;
	for (wchar_t c : s) {
		if (c >= L'0' && c <= L'9') {
			if (inFrac) { frac += (c - L'0') * fracScale; fracScale /= 10; }
			else cur = cur * 10 + (c - L'0');
		} else if (c == L':' && !inFrac) {
			if (np < 3) parts[np++] = cur;
			cur = 0;
		} else if (c == L',' || c == L'.') {
			inFrac = true;
		}
	}
	if (np < 3) parts[np++] = cur;
	double sec = 0;
	for (int i = 0; i < np; i++) sec = sec * 60 + parts[i];
	return sec + frac;
}

static void SortByStart(std::vector<SubtitleEntry>& v) {
	std::stable_sort(v.begin(), v.end(),
		[](const SubtitleEntry& a, const SubtitleEntry& b) { return a.startSec < b.startSec; });
}

// ─────────────────────────── SRT ───────────────────────────

static std::vector<SubtitleEntry> ParseSrtText(const std::wstring& text) {
	std::vector<SubtitleEntry> result;
	SubtitleEntry cur;
	bool inCue = false;
	auto flush = [&]() {
		cur.text = TidyLines(cur.text);
		if (inCue && !cur.text.empty()) result.push_back(cur);
		cur = {}; inCue = false;
	};
	for (const auto& raw : SplitLines(text)) {
		const std::wstring line = Trim(raw);
		const size_t arrow = line.find(L"-->");
		if (arrow != std::wstring::npos) {
			// 새 자막 시작 (순번 줄이 없거나 빈 줄이 빠진 파일도 처리)
			flush();
			cur.startSec = ParseClock(line.substr(0, arrow));
			cur.endSec   = ParseClock(line.substr(arrow + 3));
			inCue = true;
		} else if (inCue) {
			if (line.empty()) flush();
			else { if (!cur.text.empty()) cur.text += L'\n'; cur.text += StripTags(line); }
		}
	}
	flush();
	SortByStart(result);
	return result;
}

// ─────────────────────────── SMI (SAMI) ───────────────────────────

static std::wstring DecodeEntities(const std::wstring& s) {
	std::wstring out;
	for (size_t i = 0; i < s.size(); i++) {
		if (s[i] != L'&') { out += s[i]; continue; }
		const size_t semi = s.find(L';', i);
		if (semi == std::wstring::npos || semi - i > 10) { out += s[i]; continue; }
		const std::wstring ent = Lower(s.substr(i + 1, semi - i - 1));
		wchar_t ch = 0;
		if      (ent == L"nbsp") ch = L' ';
		else if (ent == L"amp")  ch = L'&';
		else if (ent == L"lt")   ch = L'<';
		else if (ent == L"gt")   ch = L'>';
		else if (ent == L"quot") ch = L'"';
		else if (ent == L"apos") ch = L'\'';
		else if (!ent.empty() && ent[0] == L'#')
			ch = (wchar_t)((ent.size() > 1 && ent[1] == L'x') ? wcstol(ent.c_str() + 2, nullptr, 16)
			                                                    : wcstol(ent.c_str() + 1, nullptr, 10));
		if (ch) { out += ch; i = semi; }
		else out += s[i];
	}
	return out;
}

// 태그 안의 속성값 (class=KRCC, Start="1000" 등)
static std::wstring AttrValue(const std::wstring& tagLower, const std::wstring& tagOrig, const wchar_t* name) {
	size_t p = tagLower.find(name);
	if (p == std::wstring::npos) return {};
	p = tagLower.find(L'=', p);
	if (p == std::wstring::npos) return {};
	p++;
	while (p < tagOrig.size() && (tagOrig[p] == L' ' || tagOrig[p] == L'"' || tagOrig[p] == L'\'')) p++;
	size_t e = p;
	while (e < tagOrig.size() && tagOrig[e] != L' ' && tagOrig[e] != L'"' && tagOrig[e] != L'\'' && tagOrig[e] != L'>') e++;
	return tagOrig.substr(p, e - p);
}

static std::vector<SubtitleEntry> ParseSmiText(const std::wstring& text) {
	const std::wstring low = Lower(text);
	struct Sync { double t; std::vector<std::pair<std::wstring, std::wstring>> parts; }; // (class, text)
	std::vector<Sync> syncs;

	size_t pos = low.find(L"<sync");
	while (pos != std::wstring::npos) {
		const size_t tagEnd = low.find(L'>', pos);
		if (tagEnd == std::wstring::npos) break;
		const std::wstring start = AttrValue(low.substr(pos, tagEnd - pos), text.substr(pos, tagEnd - pos), L"start");
		size_t next = low.find(L"<sync", tagEnd);
		const size_t bodyEnd = low.find(L"</body", tagEnd);
		if (bodyEnd != std::wstring::npos && (next == std::wstring::npos || bodyEnd < next)) next = bodyEnd;
		const size_t blockEnd = (next == std::wstring::npos) ? text.size() : next;

		Sync s; s.t = _wtof(start.c_str()) / 1000.0;
		// 블록을 <p ...> 단위로 나눠 언어 클래스별 텍스트 수집
		const std::wstring blockLow = low.substr(tagEnd + 1, blockEnd - tagEnd - 1);
		const std::wstring block    = text.substr(tagEnd + 1, blockEnd - tagEnd - 1);
		size_t p = blockLow.find(L"<p");
		if (p == std::wstring::npos) {
			s.parts.push_back({ L"", block });
		} else {
			while (p != std::wstring::npos) {
				const size_t pe = blockLow.find(L'>', p);
				if (pe == std::wstring::npos) break;
				const std::wstring cls = Lower(AttrValue(blockLow.substr(p, pe - p), block.substr(p, pe - p), L"class"));
				const size_t np2 = blockLow.find(L"<p", pe);
				s.parts.push_back({ cls, block.substr(pe + 1, (np2 == std::wstring::npos ? block.size() : np2) - pe - 1) });
				p = np2;
			}
		}
		syncs.push_back(std::move(s));
		pos = (next == bodyEnd) ? std::wstring::npos : next;
	}

	// 언어 클래스 선택: 한국어(kr/ko) 우선, 없으면 처음 나온 클래스
	std::wstring chosen; bool found = false;
	for (const auto& s : syncs) for (const auto& [cls, t] : s.parts) {
		if (!found) { chosen = cls; found = true; }
		if (cls.find(L"kr") != std::wstring::npos || cls.find(L"ko") != std::wstring::npos) { chosen = cls; goto picked; }
	}
picked:
	std::vector<SubtitleEntry> result;
	for (size_t i = 0; i < syncs.size(); i++) {
		std::wstring raw;
		for (const auto& [cls, t] : syncs[i].parts) if (cls == chosen) raw += t;
		// <br> → 줄바꿈, 나머지 태그 제거, 엔티티(&nbsp; 등) 해석
		std::wstring t;
		const std::wstring rl = Lower(raw);
		for (size_t k = 0; k < raw.size(); k++) {
			if (rl.compare(k, 3, L"<br") == 0) { t += L'\n'; k = raw.find(L'>', k); if (k == std::wstring::npos) break; continue; }
			t += raw[k];
		}
		t = TidyLines(DecodeEntities(StripTags(t)));
		if (t.empty()) continue;                  // &nbsp; 만 있는 SYNC = 자막 지우기
		SubtitleEntry e;
		e.startSec = syncs[i].t;
		e.endSec   = (i + 1 < syncs.size()) ? syncs[i + 1].t : e.startSec + 5.0;
		if (e.endSec <= e.startSec) e.endSec = e.startSec + 5.0;
		e.text = std::move(t);
		result.push_back(std::move(e));
	}
	SortByStart(result);
	return result;
}

// ─────────────────────────── ASS / SSA ───────────────────────────

// ASS 대사 텍스트 정리: 효과 블록 제거, \N·\n → 줄바꿈, \h → 공백
static std::wstring CleanAssText(std::wstring t) {
	std::wstring out;
	bool inBrace = false;
	for (size_t i = 0; i < t.size(); i++) {
		if (t[i] == L'{') { inBrace = true; continue; }
		if (t[i] == L'}') { inBrace = false; continue; }
		if (inBrace) continue;
		if (t[i] == L'\\' && i + 1 < t.size()) {
			const wchar_t n = t[i + 1];
			if (n == L'N' || n == L'n') { out += L'\n'; i++; continue; }
			if (n == L'h') { out += L' '; i++; continue; }
		}
		out += t[i];
	}
	return TidyLines(out);
}

// 쉼표로 구분된 앞의 n개 필드를 건너뛴 나머지 (마지막 Text 필드는 쉼표를 포함할 수 있음)
static std::wstring AfterCommas(const std::wstring& s, int n) {
	size_t p = 0;
	for (int i = 0; i < n; i++) {
		p = s.find(L',', p);
		if (p == std::wstring::npos) return {};
		p++;
	}
	return s.substr(p);
}

static std::vector<SubtitleEntry> ParseAssText(const std::wstring& text) {
	std::vector<SubtitleEntry> result;
	bool inEvents = false;
	// 기본 필드 순서 (Format 줄이 있으면 그걸 따름)
	int idxStart = 1, idxEnd = 2, nFields = 10;
	for (const auto& raw : SplitLines(text)) {
		const std::wstring line = Trim(raw);
		if (!line.empty() && line[0] == L'[') { inEvents = (Lower(line) == L"[events]"); continue; }
		if (!inEvents) continue;
		const std::wstring low = Lower(line);
		if (low.rfind(L"format:", 0) == 0) {
			int i = 0; nFields = 0;
			std::wstring f = line.substr(7);
			size_t s = 0;
			for (size_t k = 0; k <= f.size(); k++) {
				if (k == f.size() || f[k] == L',') {
					const std::wstring name = Lower(Trim(f.substr(s, k - s)));
					if (name == L"start") idxStart = i;
					if (name == L"end")   idxEnd = i;
					i++; s = k + 1;
				}
			}
			nFields = i;
			continue;
		}
		if (low.rfind(L"dialogue:", 0) != 0) continue;
		const std::wstring data = Trim(line.substr(9));
		auto field = [&](int idx) {
			std::wstring rest = AfterCommas(data, idx);
			return rest.substr(0, rest.find(L','));
		};
		SubtitleEntry e;
		e.startSec = ParseClock(field(idxStart));
		e.endSec   = ParseClock(field(idxEnd));
		e.text     = CleanAssText(AfterCommas(data, nFields - 1));
		if (!e.text.empty()) result.push_back(std::move(e));
	}
	SortByStart(result);
	return result;
}

// ─────────────────────────── 파일 단위 ───────────────────────────

static std::wstring ExtLower(const std::wstring& path) {
	const size_t dot = path.find_last_of(L'.');
	const size_t slash = path.find_last_of(L"\\/");
	if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) return {};
	return Lower(path.substr(dot));
}

bool IsSubtitleFile(const std::wstring& path) {
	const std::wstring e = ExtLower(path);
	return e == L".srt" || e == L".smi" || e == L".sami" || e == L".ass" || e == L".ssa";
}

std::vector<SubtitleEntry> LoadSubtitleFile(const std::wstring& path) {
	std::string raw;
	if (!ReadFileBytes(path, raw)) return {};
	const std::wstring text = DecodeText(raw);
	const std::wstring ext = ExtLower(path);
	if (ext == L".smi" || ext == L".sami") return ParseSmiText(text);
	if (ext == L".ass" || ext == L".ssa")  return ParseAssText(text);
	// 확장자가 .srt라도 내용이 SAMI인 파일이 있어 내용으로 한 번 더 확인
	if (Lower(text.substr(0, 512)).find(L"<sami") != std::wstring::npos) return ParseSmiText(text);
	return ParseSrtText(text);
}

std::wstring FindSubtitleForVideo(const std::wstring& videoPath) {
	const size_t dot = videoPath.find_last_of(L'.');
	const size_t slash = videoPath.find_last_of(L"\\/");
	const std::wstring base = (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash))
		? videoPath.substr(0, dot) : videoPath;
	static const wchar_t* langs[] = { L".ko", L".kor", L".korean", L"" };   // 한국어 표시 우선
	static const wchar_t* exts[]  = { L".srt", L".smi", L".ass", L".ssa", L".sami" };
	for (const wchar_t* lang : langs)
		for (const wchar_t* ext : exts) {
			const std::wstring cand = base + lang + ext;
			if (GetFileAttributesW(cand.c_str()) != INVALID_FILE_ATTRIBUTES) return cand;
		}
	return {};
}

// ─────────────────────────── 그림 자막 ───────────────────────────

static void RleEncode(const uint8_t* src, int w, int h, int stride, std::vector<uint8_t>& out) {
	out.clear();
	for (int y = 0; y < h; y++) {
		const uint8_t* row = src + (size_t)y * stride;
		for (int x = 0; x < w; ) {
			const uint8_t v = row[x];
			int n = 1;
			while (x + n < w && n < 255 && row[x + n] == v) n++;
			out.push_back((uint8_t)n);
			out.push_back(v);
			x += n;
		}
	}
}

void DecodeSubtitleRect(const SubtitleImage::Rect& r, std::vector<uint32_t>& out) {
	// 팔레트를 미리 premultiplied BGRA로
	uint32_t pal[256];
	for (int i = 0; i < 256; i++) {
		const uint32_t c = r.palette[i];
		const uint32_t a = c >> 24;
		const uint32_t R = ((c >> 16) & 0xFF) * a / 255, G = ((c >> 8) & 0xFF) * a / 255, B = (c & 0xFF) * a / 255;
		pal[i] = (a << 24) | (R << 16) | (G << 8) | B;
	}
	out.assign((size_t)r.w * r.h, 0);
	size_t o = 0;
	for (size_t i = 0; i + 1 < r.rle.size() && o < out.size(); i += 2) {
		const uint32_t c = pal[r.rle[i + 1]];
		for (int k = 0; k < r.rle[i] && o < out.size(); k++) out[o++] = c;
	}
}

// ─────────────────────────── 내장 자막 ───────────────────────────

static std::wstring Utf8(const char* s) {
	return s ? ToWide(CP_UTF8, s, (int)strlen(s), false) : std::wstring();
}

std::vector<SubtitleEntry> ParseEmbeddedFile(const std::wstring& videoPath, int track,
	const std::atomic<bool>& cancel,
	const std::function<void(const std::vector<SubtitleEntry>&)>& progress)
{
	std::vector<SubtitleEntry> result;
	const int n8 = WideCharToMultiByte(CP_UTF8, 0, videoPath.c_str(), -1, nullptr, 0, nullptr, nullptr);
	std::string path8(n8 > 0 ? n8 : 1, '\0');
	WideCharToMultiByte(CP_UTF8, 0, videoPath.c_str(), -1, path8.data(), n8, nullptr, nullptr);

	// 재생용과 별개의 파일 핸들 (재생 중인 디코더와 동시에 읽어도 서로 영향 없음)
	AVFormatContext* fc = nullptr;
	if (avformat_open_input(&fc, path8.c_str(), nullptr, nullptr) < 0) return result;
	int streamIdx = -1;
	for (unsigned i = 0, n = 0; i < fc->nb_streams; i++) {
		if (fc->streams[i]->codecpar->codec_type != AVMEDIA_TYPE_SUBTITLE) continue;
		if ((int)n++ == track) { streamIdx = (int)i; break; }
	}
	AVCodecContext* ctx = nullptr;
	const AVCodec* codec = (streamIdx >= 0) ? avcodec_find_decoder(fc->streams[streamIdx]->codecpar->codec_id) : nullptr;
	if (codec) {
		ctx = avcodec_alloc_context3(codec);
		if (ctx && (avcodec_parameters_to_context(ctx, fc->streams[streamIdx]->codecpar) < 0 ||
		            avcodec_open2(ctx, codec, nullptr) < 0))
			avcodec_free_context(&ctx);
	}
	if (!ctx) { avformat_close_input(&fc); return result; }

	// 자막 외 스트림은 버리도록 지정 → 영상·소리 패킷을 만들지 않아 훨씬 빠름
	for (unsigned i = 0; i < fc->nb_streams; i++)
		if ((int)i != streamIdx) fc->streams[i]->discard = AVDISCARD_ALL;

	const AVRational tb = fc->streams[streamIdx]->time_base;
	const AVCodecDescriptor* desc = avcodec_descriptor_get(fc->streams[streamIdx]->codecpar->codec_id);
	const bool bitmapStream = desc && (desc->props & AV_CODEC_PROP_BITMAP_SUB);
	std::vector<size_t> openImages;   // 끝 시각을 아직 모르는 그림 자막 (다음 장면이 오면 거기서 끝남)
	AVPacket* pkt = av_packet_alloc();
	auto lastReport = std::chrono::steady_clock::now();
	while (!cancel.load() && av_read_frame(fc, pkt) >= 0) {
		if (pkt->stream_index == streamIdx) {
			AVSubtitle sub{};
			int got = 0;
			if (avcodec_decode_subtitle2(ctx, &sub, &got, pkt) >= 0 && got) {
				const double pts = (pkt->pts != AV_NOPTS_VALUE) ? pkt->pts * av_q2d(tb) : 0.0;
				const double dur = (pkt->duration > 0) ? pkt->duration * av_q2d(tb)
					: (sub.end_display_time > 0 ? sub.end_display_time / 1000.0 : 3.0);
				if (bitmapStream) {
					// 그림 자막: 한 장면 = 한 항목. PGS는 "지우기" 장면(조각 0개)으로 앞 장면을 끝냄
					const double start = pts + sub.start_display_time / 1000.0;
					for (size_t k : openImages)
						if (result[k].endSec > start) result[k].endSec = start;
					openImages.clear();
					auto img = std::make_shared<SubtitleImage>();
					img->canvasW = ctx->width;
					img->canvasH = ctx->height;
					for (unsigned r = 0; r < sub.num_rects; r++) {
						const AVSubtitleRect* rect = sub.rects[r];
						if (rect->type != SUBTITLE_BITMAP || rect->w <= 0 || rect->h <= 0 || !rect->data[0] || !rect->data[1])
							continue;
						SubtitleImage::Rect ir;
						ir.x = rect->x; ir.y = rect->y; ir.w = rect->w; ir.h = rect->h;
						memcpy(ir.palette, rect->data[1], sizeof(uint32_t) * std::min(256, std::max(0, rect->nb_colors)));
						RleEncode(rect->data[0], rect->w, rect->h, rect->linesize[0], ir.rle);
						img->rects.push_back(std::move(ir));
					}
					if (!img->rects.empty()) {
						// 끝 시각: 파일에 있으면 그 값, 없으면 다음 장면까지 (최대 10초)
						const bool knownEnd = sub.end_display_time > sub.start_display_time &&
						                      sub.end_display_time != UINT32_MAX && sub.end_display_time < 60000;
						SubtitleEntry e;
						e.startSec = start;
						e.endSec   = knownEnd ? pts + sub.end_display_time / 1000.0 : start + 10.0;
						e.image    = std::move(img);
						result.push_back(std::move(e));
						openImages.push_back(result.size() - 1);
					}
				}
				for (unsigned r = 0; !bitmapStream && r < sub.num_rects; r++) {
					const AVSubtitleRect* rect = sub.rects[r];
					std::wstring text;
					if (rect->type == SUBTITLE_ASS && rect->ass) {
						// FFmpeg 3.0 이후 형식: "ReadOrder,Layer,Style,Name,MarginL,MarginR,MarginV,Effect,Text"
						// 예전 형식: "Dialogue: Layer,Start,End,Style,Name,MarginL,MarginR,MarginV,Effect,Text"
						const std::wstring line = Utf8(rect->ass);
						text = (line.rfind(L"Dialogue:", 0) == 0)
							? CleanAssText(AfterCommas(line.substr(9), 9))
							: CleanAssText(AfterCommas(line, 8));
					} else if (rect->type == SUBTITLE_TEXT && rect->text) {
						text = TidyLines(StripTags(Utf8(rect->text)));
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
			// 중간 결과 전달 (영상 앞부분 자막을 먼저 볼 수 있게)
			const auto now = std::chrono::steady_clock::now();
			if (progress && now - lastReport > std::chrono::milliseconds(1500)) {
				lastReport = now;
				std::vector<SubtitleEntry> snap = result;
				SortByStart(snap);
				progress(snap);
			}
		}
		av_packet_unref(pkt);
	}
	av_packet_free(&pkt);
	avcodec_free_context(&ctx);
	avformat_close_input(&fc);
	SortByStart(result);
	return result;
}

// ─────────────────────────── 재생 위치 조회 ───────────────────────────

std::vector<int> GetActiveSubtitles(const std::vector<SubtitleEntry>& subs, double posSec) {
	std::vector<int> active;
	int lo = 0, hi = (int)subs.size() - 1, last = -1;
	while (lo <= hi) {
		const int mid = (lo + hi) / 2;
		if (subs[mid].startSec <= posSec) { last = mid; lo = mid + 1; }
		else hi = mid - 1;
	}
	for (int i = last; i >= 0 && i > last - 64; --i)
		if (posSec < subs[i].endSec) active.push_back(i);
	std::reverse(active.begin(), active.end());
	return active;
}

std::wstring GetSubtitleAt(const std::vector<SubtitleEntry>& subs, double posSec) {
	if (subs.empty()) return {};
	// 시작 시각이 posSec 이하인 마지막 항목 (이진 탐색)
	int lo = 0, hi = (int)subs.size() - 1, last = -1;
	while (lo <= hi) {
		const int mid = (lo + hi) / 2;
		if (subs[mid].startSec <= posSec) { last = mid; lo = mid + 1; }
		else hi = mid - 1;
	}
	if (last < 0) return {};
	// 앞쪽에 먼저 시작해 아직 끝나지 않은 자막도 함께 (겹치는 대사·화자 둘)
	std::vector<int> active;
	for (int i = last; i >= 0 && i > last - 64; --i)
		if (posSec < subs[i].endSec) active.push_back(i);
	std::wstring out;
	for (auto it = active.rbegin(); it != active.rend(); ++it) {   // 시작 순서대로
		if (!out.empty()) out += L'\n';
		out += subs[*it].text;
	}
	return out;
}
