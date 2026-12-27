# Cellular48 v2.2 — 구현 아키텍처 및 상세 기술·디자인 명세 (AI 컨텍스트용)

> 본 문서는 **Cellular48 v2.2**의 실제 코드베이스와 UI/UX 디자인 구현 상태를 기준으로 작성된 마스터 기술 레퍼런스입니다.
> 추후 AI 코딩 에이전트나 개발자가 오디오 엔진·DSP·직렬화·하드웨어 UI·멀티플랫폼 포팅을 분석하거나 안전하게 수정/재설계할 수 있도록 핵심 설계 규약, 파라미터 명세, 픽셀 단위 레이아웃, 컬러/폰트/위젯 스펙, 빌드 및 검증 절차를 모두 포함합니다.

---

## 1. 프로젝트 개요 및 빌드 규약

- **프로젝트명 / CLAP ID**: `Cellular48` / `com.seokju.cellular48`
- **언어 / 표준**: C++17 (`-std=c++17`), macOS Objective-C++ (`.mm`, `-fobjc-arc`)
- **macOS 최소 호환성**: `CELLULAR48_OSX_ARCH`에 따라 자동 분기 (`x86_64` 단독 기본값 = `10.13`, `arm64` 또는 `"x86_64;arm64"` Universal = `11.0` 자동 상향)
- **기본 빌드 타입 (`Release`)**: `CMakeLists.txt`는 단일 구성 제너레이터(Makefiles/Ninja)에서 `CMAKE_BUILD_TYPE`이 미지정일 때 자동으로 `Release` (`-O3 -DNDEBUG`)를 강제해 `-O0` 비최적화 빌드 사고를 방지합니다.
- **컴파일러 주의사항 (macOS)**: Homebrew LLVM이 PATH에 있더라도 macOS Cocoa/Metal `.mm` 빌드를 위해 **Apple Clang (`/usr/bin/clang`, `/usr/bin/clang++`)**을 사용합니다.

### 빌드 및 자동 검증 명령어
```bash
# 1. CMake 구성 및 전체 타겟 빌드 (CLAP + Standalone + Tests)
cmake -B build \
  -DCMAKE_C_COMPILER=/usr/bin/clang \
  -DCMAKE_CXX_COMPILER=/usr/bin/clang++ \
  -DBUILD_TESTING=ON \
  -DBUILD_STANDALONE=ON \
  -DCELLULAR48_OSX_ARCH="x86_64"
cmake --build build -j4

# 2. 헤드리스 단위/통합 테스트 실행
./build/cellular48_tests

# 3. CLAP 규격 검증 (clap-validator)
clap-validator validate build/Cellular48.clap

# 4. macOS 10.13 배포 타겟 & 아키텍처 확인
otool -hv build/Cellular48.clap/Contents/MacOS/Cellular48
otool -l build/Cellular48.clap/Contents/MacOS/Cellular48 | grep -A 3 LC_VERSION_MIN_MACOSX

# 5. 코어/플랫폼 헤더 격리 정적 검사 (결과 0건이어야 함)
grep -rnE '<(Cocoa|Metal|X11|windows\.h)' src/engine src/preset
```

### 산출물 및 번들 리소스 (macOS 기준)
| CMake 타겟 | 출력 경로 | 설명 |
| :--- | :--- | :--- |
| `cellular48_core` | `build/libcellular48_core.a` | 순수 C++17 오디오 엔진 + 마스터 섹션 + 직렬화 정적 라이브러리 (OS 헤더 0개) |
| `cellular48_ui` | `build/libcellular48_ui.a` | Dear ImGui + `Theme` + `HardwareWidgets` + `MainEditor` + `MasterPanel` + `WaveformView` + `SampleFinder` + `UserPrefs` + `PlatformWindow` |
| `Cellular48` | `build/Cellular48.clap` | CLAP 플러그인 번들 (`_clap_entry` 심볼 익스포트, `Contents/Resources/` 폰트·에셋 번들, macOS `SetFile -a B` 적용) |
| `Cellular48_vst3` | `build/Cellular48.vst3` | `clap-wrapper` + `vst3sdk` 기반 VST3 플러그인 번들 (`Contents/Resources/` 폰트·에셋 번들) |
| `Cellular48Standalone` | `build/Cellular48.app` | `miniaudio` + CoreMIDI 단독 실행 앱 (`Contents/Resources/Daum_Regular.ttf` 번들) |
| `cellular48_tests` | `build/cellular48_tests` | 헤드리스 단위/통합 테스트 바이너리 |

### 외부 의존성 (`third_party/`) 및 macOS 10.13 호환성 규칙
- `third_party/clap` (v1.2.5+ 호환) & `third_party/clap-helpers`
- `third_party/imgui` (v1.91.5, Metal + OpenGL3 백엔드, `IMGUI_DISABLE_OBSOLETE_FUNCTIONS` 주의: `ImGuiCol_NavCursor` 사용)
- `third_party/ghc/filesystem.hpp` (`gulrak/filesystem` v1.5.14) — **전 코드베이스에서 `std::filesystem` 금지, `ghc::filesystem`만 사용** (macOS 10.13/10.14 링크 에러 방지)
- `third_party/dr_libs/dr_wav.h`, `dr_flac.h` — WAV/FLAC 디코딩 및 32-bit float WAV 저장
- `third_party/miniaudio/miniaudio.h` — Standalone 오디오 출력 I/O
- `third_party/nlohmann/json.hpp` — JSON 직렬화
- `third_party/stb/stb_image.h` — 향후 크로스플랫폼 커스텀 스킨 이미지 로딩용
- **macOS 10.13 C++17 필수 제약**:
  - `alignas(64)` 같은 과다 정렬(over-alignment)은 macOS 10.14+ `operator new(size_t, std::align_val_t)`를 요구하므로 금지합니다. (`SpscQueue`는 `char m_pad[...]` 패딩 배열로 캐시라인 분리 구현)
  - 오디오 스레드 내부에서 `thread_local` 사용을 피하고 소형 스택 버퍼를 사용합니다.
  - `ImFontAtlas::AddFontFromFileTTF()`에 스택 로컬 `ImVector<ImWchar>` 포인터 전달 금지 (지연 `Build()` 시 댕글링 포인터 크래시 발생 → `io.Fonts->GetGlyphRangesDefault()` / `GetGlyphRangesKorean()` 정적 테이블만 사용).
