# SPEC.md — Cellular48 v2.2 (통합 최종 명세서)
**Cross-Platform CLAP & Standalone Hybrid Drum Sampler**

---

## 1. 프로젝트 개요 및 기술 스택 (Project Overview & Tech Stack)

- **프로젝트명**: `Cellular48` (참고 모델: NI Battery 4 워크플로우 + 4계층 물리 거동 샘플 증강 엔진)
  - **공통 코어 라이브러리**: `cellular48_core` (정적 라이브러리 — CLAP, Standalone, 추후 `clap-wrapper` 기반 VST3/AU가 공유)
  - **macOS 출력**: `Cellular48.clap` (Bundle: `Contents/MacOS/Cellular48` + `Info.plist`) 및 `Cellular48.app` (Standalone 실행 앱)
  - **Linux / Windows 출력**: `cellular48.clap` 및 `cellular48` / `Cellular48.exe` (Standalone)
- **CLAP Plugin ID**: `com.seokju.cellular48`
- **개발 환경 및 플랫폼 우선순위**:
  - **1차 개발 및 검증 환경**: **macOS 12 Monterey** (Antigravity IDE), Apple Clang
  - **macOS 최소 실행 호환성**: **macOS 10.13 High Sierra** (`CMAKE_OSX_DEPLOYMENT_TARGET=10.13` 고정)
  - **macOS 아키텍처 옵션**: `CELLULAR48_OSX_ARCH` CMake 변수로 제어 (기본값 `"x86_64"`, 옵션 `"arm64"` 또는 `"x86_64;arm64"` Universal Binary)
  - **2차 포팅 대상**:
    - **Linux x86_64**: X11 / Xwayland 호환 (`CLAP_WINDOW_API_X11`, 전역 에러 핸들러 격리 및 `set_scale()` HiDPI 대응)
    - **Windows x64**: Windows 10+, Win32 / WGL OpenGL 3.3+
- **그래픽 백엔드 전략 (Dear ImGui v1.90+ 기반)**:
  - **macOS**: 런타임에 `MTLCreateSystemDefaultDevice()`를 검사하여 Metal 지원 GPU가 있으면 **Metal (`CAMetalLayer` + `imgui_impl_metal.mm`)**로 렌더링하고, 구형 macOS나 비-Metal GPU 환경에서는 **OpenGL 3.2 Core (`NSOpenGLContext` + `imgui_impl_opengl3.cpp`, `-DGL_SILENCE_DEPRECATION`)**로 자동 폴백한다.
  - **Linux / Windows**: **OpenGL 3.3 (`imgui_impl_opengl3.cpp`)** 사용.
- **개발 언어 및 빌드 시스템**:
  - **C++17** (`-std=c++17`)
  - **CMake 3.20+** (`BUILD_TESTING=ON` 시 헤드리스 단위 테스트 `cellular48_tests` 빌드, `BUILD_STANDALONE=ON` 시 단독 실행 앱 빌드)
- **핵심 의존성 (최소화 & Single-Header 중심)**:
  - **CLAP SDK**: `clap` (C ABI v1.2.x) + `clap-helpers` (C++ 래퍼)
  - **파일시스템 호환**: `ghc::filesystem` (`gulrak/filesystem` v1.5.14+ single-header) — **macOS 10.13/10.14 환경에서 `std::filesystem` 런타임 미지원 링크 에러 방어를 위해 전 코드베이스에서 `ghc::filesystem`만 사용**
  - **GUI 프레임워크**: `Dear ImGui` (v1.90+, Docking/Viewport 비활성, Metal + OpenGL3 백엔드)
  - **오디오 파일 디코더**: `dr_wav.h`, `dr_flac.h` (single-header, 무손실 WAV/FLAC 로딩)
  - **Standalone 오디오 I/O**: `miniaudio.h` (single-header — macOS CoreAudio, Linux ALSA/Pulse/JACK, Windows WASAPI 장치 선택 및 실시간 스트림)
  - **JSON 직렬화**: `nlohmann/json` (v3.11+, single-header `json.hpp`)
  - **이미지 로더**: `stb_image.h` (추후 커스텀 스킨 텍스처 로딩용)

