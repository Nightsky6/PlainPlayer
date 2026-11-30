# dvgen — Dolby Vision 프로파일 5 테스트 영상 생성기

PlainPlayer의 Dolby Vision 프로파일 5 재구성과 L1 장면 밝기 처리를 검증하는 도구입니다.
**정답을 미리 알고 있는** 프로파일 5 영상을 만들어, 플레이어 출력이 정답과 같은지 비교합니다.

## 사용법

```bat
tools\dvgen\run.bat              :: tools\dvgen\out 에 생성 (처음 실행 시 자동 빌드)
tools\dvgen\run.bat D:\테스트     :: 원하는 폴더에 생성 (한글 경로 가능)
tools\dvgen\build.bat            :: 빌드만 (결과: tools\dvgen\bin\dvgen.exe)
```

- 필요한 것: Visual Studio C++ (vswhere로 자동 탐색), FFmpeg 개발 패키지(헤더·lib·DLL)
- FFmpeg 경로 기본값은 `PlainPlayer.vcxproj`와 같은 `C:\ffmpeg\ffmpeg-master-latest-win64-gpl-shared`입니다.
  다른 곳에 있으면 환경 변수 `FFMPEG_ROOT`로 지정하세요.
- FFmpeg의 libx265가 Dolby Vision RPU를 지원해야 합니다 (`ffmpeg -h encoder=libx265`에 `-dolbyvision` 옵션이 보이면 됨).

## 생성되는 파일 (6초, 1280x720, 색 막대 7개 + 회색 램프)

| 파일 | 내용 | 용도 |
|---|---|---|
| `ref.mkv` | 일반 HDR10 (BT.2020 PQ, 전체 범위) | 정답 기준 |
| `p5.mkv` | DV 프로파일 5. L1 최대 밝기 0~3초 4000nits, 3초~ 300nits | 재구성 + L1 장면 전환 확인 |
| `p5_nol1.mkv` | `p5.mkv`에서 L1만 뺀 것 (톤매핑 기준이 `ref.mkv`와 같은 1000nits) | `ref.mkv`와 픽셀 비교 |

`p5.mkv`의 기본 레이어에는 재구성 곡선의 **역함수**를 적용한 값이 들어 있고, RPU에는 정방향 곡선이 들어 있습니다.
재구성이 올바르면 `ref.mkv`와 같은 그림이 나오고, 틀리면 밝기·색이 눈에 띄게 어긋납니다.
영상 자체의 색 정보(VUI)는 실제 프로파일 5처럼 "미지정"이라, Dolby Vision 처리 없이는 HDR로도 인식되지 않습니다.

재구성 곡선은 플레이어의 모든 계산 경로를 거치도록 골랐습니다.

| 채널 | 곡선 | 확인하는 것 |
|---|---|---|
| Y | 두 구간: 0.8x + 0.2x² / −0.1 + 1.1x | 구간 선택, x² 항 |
| Cb | MMR 1차: 0.05 + 0.9·Cb | MMR 계수 위치 |
| Cr | MMR 2차: 0.05 + 0.8·Cr + 0.2·Cr² | 차수별 계수 위치 |

## 확인 방법

1. **색 재현** — SDR 모니터(또는 Windows HDR 끔)에서 `ref.mkv`와 `p5_nol1.mkv`를 열어 비교합니다.
   두 화면이 거의 같아야 합니다. 2026-11 검증 당시 화면 캡처 값(SDR 톤매핑):

   | 지점 | ref.mkv | p5_nol1.mkv |
   |---|---|---|
   | 흰색 | 224,231,225 | 230,230,230 |
   | 노랑 | 228,231,0 | 233,227,0 |
   | 빨강 | 246,0,0 | 247,0,0 |
   | 회색 램프 4지점 | 19 / 71 / 170 / 246 | 20 / 73 / 174 / 253 |

   `ref.mkv` 쪽의 미세한 초록 기운은 10비트 전체 범위의 무채색 반올림(512/1023) 때문이며,
   `p5_nol1.mkv`의 완전한 회색이 오히려 정확한 값입니다.

2. **L1 장면 전환** — `p5.mkv`를 Visual Studio 디버거로 재생하면 출력 창에 다음이 찍혀야 합니다.
   ```
   [Decoder] Dolby Vision profile 5 (BL compat 0)
   [Player] DV L1 scene peak 4000 nits (pts 0.033)
   [Player] DV L1 scene peak 300 nits (pts 3.000)
   ```
   SDR 화면에서는 3초 이후(300nits 장면)가 앞 장면보다 밝게 보여야 합니다.

3. **HDR 출력 경로** — HDR 모니터가 없으면 환경 변수 `PLAINPLAYER_FORCE_HDR_OUTPUT=1`로 강제할 수 있습니다.
   출력 창에 `[Renderer] HDR output: ...`와 `SetHDRMetaData ...`가 한 번씩 찍히고,
   3초 장면 전환 때 메타데이터가 다시 전송되지 않아야 합니다.

## 참고

- RPU는 직접 만들지 않고 FFmpeg 공식 생성기(libx265 `dolbyvision` 옵션)가 만듭니다.
  `ffprobe -show_frames`로 재구성 계수가 그대로 들어갔는지 볼 수 있습니다.
- `out\`, `bin\` 폴더는 생성물이라 지워도 `run.bat`으로 다시 만들 수 있습니다.
- 실제 스트리밍 프로파일 5 파일은 훨씬 복잡한 곡선을 쓰므로, 이 도구는 계산 경로 검증용이고
  실제 파일 확인을 대신하지는 않습니다.