- **macOS `.clap` 번들 Finder 표시 주의사항**: macOS는 `.clap` 확장자를 시스템 패키지(`LSTypeIsPackage`)로 기본 등록하지 않는 경우가 많아 Finder에서 일반 폴더로 보일 수 있습니다. `CMakeLists.txt`에서 `SetFile -a B`를 `POST_BUILD`로 실행해 Finder 번들 비트(`B`)를 켜므로, macOS 빌드 훅 수정 시 이 단계가 누락되지 않도록 주의합니다.

---

## 2. 디렉토리 및 모듈 맵

```text
Cellular48/
├── CMakeLists.txt
├── ARCHITECTURE.md                    # 본 아키텍처·디자인 마스터 문서
├── Daum_Regular.ttf                   # 번들 한글/영문 파인더 폰트 (Contents/Resources/ 자동 복사)
├── assets/
│   └── pad_silicone.png               # 옵션 스킨용 128x100 그레이스케일 패드 음영 PNG
├── cmake/
│   ├── Info.plist.in                  # Cellular48.clap 번들 plist
│   └── StandaloneInfo.plist.in        # Cellular48.app 번들 plist
├── src/
│   ├── plugin_entry.cpp               # clap_entry 및 clap_plugin_factory
│   ├── CellularPlugin.hpp/.cpp        # CLAP 라이프사이클, 8버스, params, state, latency, gui 연동
│   ├── engine/                        # [100% Pure C++17 — OS 헤더 전면 금지]
│   │   ├── CoreInfo.cpp               # 버전 및 ghc::filesystem 유틸
│   │   ├── SpscQueue.hpp              # Lock-free SPSC 링버퍼 (캐시라인 패딩)
│   │   ├── SampleBuffer.hpp           # 불변 32-bit float 듀얼-모노/스테레오 버퍼 + cropStart/EndNorm + clone()
│   │   ├── SampleLoader.hpp/.cpp      # WAV/FLAC 디코딩, Float32 WAV 저장, 비파괴 Crop/Reverse
│   │   ├── DspUtils.hpp               # ScopedNoDenormals, kVelocityReference, OnePoleSmoother, TptSvf(LPF/HPF/BPF/Peak/HighShelf), TiltEq, AllPass1, asymmetricTanh, FastPrng
│   │   ├── AugmentDsp.hpp/.cpp        # 4계층 물리 증강 DSP + Anti-Machine-Gun
│   │   ├── Voice.hpp/.cpp             # 단일 보이스, CellParams, Velocity 110 커브/LPF, AHDSR(ON/OFF), forceMono, 2ms Choke
│   │   ├── MasterSection.hpp/.cpp     # BS.1770 KWeightingFilter, 0-latency Soft Clipper, 1ms Lookahead Safety Limiter, 스테레오 L/R 피크 MeterSnapshot
│   │   └── DrumEngine.hpp/.cpp        # 48셀, 64보이스 풀, MPSC/SPSC 큐, 4단계 Reclaim, 8버스 믹싱, 오디션, MasterSection 연동
│   ├── preset/                        # [100% Pure C++17 — OS 헤더 전면 금지]
│   │   └── KitSerializer.hpp/.cpp     # .bkit (비파괴 Crop/Reverse 복원 포함), Collect & Save, .bkitm(v3 CRC32), CLAP State 직렬화
│   ├── platform/                      # [OS 창/그래픽/다이얼로그 격리 계층]
│   │   ├── PlatformWindow.hpp         # ScopedImGuiContext + 추상 PlatformWindow 인터페이스 (getNoiseTexture/getPadTexture 포함)
│   │   ├── PlatformWindow_Mac.mm      # [구현 완료] Cocoa 고정창 + Metal 우선 / OpenGL 3.2 Core 폴백 + 256x256 브러시드 메탈 텍스처
│   │   ├── PlatformWindow_Linux.cpp   # X11/Xwayland + GLX OpenGL 3.3, 임베딩/디스크 PNG 스킨 로더(`stb_image`), XDND v5, `tickEmbedded()`
│   │   └── PlatformWindow_Win.cpp     # [2차 포팅 스텁] Win32 HWND + WGL OpenGL 3.3
│   ├── ui/                            # [Dear ImGui 크로스 플랫폼 하드웨어 UI]
│   │   ├── Theme.hpp/.cpp             # Space Gray + #FFA25E 팔레트, DIN Alternate Bold + Daum + Mono 폰트, 휠/리셋 헬퍼
│   │   ├── HardwareWidgets.hpp/.cpp   # 브러시드 메탈 배경/베벨 모듈, 7-레이어 매트 블랙 노브, SSL 버튼, 수직 페이더, 드롭섀도우 드럼 패드 + 4 LED
│   │   ├── MainEditor.hpp/.cpp        # 840x608 고정 하드웨어 레이아웃, 12x4 패드, 중단 파형+퀵셀(Rev/Mono), 하단 2/3(Main|Editor)+1/3(Master)
│   │   ├── MasterPanel.hpp/.cpp       # SSL 스타일 16-세그먼트 스테레오 L/R LED 미터, LUFS/RMS/Crest/GR, CLIP/LIMIT 하드웨어 버튼, Bus 1-8 LED
│   │   ├── WaveformView.hpp/.cpp      # 스테레오 파형 뷰, 7px 인셋 Start/End 드래그 탭, 가로·세로 드래그 미니노브(S:/E:), 실시간 AHDSR 그래프 오버레이
│   │   ├── SampleFinder.hpp/.cpp      # 접이식 파일 브라우저(Daum 폰트), macOS NFD→NFC 한글 정규화, 지브라 리스트, 즐겨찾기, 오디션
│   │   └── UserPrefs.hpp/.cpp         # 통합 설정 파일 cellular48_config.json (즐겨찾기, 최근 샘플/키트 LRU 10개, 마지막 폴더)
│   └── standalone/                    # [단독 실행 호스트]
│       ├── AudioMidiHost.hpp/.cpp     # miniaudio 출력 제어 + JSON 설정 저장/복원
│       ├── MidiInput_Mac.mm           # [구현 완료] CoreMIDI 입력 포트 열거 및 수신
│       ├── MidiInput_Linux.cpp        # ALSA Sequencer MIDI 입력 (`CELLULAR48_HAVE_ALSA` 자동 감지, 미설치 시 stub)
│       ├── MidiInput_Win.cpp          # [2차 포팅 스텁] WinMM
│       └── StandaloneMain.cpp         # 독립 창 실행 루프 및 Audio/MIDI 팝업 툴바
└── tests/
    └── test_engine.cpp                # 전체 자동 검증 테스트 스위트
```