### 1.1 핵심 설계 원칙 (Core Design Principles)

1. **Zero-Allocation Real-Time Audio Thread**: `process()` 오디오 콜백 내부에서 `new`, `malloc`, `std::mutex`, 파일 I/O, 시스템 콜을 전면 금지한다. 샘플 교체 및 UI/MIDI→오디오 명령은 전용 Lock-free SPSC RingBuffer 또는 `std::atomic`으로만 전달한다.
2. **12 × 4 (48셀) 고정 매트릭스 & 1:N 레이어링**: 각 셀은 독립적인 `triggerNote`(MIDI 0~127)와 `outputBus`(0~7, 총 8 스테레오 버스)를 가지며 동일 노트로 다중 셀 동시 트리거를 지원한다.
3. **듀얼 모드(Dual-Mode) 샘플 증강 아키텍처**:
   - `Standard Mode`: 증강 DSP 완전 바이패스(추가 CPU 부하 0, 원샷 순수 재생).
   - `Hybrid Mode`: 기존 드럼 샘플의 어쿠스틱 바디는 유지하면서 **4가지 타악기 물리 계층 프로필(Membrane, SnareRattler, Metallic, Rigid)**, **단일 `dynamicDepth` 매크로**, **연타 감지(Anti-Machine-Gun)**, **하이햇 MIDI CC4 연속 초크**를 실시간 0-레이턴시 시간 영역 DSP로 덧입힌다.
4. **코어/플랫폼 엄격 격리**: `src/engine/` 및 `src/preset/` 내부에는 OS 전용 헤더(`<Cocoa/...>`, `<Metal/...>`, `<X11/...>`, `<windows.h>`) `#include`를 전면 금지한다.

---

## 2. 디렉토리 및 파일 구조 트리 (Directory & File Structure)

