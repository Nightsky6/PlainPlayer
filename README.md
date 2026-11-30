<p align="center">
  <img src="assets/PlainPlayer.svg" width="96" alt="PlainPlayer 아이콘">
</p>

<h1 align="center">PlainPlayer</h1>

<p align="center">
  FFmpeg · Direct3D 11 · WASAPI 기반의 Windows용 동영상 플레이어
</p>

C++와 Win32 API만으로 만든 가벼운 동영상 플레이어입니다. 영상 디코딩은 FFmpeg, 화면 출력은
Direct3D 11, 소리는 WASAPI로 직접 처리하며, 인터페이스는 Direct2D로 그립니다.

## 기능

**재생**
- FFmpeg가 읽을 수 있는 대부분의 동영상·음성 형식
- 오디오 장치 시계 기준의 정확한 A/V 싱크
- 재생 속도 0.5~4배 (음높이 유지), 0.1배 단위 조절
- 프레임 단위 이동, 챕터 이동, 구간(A-B) 반복, 이어서 재생, 최근 파일

**HDR**
- HDR(PQ) 영상을 일반 모니터에 맞게 톤 매핑 (ITU-R BT.2390)
- HDR 모니터에서는 HDR 그대로 출력하고 정적 메타데이터(SMPTE ST 2086, MaxCLL/MaxFALL) 전달
- 장면별 동적 메타데이터(SMPTE ST 2094-40, HDR10+ 형식) 반영
- 단일 레이어 IPT 방식 HDR(Dolby Vision 프로파일 5) 색 재구성과 장면 밝기 정보 반영

**자막**
- 외부 자막: SRT, SMI(SAMI), ASS/SSA — 인코딩 자동 판별 (UTF-8, UTF-16, CP949)
- 내장 자막: 텍스트(SRT, ASS, WebVTT …)와 그림 자막(PGS, VobSub, DVB)
- 자막 트랙 선택, 자동 선택(한국어 우선), 싱크 조절, 끌어다 놓기로 불러오기

**화면**
- 영상 위에 겹치는 반투명 컨트롤바, 어두운 테마, 고해상도(DPI) 화면 대응
- 화면 캡처 저장

## 단축키

| 키 | 동작 |
|---|---|
| Space | 재생 / 일시정지 |
| ← → | 5초 이동 (Shift: 챕터 이동) |
| , . | 한 프레임씩 이동 (일시정지 중) |
| ↑ ↓ · 휠 | 볼륨 |
| M | 음소거 |
| C / X | 0.1배 빠르게 / 느리게 |
| ] [ | 재생 속도 한 단계 빠르게 / 느리게 |
| Z · Backspace | 보통 속도 (1.0x) |
| V | 자막 켜기 / 끄기 |
| L | 다음 자막 트랙 |
| G / H | 자막 0.1초 앞당기기 / 늦추기 (Shift+H: 초기화) |
| A / B | 구간 반복 시작점 / 끝점 |
| F · Enter · 더블클릭 | 전체 화면 |
| Ctrl+O / Ctrl+S | 파일 열기 / 화면 캡처 |
| F1 · ? | 단축키 목록 |

## 빌드

### 필요한 것
- Windows 10 이상 (64비트)
- Visual Studio 2026 — "C++를 사용한 데스크톱 개발" 워크로드 (플랫폼 도구 집합 v145)
- FFmpeg 8.x **shared** 빌드 (`include`, `lib`, `bin` 폴더가 있는 것)
  - 예: [gyan.dev](https://www.gyan.dev/ffmpeg/builds/)의 `full_build-shared`,
    [BtbN](https://github.com/BtbN/FFmpeg-Builds/releases)의 `win64-gpl-shared`

### 순서
1. FFmpeg를 압축 해제합니다. 기본 위치는 `C:\ffmpeg\ffmpeg-master-latest-win64-gpl-shared`입니다.
   다른 곳에 두었다면 환경 변수 `FFMPEG_ROOT`를 그 폴더로 지정하세요.
2. `PlainPlayer.slnx`를 Visual Studio로 열고 `Release | x64`로 빌드합니다.
   명령줄에서는:
   ```
   msbuild PlainPlayer.vcxproj /p:Configuration=Release /p:Platform=x64 /p:FFmpegRoot=D:\ffmpeg
   ```
3. 빌드가 끝나면 FFmpeg DLL이 `x64\Release`로 자동 복사됩니다.

## 폴더 구성

| 파일 | 역할 |
|---|---|
| `Decoder.*` | 파일 읽기·디코딩 스레드, 탐색, 재생 속도 필터 |
| `Player.*` | 재생 제어, A/V 싱크, 프레임 표시 시점 |
| `AudioPlayer.*` | WASAPI 출력, 오디오 시계 |
| `VideoRenderer.*` | Direct3D 11 출력, YUV→RGB, HDR 톤 매핑, 동적 HDR 색 재구성 |
| `SubtitleParser.*` | 외부·내장 자막 읽기 (텍스트·그림) |
| `ControlBar.*`, `Osd.*`, `InfoDialogs.*`, `UiGfx.*` | Direct2D 인터페이스 |
| `PlainPlayer.cpp` | 메인 창, 메뉴, 단축키, 자막 표시 |
| `tools/dvgen` | 동적 HDR 메타데이터 테스트 영상 생성 도구 |

## 라이선스

PlainPlayer는 [GNU General Public License 버전 3 이상](LICENSE)으로 배포됩니다.

FFmpeg는 FFmpeg 개발자들의 저작물이며 자체 라이선스를 따릅니다. 위에 예로 든 GPL 빌드를 쓰면
FFmpeg도 GPL 버전 3 이상입니다. 프로그램 안의 **⋯ 메뉴 → 라이선스**에서 실제로 연결된 FFmpeg의
버전·라이선스·포함된 외부 라이브러리를 볼 수 있습니다.

## 상표

Dolby, Dolby Vision은 Dolby Laboratories, Inc.의 상표이며, HDR10+는 HDR10+ Technologies, LLC의
상표입니다. 이 이름들은 PlainPlayer가 재생할 수 있는 영상 형식을 설명하기 위해서만 사용합니다.
PlainPlayer는 이 회사들과 관련이 없으며, 이 회사들의 인증이나 보증을 받은 제품이 아닙니다.