---

## 3. 실시간 오디오 엔진 상세 (`src/engine/`)

### 3.1 스레드 안전성 및 4-Queue 격리 규약
오디오 콜백(`DrumEngine::process`) 내에서는 동적 할당(`new`/`malloc`), 락(`std::mutex`), 파일 I/O, `log`/`sqrt` 호출이 전면 금지되어 있습니다.

| 큐 이름 | 용량 | Producer | Consumer | 역할 |
| :--- | :--- | :--- | :--- | :--- |
| `m_uiToAudioQueue` | 1024 | Main / GUI / State 스레드 (`m_uiProducerMutex` 보호 MPSC) | Audio 스레드 (100% Lock-Free) | 샘플 스왑, 셀 파라미터 갱신, Reset/Move/Swap, 패드 클릭, 오디션, Master/CC4 |
| `m_midiToAudioQueue` | 512 | Standalone MIDI 스레드 (SPSC) | Audio 스레드 | 실시간 MIDI Note On/Off, CC4 *(CLAP 모드는 `clap_input_events` 직접 소비)* |
| `m_audioToUiReclaimQueue` | 64 | Audio 스레드 (SPSC) | Main / UI 스레드 | 모든 보이스 참조가 끝난 구형 `const SampleBuffer*` 반환 |
| `m_meterQueue` | 64 | Audio 스레드 (SPSC) | Main / UI 스레드 (`MasterPanel`) | 선형 피크(L/R/Max/Bus1-8/SelectedCell), 제곱합, K-Weighting 제곱합, Clip GR, Limiter 상태 스냅샷 |

- **4단계 메모리 반환 프로토콜**:
  1. Main 스레드가 불변 `SampleBuffer`를 힙에 할당하고 `uiToAudioQueue`로 포인터 전달 (UI 섀도우 상태 `m_uiCellBuffers` 즉시 갱신).
  2. Audio 스레드가 `m_audioCellBuffers[idx]`를 스왑하고, 기존 포인터를 참조하는 모든 활성 보이스에 **2ms 안티클릭 페이드아웃**을 적용한 뒤 고정 배열 `m_retiredBuffers[256]`에 등록 (`m_retiredCount` 경계 방어 포함).
  3. 매 `process()` 말미에 `flushRetiredBuffersAudioThread()`가 활성 보이스(오디션 포함) 참조가 0인 버퍼만 `m_audioToUiReclaimQueue`에 push. 큐가 가득 차면 **절대 블로킹하지 않고** 보류했다가 다음 사이클에 재시도.
  4. Main 스레드(`MainEditor::render` / `CellularPlugin::onMainThread` / `~DrumEngine()`의 `reset()` 직후 / `stateLoad`)가 `reclaimRetiredBuffers()`로 큐를 비우며 `delete` 수행.
- **Copy 시 이중 해제 방지**: `DrumEngine::copyCell()`은 반드시 `SampleBuffer::clone()`으로 독립 복제본을 할당합니다.
- **Denormal 방어**: `DrumEngine::process()` 진입 시 `ScopedNoDenormals` RAII 가드(x86_64 SSE FTZ/DAZ, arm64 FPCR FZ) 적용 + 필터 상태 변수 `< 1e-20f` 클램핑.

### 3.2 모노 / 스테레오 샘플 파이프라인 및 `CellParams` 전체 명세 (`src/engine/Voice.hpp`)
- **로딩**: `SampleLoader`는 모노(1ch) 샘플을 `left[]`/`right[]`에 1:1 복제(Dual-Mono, `originalChannels = 1` 유지), 스테레오(2ch+)는 L/R 독립 디코딩합니다.
- **재생**: 리샘플링(4점 Cubic 보간) → 벨로시티 LPF → Hybrid 4계층 DSP → **`forceMono` 서밍(`0.5*(L+R)`)** → 센터 유니티 밸런스 패닝(`pan=0` → L `1.0`, R `1.0`) → 버스 믹싱.
- **`Crop` / `Reverse`**: 원본 디스크 파일이나 임시 폴더를 전혀 건드리지 않고 **RAM의 새 `SampleBuffer` 복사본**만 교체합니다 (`isBufferModified = true`, 원본 기준 누적 `cropStartNorm`/`cropEndNorm` 갱신).