```text
Cellular48/
├── CMakeLists.txt                     # C++17, macOS 10.13 타겟, x86_64/arm64 옵션, cellular48_core, CLAP + Standalone + Tests
├── SPEC.md                            # 본 통합 설계 명세서
├── ROADMAP.md                         # 단계별 구현 및 자동/수동 검증 방침
├── third_party/                       # 외부 헤더 및 SDK (로컬 벤더링 또는 FetchContent)
│   ├── clap/                          # clap/clap.h 및 clap-helpers
│   ├── ghc/                           # filesystem.hpp (macOS 10.13/10.14 호환용)
│   ├── imgui/                         # imgui.h, imgui_draw.cpp, imgui_impl_metal.mm, imgui_impl_opengl3.cpp
│   ├── dr_libs/                       # dr_wav.h, dr_flac.h
│   ├── miniaudio/                     # miniaudio.h (Standalone 오디오 장치 I/O 전용)
│   ├── nlohmann/                      # json.hpp
│   └── stb/                           # stb_image.h
├── src/
│   ├── plugin_entry.cpp               # clap_entry 심볼 익스포트 및 팩토리 등록
│   ├── CellularPlugin.hpp             # clap::helpers::Plugin 상속 메인 플러그인 클래스
│   ├── CellularPlugin.cpp             # CLAP 라이프사이클, 8 스테레오 버스, 파라미터, MIDI/CC4, State 연동
│   ├── engine/                        # [100% Pure C++17 크로스 플랫폼 오디오 코어]
│   │   ├── SpscQueue.hpp              # Lock-free Single-Producer Single-Consumer 링버퍼
│   │   ├── SampleBuffer.hpp           # 불변(Immutable) 32-bit float 오디오 버퍼 구조
│   │   ├── SampleLoader.hpp/.cpp      # WAV/FLAC 디코딩, 리버스, 파괴적 Crop 처리
│   │   ├── DspUtils.hpp               # 4점 Cubic 보간, TPT SVF(LPF/HPF/Peak), Tilt EQ, 1차 All-Pass, 비대칭 tanh, Fast PRNG
│   │   ├── AugmentDsp.hpp/.cpp        # 4계층 샘플 증강 DSP (Pitch Glide, Saturation, Wire Exciter, Shimmer, Anti-MG)
│   │   ├── Voice.hpp/.cpp             # 단일 보이스 재생기, AHDSR, Dual-Mode 라우터, Choke 2ms 페이드
│   │   └── DrumEngine.hpp/.cpp        # 48셀 관리, 보이스 풀(64동시발음), 연타 Δt 추적, CC4 처리, 8버스 믹싱, 오디션
│   ├── preset/                        # [100% Pure C++17 직렬화 코어]
│   │   └── KitSerializer.hpp/.cpp     # 폴더 참조형(.bkit), 폴더 수집형(Collect & Save), 무압축 Monolith(.bkitm) 저장/로드 (v2 스키마)
│   ├── platform/                      # [OS별 창 핸들 및 그래픽 컨텍스트 격리 계층]
│   │   ├── PlatformWindow.hpp         # Embedded(자식 창) + Floating(독립 창) + HiDPI 스케일 + OS 파일 탐색기 연동 추상 인터페이스
│   │   ├── PlatformWindow_Mac.mm      # [1차 구현] Cocoa NSView/NSWindow + Metal 우선 & OpenGL 3.2 Core 폴백
│   │   ├── PlatformWindow_Linux.cpp   # [2차 포팅] X11/Xwayland + GLX/OpenGL3 (에러 핸들러 격리)
│   │   └── PlatformWindow_Win.cpp     # [2차 포팅] Win32 HWND + WGL OpenGL3
│   ├── ui/                            # [Dear ImGui 기반 크로스 플랫폼 UI (렌더링 백엔드 독립)]
│   │   ├── Theme.hpp/.cpp             # 컬러/폰트/DPI 스케일/스킨 추상화
│   │   ├── MainEditor.hpp/.cpp        # 12×4 패드 매트릭스, 우클릭 컨텍스트 메뉴, 드래그 앤 드롭, Standard/Hybrid 토글, 프로필 & DynamicDepth 노브, Standalone 툴바
│   │   ├── WaveformView.hpp/.cpp      # 스테레오 파형 뷰, Start/End/Crop 트림 UI
│   │   └── SampleFinder.hpp/.cpp      # 접이식 내장 샘플 브라우저 (ghc::filesystem 기반, 즉시 오디션,폴더 찾기와 즐겨찾기 폴더 등록, 파인더내 샘플 볼륨 조절가능)
│   └── standalone/                    # [단독 실행(Standalone) 호스트 계층]
│       ├── AudioMidiHost.hpp/.cpp     # miniaudio 기반 오디오 장치/버퍼 제어 + OS별 MIDI 입력 열거 및 콜백
│       ├── MidiInput_Mac.mm           # [1차 구현] CoreMIDI 입력 포트 열거 및 수신
│       ├── MidiInput_Linux.cpp        # [2차 포팅] ALSA Sequencer 입력
│       ├── MidiInput_Win.cpp          # [2차 포팅] WinMM MIDI 입력
│       └── StandaloneMain.cpp         # 독립 창 실행 루프, Audio/MIDI 설정 JSON 저장/복원
└── tests/
    └── test_engine.cpp                # 헤드리스 CLI 자동 검증 테스트 (DSP 안정성, 증강 엔진, 멀티버스, 직렬화)
```

---

## 3. 실시간 오디오 안전성 및 메모리 수명 주기 (Real-Time Audio Safety & Memory Lifecycle)

### 3.1 다중 SPSC 큐 분리 규약 (Strict Single-Producer SPSC Isolation)

`SpscQueue<T, Capacity>`는 단일 생산자(Single-Producer)·단일 소비자(Single-Consumer) 전제에서만 Lock-free 안전성이 보장된다. 따라서 서로 다른 쓰기 스레드가 하나의 큐를 공유하는 것을 금지하며, `DrumEngine`은 아래 3개의 전용 큐를 분리 소유한다.