| 필드명 | 타입 | 범위 / 기본값 | 설명 |
| :--- | :--- | :--- | :--- |
| `triggerNote` | `int` | `0..127` / `36 + cellIndex` | MIDI 트리거 노트 (동일 노트로 1:N 레이어링 지원) |
| `outputBus` | `int` | `0..7` / `0` | 스테레오 출력 버스 (`0` = Main, `1..7` = Bus 2~8) |
| `chokeGroup` | `int` | `0..8` / `0` | 초크 그룹 (`0` = Off, `1..8` = 동일 그룹 기존 보이스 2ms 페이드아웃) |
| `gain` | `float` | `0.0..2.0` / `1.0` | 셀 선형 게인 (`1.0` = 0 dB, 6ms 스무딩) |
| `pan` | `float` | `-1.0..+1.0` / `0.0` | 센터 유니티 선형 밸런스 팬 (`0.0` → L `1.0`, R `1.0`, 6ms 스무딩) |
| `tuneSemitones` | `float` | `-24.0..+24.0` / `0.0` | 피치 튜닝 (반음 단위, 4점 Cubic 보간) |
| `startNorm`, `endNorm` | `float` | `0.0..1.0` / `0.0`, `1.0` | 비파괴 재생 시작/종료 트림 구간 |
| `ampEnvEnabled` | `bool` | **`false`** (기본 OFF) | Volume Envelope 활성화 토글 (`false` 시 AHDSR 완전 바이패스, 유니티 `1.0`) |
| `attackMs`, `holdMs`, `decayMs` | `float` | ms / `0.0` | AHDSR 시간 파라미터 |
| `sustain` | `float` | `0.0..1.0` / `1.0` | AHDSR 서스테인 레벨 |
| `releaseMs` | `float` | ms / `20.0` | AHDSR 릴리즈 시간 (Gated 모드 Note-Off 시) |
| `oneShot` | `bool` | `true` | `true`: 끝까지 재생, `false`: Note-Off 시 Release 진입 |
| `velToGain` | `float` | `0.0..1.0` / `1.0` | 벨로시티 볼륨 다이내믹 깊이 (`0.0`이면 항상 0 dB 고정) |
| `velCurve` | `float` | `-1.0..+1.0` / `0.0` | 벨로시티 커브 (`-1` 볼록/약타 부스트, `0` 자연 dB, `+1` 오목/강타 액센트) |
| `velToFilter` | `float` | `0.0..1.0` / `0.35` | 벨로시티 연동 LPF 깊이 (110 미만 약타 시 고역 부드럽게 감쇠) |
| `mute`, `solo` | `bool` | `false` | 셀 뮤트 / 솔로 |
| `mode` | `CellMode` | `Standard` / `Hybrid` | 듀얼 모드 (`Standard`는 증강 DSP 완전 바이패스) |
| `augmentProfile` | `AugmentProfile` | `Membrane`, `SnareRattler`, `Metallic`, `Rigid` | Hybrid 4계층 물리 프로필 |
| `dynamicDepth` | `float` | `0.0..1.0` / `0.5` | Hybrid 증강 매크로 깊이 (7ms 스무딩) |
| `isReversed` | `bool` | `false` | 리버스 상태 플래그 |
| `forceMono` | `bool` | `false` | 스테레오 샘플을 Pan 직전에 `0.5 * (L + R)` 센터 모노로 합산 |

### 3.3 Velocity 110 기준점 아키텍처 (`kVelocityReference = 110.0f / 127.0f`)
- **1 ~ 109 (약타 ~ 중타)**: `u = v / (110/127)` 정규화 후 `velCurve` 적용 → 최대 `-42 dB * velToGain` 지각적 로그 감쇠 + `velToFilter` TPT SVF LPF(`20 kHz → 1.2 kHz`).
- **110 (원본 기준 타격)**: 볼륨 정확히 `0 dB` (`1.0f`), LPF 완전 바이패스, Hybrid 완전 중립.
- **111 ~ 127 (강타 액센트)**:
  - **`Standard` 모드**: `0 dB` 유지 (Bit-Exact 바이패스 보장, 단 `forceMono == false` 조건).
  - **`Hybrid` 모드**: 최대 `+2.5 dB` 점진 부스트 + 4계층 물리 프로세싱(`Membrane` / `SnareRattler` / `Metallic` + CC4 연속 댐핑 / `Rigid`).
- **Anti-Machine-Gun**: 동일 셀 직전 타격과 `deltaTimeMs < 150ms` 시 1차 All-Pass 위상 분산 + 미세 틸트 지터.

### 3.4 마스터 섹션 DSP (`src/engine/MasterSection.hpp/.cpp`)
신호 흐름:
`8 Buses → (Standalone: Sum to Bus 0) → Master Gain (-60..+12 dB, 7ms 스무딩) → Soft Clipper (0-latency) → Safety Limiter (1ms Lookahead) → Meter Tap`

- **`MasterSectionParams`**: `clipperEnabled` (default `true`), `clipperDriveDb` (`-12..+12 dB`, default `0.0`), `clipperThresholdDb` (`-6..0 dBFS`, default `-1.0`), `limiterEnabled` (default `true`).
- **Soft Clipper (Stage 1, 0-latency)**: 스테레오 링크(`max(|L|, |R|)`) `fastTanh`(Padé 근사) 소프트 클리핑 + dB→선형 타겟 캐싱. OFF 시 Bit-Exact 패스스루.
- **Safety Limiter (Stage 2, 1ms Lookahead)**: 고정 `-0.3 dBFS` 천장, 2의 거듭제곱 비트마스크(`& 255`) + **O(1) 단조 덱(Monotonic Deque)** 슬라이딩 윈도우 피크 탐색, Instant Attack, 100~200ms Adaptive Auto Release, 최종 하드 가드. ON/OFF 전환 시 CLAP `clap_plugin_latency` (`latencyGet()` / `_host.latencyChanged()`) 즉시 보고. 무음 테일 종료 후에는 Master Section 전체를 **Idle Bypass**하여 유휴 CPU 소모를 제거합니다.
- **DSP/UI 핫패스 최적화 규약**: `AugmentDsp`/`Voice`의 `Metallic` CC4 필터 계수(`tan`)와 댐핑(`exp`)은 CC4 변경 시에만 갱신하며(L/R 계수 `copyCoeffsFrom` 공유), 쉬머는 2-곱셈 직교 오실레이터를 사용합니다. `Voice::renderAdd()`는 `Standard` 모드(스무더 수렴·유니티 피치) 전용 SIMD 친화 고속 루프를 분리했고, `PlatformWindow_Mac.mm`은 비가시 창 스킵 + Drawable 크기 캐싱 + 유휴 30 FPS / 조작 시 60 FPS 적응형 렌더를 적용합니다.
- **Meter Tap**: `masterSamplePeak` + **독립 스테레오 `masterSamplePeakL` / `masterSamplePeakR`**, `masterSumSquares`(300ms RMS), `masterKWeightedSumSquares`(BS.1770 High-Shelf 1681Hz +3.999dB → RLB HPF 38Hz), `busSamplePeak[8]`, `selectedCellPeak`, `clipMinGainRatio`, `limiterActive`를 `m_meterQueue`로 전송.

---

## 4. 직렬화 및 CLAP 연동 (`src/preset/`, `src/CellularPlugin.cpp`)

### 4.1 프리셋/키트 저장 포맷 (`KitSerializer`, v2 스키마)
모든 `CellParams` 필드(`ampEnvEnabled`, `forceMono`, `velToGain`, `velCurve`, `velToFilter`, `mode`, `augmentProfile`, `dynamicDepth` 포함) 및 `MasterSectionParams`는 공통 `cellParamsToJson` / `jsonToCellParams` / `masterSectionToJson`을 통해 아래 4가지 경로 전체에서 동일하게 저장/복원됩니다.

1. **폴더 참조형 (`.bkit`)**:
   - JSON 메타데이터 + `relativePath` 우선(`isSafeRelativePath`로 `../` 상위 경로 탈출 차단) / `originalPath` 폴백 로드.
   - **비파괴 `Crop` & `Reverse` 복원**: `cropStartNorm`, `cropEndNorm`, `bufferBakedInFile=false`를 JSON에 기록해, 원본 WAV 파일을 전혀 변형하지 않고도 `.bkit` 재로딩 시 RAM에서 동일한 Crop/Reverse 상태를 자동 재현합니다.
2. **폴더 수집형 (`Save Kit + Samples` / Collect & Save)**:
   - `<targetDir>/<kitName>.bkit` + `<targetDir>/Samples/` 생성 (POSIX `/` 정규화).
   - `(fileSize, CRC32, FNV-1a 64-bit)` 이중 해시 기반 중복 복사 방지, 대소문자 미구분 파일시스템 충돌 검사 및 `<stem>_01<ext>` 자동 넘버링, `ghc::filesystem::equivalent` 자기 덮어쓰기 방어.
   - `isBufferModified == true`(Crop/Reverse 적용) 셀은 32-bit float 무손실 WAV로 내보내고 `bufferBakedInFile=true`를 기록해 재로딩 시 중복 적용을 방지합니다.
3. **무압축 Monolith (`.bkitm`)**: 매직 `"C48M"` + v3 헤더(v2 하위 호환) + JSON + 32-bit float 스테레오 PCM + **후미 CRC32 무결성 체크섬** + `kMaxSampleFrames`(10분@48kHz) 과다 할당 방어.
4. **CLAP State (`clap_plugin_state`)**: `.bkitm`과 동일한 결정론적 바이너리 포맷 사용. 청크 스트림(`state-buffered-streams`) 대응 및 메인 스레드 디코딩 후 `uiToAudioQueue` 스왑 + 자동 `reclaimRetiredBuffers()`.

### 4.2 CLAP 확장 현황 (`CellularPlugin`)
- `audio-ports`: 8 스테레오 출력 (`Main` + `Bus 2..8`), 입력 0
- `note-ports`: 1 노트 입력 (`CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI`)
- `params`: `kParamMasterGain` (`0.0..2.0`, default `1.0`), `kParamHiHatOpenness` (`0.0..1.0`, default `1.0`)
- `latency`: `clap_plugin_latency` (`MasterSection::latencySamples(limiterEnabled)`)
- `tail`: `clap_plugin_tail` (`UINT32_MAX` / VST3 `kInfiniteTail` — 원샷 드럼 여음 조기 중단 방지)
- `state`: 결정론적 바이너리 저장/복원
- `gui`: macOS `CLAP_WINDOW_API_COCOA`, Windows `CLAP_WINDOW_API_WIN32`, Linux `CLAP_WINDOW_API_X11` 임베디드 창, `_host.guiRequestResize()` 연동
- `timer-support` (Linux): `clap_plugin_timer_support`로 16ms(~60Hz) 호스트 타이머를 등록하여 메인 스레드에서 `m_guiWindow->tickEmbedded()`(X11 이벤트 처리 + GLX 렌더링) 구동
- Linux 에셋 임베딩: `CELLULAR48_EMBED_ASSETS=ON`(리눅스 기본값) 시 `cmake/embed_assets.py`가 `Daum_Regular.ttf` 및 `assets/*.png`를 `build/generated/EmbeddedAssets.{hpp,cpp}`로 생성·내장하여 외부 리소스 파일 없이 단일 `cellular48.clap` / `cellular48` 바이너리로 구동 (`Theme.cpp`는 `AddFontFromMemoryTTF`, `PlatformWindow_Linux.cpp`는 `stbi_load_from_memory` 우선 로드 + 디스크 fallback)
- **샘플 단위(Sample-Accurate) 이벤트 슬라이싱 & DAW 싱크 주의사항**:
  - `CellularPlugin::process()`는 `process->in_events`의 각 이벤트가 가진 `hdr->time`(샘플 오프셋) 위치마다 오디오 블록을 분할해 `DrumEngine::process()`를 호출합니다.
  - **주의사항 (타이밍 지터 방지)**: Bitwig Studio·Cubase 등 DAW는 포커스되지 않은 백그라운드 트랙을 훨씬 큰 선행 버퍼(예: 2048~4096샘플)로 처리합니다. 만약 `hdr->time`을 무시하고 블록 시작(샘플 0)에서 모든 노트를 일괄 처리하면 포커스를 다른 트랙으로 옮겼을 때 박자가 절뚝거리며 흔들리는 문제가 발생하므로, 오디오 `process()` 루프 수정 시 반드시 **샘플 오프셋 슬라이싱을 유지**해야 합니다.