| 큐 이름 | Producer 스레드 | Consumer 스레드 | 전달 데이터 |
| :--- | :--- | :--- | :--- |
| `uiToAudioQueue` | Main / GUI 스레드 | Audio 스레드 | 샘플 교체 포인터(`SwapSampleCmd`), 오디션 트리거, 패드 클릭, 파라미터 스냅샷 |
| `midiToAudioQueue` | Standalone CoreMIDI / ALSA / WinMM 스레드 | Audio 스레드 | 실시간 MIDI Note On/Off, CC4(하이햇 페달) 이벤트 *(CLAP 모드에서는 호스트 `clap_input_events`를 직접 소비하므로 미사용)* |
| `audioToUiReclaimQueue` | Audio 스레드 | Main / GUI 스레드 (또는 전용 GC 타이머) | 재생이 완전히 종료되어 해제가 안전한 구형 `SampleBuffer*` 포인터 |

- **오버플로우 정책**: 큐가 가득 찬 경우 오디오 스레드는 절대 블로킹(대기)하지 않는다. `uiToAudioQueue`는 UI 측에서 다음 프레임에 재시도하고, `audioToUiReclaimQueue`가 가득 찬 경우 오디오 스레드는 해당 포인터를 내부 보류 슬롯에 유지했다가 다음 `process()` 사이클에서 재전송한다.
- **CLAP State 로드 동기화**: `clap_plugin_state::load`는 호스트의 메인 스레드에서 호출된다. 로드 시 신규 `SampleBuffer` 디코딩은 반드시 메인 스레드에서 완료한 뒤, `uiToAudioQueue`를 통해 원자적 스왑 명령으로 오디오 스레드에 전달한다.

### 3.2 Audio → UI 메모리 반환 큐 (Reclaim Queue)

오디오 스레드에서 `std::shared_ptr`의 참조 카운트가 `0`이 되어 `delete`가 실행되는 상황(Deallocation Hazard)을 원천 차단하기 위해, `DrumEngine` 내부에서는 `SampleBuffer`를 원시 포인터(`const SampleBuffer*`)로만 취급하고 소유권 회수는 아래 4단계 프로토콜을 따른다.

1. **생성 (Main/Loader Thread)**: 새 WAV/FLAC 파일을 디코딩해 불변(Immutable) `SampleBuffer`를 힙에 할당하고, `SwapSampleCmd{ cellIndex, newBufferPtr }`를 `uiToAudioQueue`에 삽입한다.
2. **스왑 (Audio Thread)**: `process()` 시작 시 큐를 비우며 `cells[cellIndex].activeBuffer`를 `newBufferPtr`로 교체한다. 기존 `oldBufferPtr`는 즉시 반환하지 않고 `retiredBuffers` 고정 크기 배열에 등록한다.
3. **보이스 드레인 확인 (Audio Thread)**: 현재 활성화된 64개 보이스(`Voice`) 중 `oldBufferPtr`를 참조 중인 보이스가 없는지 검사한다. (또는 교체 시 해당 셀의 기존 보이스에 2ms 안티클릭 페이드아웃을 걸고, 모든 참조 보이스가 `Idle` 상태가 된 시점에 안전 판정한다.)
4. **반환 및 해제 (Audio → Main Thread)**: 참조 보이스가 `0`이 된 `oldBufferPtr`만 `audioToUiReclaimQueue`에 push한다. Main 스레드는 UI 렌더 루프(또는 50ms 주기 타이머)에서 `audioToUiReclaimQueue`를 비우며 `delete oldBufferPtr`를 실행한다. 플러그인 파괴(`~DrumEngine`) 시에는 오디오 스트림 정지 후 잔여 포인터를 일괄 해제한다.

### 3.3 수치 안정성, 파라미터 스무딩 및 바이패스 검증 조건