- **Cubase ASIO-Guard & VST3 라이프사이클 주의사항**:
  - Cubase는 트랙 포커스를 빠르게 이동할 때 ASIO-Guard ↔ 실시간 버퍼 전환 과정에서 VST3 `setProcessing(false) → setProcessing(true)` 및 `setActive(false) → setActive(true)`를 실시간으로 호출합니다.
  - **주의사항 (보이스 끊김 방지)**:
    1. `third_party/clap-wrapper/src/wrapasvst3.cpp`의 `ClapAsVst3::setProcessing(false)`에서 `_plugin->reset()`을 호출하면 트랙 전환마다 울리고 있던 드럼 보이스가 즉시 잘리므로 **절대 `_plugin->reset()`을 복원하지 않습니다** (업스트림 `clap-wrapper` 업데이트 시 반드시 재확인).
    2. `CellularPlugin::activate()` / `deactivate()`는 샘플레이트가 동일할 때 `m_engine.prepare()`/`reset()`으로 보이스를 날리지 않고 유지하며, `ensureScratchCapacity(maxFrameCount)`로 대형 ASIO-Guard 버퍼에 대응합니다. (명시적 CLAP `reset()`은 `m_engine.reset()`을 유지해 CLAP 규격 준수)
    3. `CellularPlugin::process()`는 보이스가 끝난 직후에도 `m_engine.hasMasterTail()`(1ms 리미터 룩어헤드 꼬리)이 남아있으면 `CLAP_PROCESS_CONTINUE`를 유지합니다.

---

## 5. 하드웨어 UI 디자인 명세 (`src/platform/`, `src/ui/`, `src/standalone/`)

### 5.1 창 크기 및 고정 레이아웃 (`MainEditor`, `PlatformWindow_Mac.mm`)
- **고정 섀시 크기**: Standalone 창은 리사이즈 불가 고정 크기(`NSWindowStyleMaskResizable` 제거, `setContentMinSize` == `setContentMaxSize`), 사방 `1px` 외곽 섀시 프레임으로 마감.
  - 기본 크기: **`840 × 608`**
  - `[Finder]` 열림 시: **`1070 × 608`** (`kFinderWidth = 230px` 확장)
- **수직 레이아웃 스택 (총 608px, 하단 잘림 0px)**:
  1. **TopBar (`32px`, `y = 1px`)**: 브러시드 메탈 헤더. `CELLULAR48` 로고 + `File`(Load/Recent/Save `.bkit`/Collect & Save/Save `.bkitm`), `Recent`, `Finder`, `CC4` 슬라이더, Standalone `Audio/MIDI`, 상태 메시지. 모든 버튼 높이 `20px`, 동일 기준선(`y = 6px`) 세로 중앙 정렬.
  2. **12×4 패드 매트릭스 웰 (`230px`)**: `816px` 폭(`18px` `A~D` 행 라벨 + `12 × 62px` 패드 + `11 × 4px` 갭 + `10px` 패딩), 상단 `1~12` 열 번호 세로 중앙 정렬.
  3. **중단 스트립 (`94px`)**:
     - 좌측(`586px`): 오목한 다크 파형 디스플레이 (`WaveformView`)
     - 우측(`224px`, 6px 갭): 베벨 퀵 셀 컨트롤 (`TUNE` / `PAN` Tiny 노브 + `Rev` / `Mono` 버튼 + `1-Shot` 체크박스 + MIDI Key Note 입력 + 우측 수직 메탈릭 `LEVEL` 페이더)
  4. **하단 모듈 베이 (`194px`) — 좌측 2/3(`540px`) + 우측 1/3(`270px`)**:
     - **좌측 2/3 (`Main` 탭)**: 3개 베벨 메탈 모듈 (`4px` 간격)
       - `VOLUME ENVELOPE` (`210px`): 헤더 우측 `ON`/`OFF` 버튼(기본 OFF) + 5개 Tiny 원형 노브 (1행 `ATTACK`/`HOLD`/`DECAY`, 2행 `SUSTAIN`/`RELEASE`)
       - `VELOCITY` (`166px`): `TO VOL` / `TO LPF` (Small) + `CURVE` (Tiny) + `"Ref Vel 110 = 0 dB"`
       - `ENGINE` (`156px`): `[Standard | Hybrid]` 세그먼트 토글 + Profile 콤보 + `DEPTH` (Small) + 셀/버스/초크 요약
     - **좌측 2/3 (`Editor` 탭)**: `540 × 194px` `SAMPLE EDITOR & TRIM` 확대 모듈 — 확대 파형 뷰(`108px`) + 정밀 `TRIM START`/`TRIM END` 커스텀 슬라이더 + `Bus 1~8` / `Choke Off~8` 풀다운 콤보.
     - **우측 1/3 (`MASTER`, `270px`, 상시 표시)**:
       - 좌측: `MASTER`(Small) / `DRIVE`(Tiny) / `THRESH`(Tiny) 노브 + SSL 스타일 `CLIP`/`LIMIT` 푸시 버튼 & 원형 LED + 모노스페이스 `Pk / Hd(클릭 리셋) / GR` & `LU(M/S 클릭 리셋) / Cr` 리드아웃 + 하단 초소형 Bus `1~8` LED 스트립.
       - 우측: **SSL E-Channel 스타일 16-세그먼트 스테레오 `L / R` LED 피크 미터** + 좌측 dB 눈금(`0 / 5 / 12 / 20 / 34 / 45`) + 3초 피크 홀드.
  5. **최하단 탭 바 (`20px`)**: Battery 4 스타일 `[ Main ] [ Editor ]` 전환 탭.

### 5.2 컬러 · 질감 · 타이포그래피 시스템 (`Theme`, `PlatformWindow_Mac.mm`)
- **재질감**:
  - 섀시 배경: 수직 건메탈 그라데이션(`#2D2D33` → `#19191D`) + **256×256 프로시저럴 가로 브러시드 메탈 텍스처** (Metal/OpenGL 공통 256×256 쿼드 타일링으로 샘플러 클램프 의존성 제거).
  - 모듈 카드 (`drawBeveledModule`): 수직 메탈 그라데이션(`#36363D` → `#222227`) + 20px 헤더 스트립 + 상단/좌측 `1px` 하이라이트 + 외곽 `1px` 음각 홈(`#0A0A0C`).
  - 메뉴 버튼 & 풀다운 콤보 통일 색상: 배경보다 12~15% 어두운 다크 건메탈(`#1E1E23`, 호버 `#2B2B31`, 클릭 `#19191D`).
  - 메인 포인트 컬러: **소프트 살구색 `#FFA25E`** (밝은 `#FFB87A`, 어두운 `#D98A4A`).
- **타이포그래피 (`ThemeFonts`, 인스턴스별 `ImGuiContext` 격리)**:
  - `body` (`13.0px`), `title` (`15.5px`), `caption` (`11.5px`), `knobLabel` (`10.5px`): macOS 내장 **`DIN Alternate Bold.ttf`** (하드웨어 실크스크린 볼드체; `body`에는 `Daum_Regular.ttf` 한글 머지).
  - `finder` (`12.5px`): 번들 **`Daum_Regular.ttf`** (Sample Finder 전용, 한글 완비).
  - `mono` (`10.8px`), `knobValue` (`10.2px`): `SFNSMono.ttf` / `Menlo.ttc` (미터·노브 수치).
  - **macOS 한글 파일명 정규화**: `SampleFinder.cpp`의 `normalizeHangulNfdToNfc()`가 APFS/HFS+ UTF-8 NFD 자소 분리 문자열을 NFC 완성형으로 조합해 `??` 깨짐을 방지합니다.

### 5.3 커스텀 하드웨어 위젯 명세 (`HardwareWidgets.hpp/.cpp`, `WaveformView.cpp`)
1. **드럼 패드 (`drumPad`, `62 × 48 px`, `4px` 갭, 라운딩 `4.5px`)**:
   - 다크 브러시드 메탈 패드 웰(`#1E1E23` → `#151519`, 상단 6px 음각 그림자) 위에 개별 `1px` 음각 소켓 + **2단계 소프트 드롭섀도우(`+1.5px`, `+2.5px`)**로 입체 부상.
   - 클릭 홀드 시 키캡 `+1px` 하향 변위 + 내부 음각 그림자.
   - 스모크 그래파이트 실리콘 표면: 로드 셀(`#373740`→`#26262D`) vs 빈 셀(`#26262C`→`#1D1D22`), 트리거 시 120ms Ease-Out 살구색 발광, 우측 `3.5px` 실시간 피크 레벨 미터.
   - 좌하단 **글자 없는 둥근 LED 인디케이터 4개 (`6.5 × 7.5 px`)**:
     1. **빨강** = Mute (직접 클릭 토글)
     2. **노랑** = Solo (직접 클릭 토글)
     3. **살구 주황 `#FFA25E`** = Hybrid 모드 (직접 클릭 토글)
     4. **초록** = 보조 버스 출력(Bus 2~8일 때만 점등 + 우측에 버스 번호 `2~8` 표시)
     - 점등 시 부드러운 다크 차콜 테두리(`#141418`), 꺼진 로드 셀은 은은한 림, 꺼진 빈 셀은 내부 채움 없이 패드 배경색과 동일하게 처리.
2. **매트 블랙 원형 노브 (`knob`, `Tiny 30 / Small 34 / Medium 42 / Large 52`)**:
   - **7-레이어 고정 스택** (빛/그림자는 회전 고정, 인디케이터만 회전):
     - Layer 0: `+2.5px` 하단 4겹 소프트 바깥 그림자 (Alpha `0.36`, 드래그 `0.25`, 비활성 `0.20`)
     - Layer 1: 원형 수직 그라데이션(`#3A3A40` → `#242428`, 호버/드래그/비활성 4상태) + Large 전용 미세 널링
     - Layer 2: **11시 대각선(`-0.36R, -0.40R`, `-25°`) 2/3 폭(`0.67R`) 스페큘러 타원 3겹** — 노브 경계(`radius - 0.8px`) 안쪽으로 수학적 클리핑, Alpha `<= 0.105` 엄격 제한
     - Layer 3: 5~7시 하단 호 `1px` 림 라이트 (`#FFFFFF` Alpha `0.07`)
     - Layer 4: 드래그 중에만 상단 `1px` 안쪽 그림자 (`#000000` Alpha `0.30`)
     - Layer 5: 바깥 링(`radius + 3px`) `-135°~+135°` 270° 값 아크 (`#FFA25E`, 비활성 시 그레이만)
     - Layer 6: **중앙 점 없이** 테두리 근처 짧은 포인터 눈금(`0.46R ~ 0.88R`, 드래그 및 값 변경 직후 150ms 주황 플래시)
   - 하단 `4.5px` 여백 + `knobLabel`/`knobValue` 표시. 수직 드래그 + `Shift` 10배 미세조정 + 휠/`Shift+휠` + 더블클릭/`Option+Click` 리셋.