- **Denormal(비정규화 부동소수점) 방어**: `DrumEngine::process()` 진입 시 RAII 스코프 가드(`ScopedNoDenormals`)를 사용해 x86_64에서는 SSE MXCSR의 FTZ/DAZ 비트를, arm64에서는 FPCR의 FZ 비트를 활성화하고 함수 종료 시 원래 레지스터 상태를 복원한다. SVF 필터와 1차 All-Pass 상태 변수에도 `1e-20f` 미만 값 클램핑을 병행한다.
- **파라미터 스무딩 (Zipper Noise 방지)**: `dynamicDepth`, MIDI CC4 하이햇 개폐량, 셀 볼륨/팬, 필터 컷오프 등 연속 파라미터는 오디오 스레드 내부에서 1차 지수 스무딩(시정수 `5ms ~ 10ms`)을 적용한다.
- **`Standard` 모드 비트 단위 일치(Bit-Exact) 테스트 전제**: `tests/test_engine.cpp`의 `Standard` 바이패스 검증은 다음 조건에서 출력 샘플과 원본 PCM의 비트 단위 일치(`memcmp` 또는 `diff == 0.0f`)를 보장해야 한다:
  - 엔진 샘플레이트 == 원본 `SampleBuffer` 샘플레이트 (리샘플링 비활성)
  - 셀 게인 `1.0f` (0 dB), 센터 팬(Linear Gain `1.0f / 1.0f`), 트림 미적용(`startNorm == 0.0f`, `endNorm == 1.0f`), AHDSR 어택 `0ms` 및 서스테인 `1.0f`

---

## 4. 다중 인스턴스 UI 컨텍스트 격리 (Multi-Instance GUI Context Isolation)

### 4.1 인스턴스별 Dear ImGui 컨텍스트 소유 및 RAII 스코프 가드

DAW에서 `Cellular48` 플러그인을 다수 트랙에 동시 로드할 때 전역 `ImGuiContext` 충돌을 방지하기 위해 다음 규칙을 강제한다.

- **전용 컨텍스트 소유**: 각 `PlatformWindow` 인스턴스는 생성 시 `ImGui::CreateContext()`로 독립된 `ImGuiContext* m_imguiCtx`를 생성하고, 파괴 시 `ImGui::DestroyContext(m_imguiCtx)`로 해제한다. 전역 정적 컨텍스트나 폰트 아틀라스 공유를 금지한다.
- **RAII 스코프 가드 의무화**: 아래 모든 진입점의 최상단에 `ScopedImGuiContext guard(m_imguiCtx)`를 배치해 진입 시 `ImGui::SetCurrentContext(m_imguiCtx)`를 호출하고, 스코프 이탈 시 이전 컨텍스트(`prevCtx`)로 복원한다.
  - 프레임 렌더링 콜백 (`renderFrame()`)
  - OS 마우스·키보드·스크롤·드래그 앤 드롭 이벤트 핸들러
  - 창 리사이즈(`set_size`) 및 DPI 스케일 변경(`set_scale`) 콜백
  - 초기화(`init`) 및 종료(`shutdown`) 루틴

```cpp
struct ScopedImGuiContext {
    ImGuiContext* prev;
    explicit ScopedImGuiContext(ImGuiContext* target) noexcept
        : prev(ImGui::GetCurrentContext()) {
        ImGui::SetCurrentContext(target);
    }
    ~ScopedImGuiContext() noexcept {
        ImGui::SetCurrentContext(prev);
    }
};
```

---

## 5. 프리셋 및 키트 직렬화 규격 (Preset & Kit Serialization)

### 5.1 지원 포맷 개요 (`KitSerializer`, v2 스키마)

`KitSerializer`는 `nlohmann/json`과 `ghc::filesystem`을 기반으로 아래 3가지 키트 저장/로드 방식을 지원한다.

- **폴더 참조형 (`.bkit`)**: 외부 오디오 파일 경로를 참조하는 경량 JSON 프리셋
- **폴더 수집형 (`Save Kit + Samples` / Collect & Save)**: `.bkit`과 사용된 모든 샘플을 지정 폴더 내 `Samples/`로 수집해 이식성을 보장하는 모드
- **무압축 Monolith (`.bkitm`)**: 프리셋 메타데이터와 모든 오디오 샘플을 단일 파일로 패키징하는 모드

### 5.2 폴더 수집형 저장 (`Save Kit + Samples` / Collect & Save)

외부 경로 참조로 인한 샘플 유실을 방지하기 위해 `KitSerializer`는 사용자가 지정한 대상 폴더에 `.bkit` 파일과 사용된 모든 오디오 샘플을 함께 모으는 **Collect & Save** 모드를 지원한다.

- **디렉토리 레이아웃**: 대상 폴더 내부에 `<KitName>.bkit`과 하위 폴더 `Samples/`를 생성한다 (`ghc::filesystem` 사용).
- **경로 기록 및 로드 우선순위**:
  1. 각 셀의 JSON 항목은 `relativePath` (예: `"Samples/Kick_01.wav"`)와 보조용 `originalPath`를 함께 기록한다.
  2. 로드 시 `.bkit` 파일이 위치한 부모 디렉토리 기준 `relativePath`를 **최우선**으로 탐색하고, 파일이 없을 때만 `originalPath`로 폴백한다.
  3. 경로 구분자는 크로스 플랫폼 호환을 위해 JSON 내부에서 항상 POSIX 슬래시(`/`)로 정규화한다.
- **파일 수집 규칙**:
  - **중복 방지**: 동일 원본 경로 또는 동일 파일 내용(크기 + CRC32 일치)을 참조하는 다중 셀은 `Samples/`에 단일 파일로 1회만 복사한다.
  - **동명 충돌 해결**: 서로 다른 파일이 동일한 파일명을 가질 경우 `<stem>_01<ext>`, `<stem>_02<ext>` 형식으로 자동 변경해 덮어쓰기를 방지한다.
  - **편집된 버퍼 내보내기**: 메모리에서 파괴적 `Crop` 또는 `Reverse`가 수행된 셀(`isBufferModified == true`)은 원본 복사 대신 현재 `SampleBuffer`를 무손실 WAV(32-bit float)로 `Samples/`에 기록한다.
  - **자기 자신 덮어쓰기 방어**: 이미 `Samples/` 폴더 내부에 존재하는 파일을 같은 위치로 다시 저장할 경우 복사 작업을 건너뛴다(`ghc::filesystem::equivalent` 검사).

---

## 6. UI 인터랙션 및 셀 컨텍스트 메뉴 규격 (UI Interaction & Context Menu)

### 6.1 셀 우클릭 컨텍스트 메뉴 (`MainEditor`)

12×4 그리드의 각 패드에서 마우스 우클릭 시 `ImGui::BeginPopupContextItem` 팝업을 열어 아래 동작을 제공한다.

| 메뉴 항목 | 동작 및 엔진 연동 규격 |
| :--- | :--- |
| **Unload Sample** | `uiToAudioQueue`로 `SwapSampleCmd{ cellIndex, nullptr }` 전송. 오디오 스레드는 해당 셀 보이스에 2ms 페이드아웃 적용 후 기존 버퍼를 `audioToUiReclaimQueue`로 반환. `CellParams` 유지. |
| **Reset Cell** | `Unload Sample` 수행 + 해당 셀의 `CellParams`(게인, 팬, 엔벨로프, 버스, 초크, 증강 프로필 등)를 기본값으로 초기화. |
| **Copy Cell / Paste Cell** | UI 클립보드 구조체에 `CellParams`와 현재 샘플 참조 정보를 복사/붙여넣기. (Paste 시 새 `SampleBuffer` 복제본을 생성해 `uiToAudioQueue`로 전달) |
| **Swap Cell** | 우클릭 메뉴에서 "Swap With..." 선택 후 대상 패드 클릭(또는 `Shift + Drag`) 시 두 셀의 파라미터와 버퍼 포인터를 원자적으로 교환. |
| **Output Bus / Choke Group** | 서브메뉴로 Bus `1~8`, Choke `Off / 1~8` 즉시 할당. |
| **Reveal in OS Explorer** | `PlatformWindow::revealFileInExplorer(path)` 호출 (macOS: `NSWorkspace activateFileViewerSelectingURLs`, 플랫폼 격리 계층에 구현). |

### 6.2 셀 드래그 앤 드롭 규격 (Drag & Drop: Move / Copy / Replace)

`MainEditor`의 12×4 패드 그리드는 `ImGui::BeginDragDropSource` / `ImGui::BeginDragDropTarget`(페이로드 타입: `"CELLULAR48_PAD_INDEX"`)을 사용해 패드 간 이동, 복사, 교환을 지원한다.