3. **SSL 스타일 하드웨어 버튼 (`hardwareToggleButton`)**: 입체 베벨 푸시 캡 + 우측 음각 원형 LED (`CLIP`, `LIMIT`).
4. **파형 뷰 (`WaveformView`)**:
   - 캔버스 좌우 `7px` 인셋으로 `0%`/`100%`에서도 Start/End 선이 테두리에 붙지 않음. 상단 삼각형 드래그 탭 + `14px` 히트 반경 + `ResizeEW` 커서 + `m_draggingCanvasId`로 중단/하단 파형 드래그 격리.
   - 헤더에 **가로·세로 양방향 드래그 미니 노브 (`S:` / `E:`)** 배치 (`Shift` 미세조정, 휠, 더블/`Option+Click` 리셋).
   - `ampEnvEnabled == true`일 때 트리밍 구간 위에 실시간 **AHDSR 엔벨로프 커브(지수 감쇠 + 반투명 채움 + 변곡점 노드)** 오버레이.

### 5.4 인터랙션 · 단축키 · 통합 설정 (`UserPrefs`: `cellular48_config.json`)
- **패드 드래그 앤 드롭 (`"CELLULAR48_PAD_INDEX"`)**: 기본 `Move`, macOS `Option+Drag` / Win·Linux `Ctrl+Drag` `Copy`, 공통 `Shift+Drag` `Swap`. 점유 셀 Move/Copy 시 `ConfirmCellReplace` 모달. `SampleFinder` (`"CELLULAR48_SAMPLE_PATH"`) 및 OS 파일 드롭 지원.
- **우클릭 컨텍스트 메뉴**: `Load Sample...`, `Load Recent >` (최대 10개 LRU), `Unload Sample`, `Reset Cell`, `Copy/Paste Cell`, `Swap With...`, `Output Bus (1~8)`, `Choke Group (Off/1~8)`, `Reveal in OS Explorer`.
- **키보드 단축키**: `Space`(선택 셀 오디션), `방향키`(패드 이동), `M`(Mute), `S`(Solo), `H`(Standard/Hybrid 토글), `F`(Finder 토글), `Backspace`/`Delete`(Unload Sample).
- **통합 설정 (`cellular48_config.json`)**: 실행 파일/번들 폴더에 `favorites`, `auditionVolume`, `lastOpenDir`, `lastSaveDir`, `recentSamples`(최대 10), `recentKits`(최대 10, 창 내 `Recent Kits` 플로팅 창) 저장. Standalone 오디오/MIDI 설정은 `~/.cellular48/standalone_config.json`.

---

## 6. 자동 테스트 현황 (`tests/test_engine.cpp`)

`./build/cellular48_tests`에서 매 빌드마다 아래 전체 항목을 헤드리스로 자동 검증합니다:
- `SampleLoader`: Crop/Reverse, 역전 경계 방어, 32-bit float WAV 라운드트립
- `DspUtils`: `ScopedNoDenormals`, `< 1e-20f` 클램핑, 극단적 `TptSvf`(`20kHz, Q=10`) 안정성, `OnePoleSmoother` 단조 수렴
- `AugmentDsp`: 4계층 프로필(`Membrane`, `SnareRattler`, `Metallic`, `Rigid`) 및 연타 Anti-Machine-Gun
- `DrumEngine` / `Voice`: `Standard` 모드 Bit-Exact (`diff == 0.0f`), 1:N 레이어링 + 멀티버스 분리, Choke 2ms 페이드아웃, `Metallic` CC4 응답, `forceMono` 하드-레프트 스테레오 모노 서밍(`L==R==0.5`), `ampEnvEnabled` 기본 OFF 및 바이패스
- 메모리 & 스레드 안전성: Unload 2ms 페이드아웃 및 `audioToUiReclaimQueue` 1회 반환, 큐 오버플로우 논블로킹 보류/재전송, 다중 스레드 MPSC 동시 프로듀서 스트레스, Copy/Move/Swap 이중 해제 방어
- `MasterSection` / `MasterPanel`: Clipper OFF Bit-Exact & ON 클램핑, Limiter `-0.3 dBFS` 하드 천장 & 1ms 레이턴시, BS.1770 K-Weighting + Drum LUFS(400ms/1s, 2초 자동 홀드), Peak Hold(3초), 48셀 동시 연타 스트레스
- `KitSerializer`: `.bkit` / `Collect & Save` / `.bkitm`(v3 CRC32 변조 차단) / CLAP State 라운드트립, 일반 `.bkit` 비파괴 Crop+Reverse+`ampEnvEnabled`+`forceMono` 복원(원본 WAV 무변형 확인), 경로 탈출(`../`) 차단, 대소문자 미구분 동명 충돌, v1 폴백 및 유실 파일 방어
- UI 로직: 다중 `ImGuiContext` 격리 + 1x/2x DPI `ImFontAtlas::Build()` 크래시 검증, 드래그 앤 드롭 상태 머신, `SampleFinder` 스캔/오디션/`UserPrefs` LRU 10개, `WaveformView` 좌표/Crop, 고정 창 크기(`840×608` / `1070×608`), 휠/리셋 헬퍼, MIDI 110 기준점 커브/LPF

---

## 7. 추후 확장 포인트 (로드맵 메모)

1. **엔진 확장 후보**: 셀별 독립 수동 필터(LPF/HPF Cutoff/Res), 셀별 파라미터의 CLAP DAW 오토메이션 노출, MIDI Learn, 팩토리 기본 드럼 키트 번들.
2. **스킨 확장**: `PlatformWindow::getPadTexture()` 및 `assets/` 파이프라인을 활용한 외부 PNG 스킨 로더.
3. **2차 플랫폼 포팅**: `PlatformWindow_Win.cpp` (Win32/WGL), `MidiInput_Win.cpp` (WinMM) 고도화 및 Linux Wayland 네이티브/실 DAW 검증 (`PlatformWindow_Linux.cpp` X11/GLX·스킨·XDND·`timer-support` 및 `MidiInput_Linux.cpp` 조건부 ALSA 구현 완료).
4. **배포 포맷 확장**: `clap-wrapper` 기반 VST3 / AU 빌드 및 macOS Universal Binary (`x86_64;arm64`).