#### 1) OS별 드래그 수정자 키 매핑

각 OS의 표준 파일 복사 관례를 따라 복사(Copy) 수정자 키를 분기하며, `Swap` 단축키와 충돌하지 않도록 분리한다.

| 동작 | macOS | Windows / Linux | ImGui 판별 조건 |
| :--- | :--- | :--- | :--- |
| **Move (이동)** | 기본 드래그 | 기본 드래그 | 수정자 키 없음 |
| **Copy (복사)** | `Option (Alt) + Drag` | `Ctrl + Drag` | `#if defined(__APPLE__)` → `io.KeyAlt`<br>`#else` → `io.KeyCtrl` |
| **Swap (교환)** | `Shift + Drag` | `Shift + Drag` | `io.KeyShift` |

- **시각적 피드백**: 드래그 중 툴팁에 대상 셀 이름과 현재 모드 배지(`Move`, `+ Copy`, `⇄ Swap`)를 실시간으로 표시하고, 드롭 가능한 대상 패드 외곽선을 하이라이트한다. 드래그 도중 수정자 키를 누르거나 떼면 드롭 시점의 키 상태를 최종 모드로 판정한다.

#### 2) 대상 셀 상태별 처리 및 덮어쓰기 확인 (Confirm & Replace)

자기 자신(`srcIdx == dstIdx`)에 드롭할 경우 아무 동작도 하지 않으며, 대상 셀(`dstIdx`)의 점유 여부에 따라 아래와 같이 분기한다.

- **대상 셀이 비어 있는 경우 (`dst.activeBuffer == nullptr`)**:
  - **Move**: `src`의 `CellParams`와 `SampleBuffer` 소유권을 `dst`로 이전하고, `src`는 `Reset Cell` 상태로 초기화한다.
  - **Copy**: `src`의 `CellParams`와 새 `SampleBuffer` 복제본을 생성해 `dst`에 할당한다. `src`는 원본 상태를 유지한다.
- **대상 셀에 이미 샘플이 존재하는 경우 (`dst.activeBuffer != nullptr`)**:
  - **Swap 모드**: 확인 창 없이 즉시 `src`와 `dst`의 파라미터 및 버퍼 포인터를 원자적으로 교환한다.
  - **Move / Copy 모드**: 즉시 덮어쓰지 않고 **확인 모달 팝업**(`ImGui::OpenPopup("ConfirmCellReplace")`)을 띄운다.
    - **표시 내용**: 대상 패드 번호/샘플명과 수행 동작(예: *"Cell B3 (Snare_01.wav)에 이미 샘플이 있습니다. 덮어쓰시겠습니까?"*)
    - **버튼 구성**: `[Replace]` (확인 및 덮어쓰기) / `[Cancel]` (취소, `Esc` 키 매핑)
    - **`[Replace]` 선택 시**: `dst`의 기존 보이스에 2ms 안티클릭 페이드아웃을 적용하고 기존 버퍼를 `audioToUiReclaimQueue`로 반환한 뒤 Move 또는 Copy를 완료한다.

#### 3) 실시간 오디오 안전성 및 `triggerNote` 처리 규칙

- **Lock-free 스왑 및 메모리 소유권**: Move/Copy/Replace의 모든 버퍼 교체는 메인 스레드에서 준비한 뒤 `uiToAudioQueue`를 통해 오디오 스레드로 전달한다. 단일 버퍼 포인터를 두 셀이 공유하지 않도록 **Copy 시에는 반드시 독립된 `SampleBuffer` 복제본을 할당**해 `audioToUiReclaimQueue` 반환 시 이중 해제(Double-Free) 가능성을 원천 차단한다.
- **MIDI `triggerNote` 정책**: Move/Copy/Replace 수행 시 대상 패드(`dst`)에 이미 배정된 MIDI 매핑(`triggerNote`)은 유지하고, 샘플·엔벨로프·버스·초크·증강 프로필 등 사운드 파라미터만 이동/복사한다. (드럼 매트릭스의 키보드/패드 레이아웃이 예기치 않게 깨지는 것을 방지)
