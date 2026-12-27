# Cellular48 — Roadmap (v2.2 완료 및 v2.3+ 계획)

> 본 로드맵은 최초 설계안(`docs/cellular48_v2.2.md`) 대비 실제 구현·확장된 내용을 반영한 최신 현황표입니다.

---

## 1. v2.2 완료 내역 (구현 및 검증 완료)

### Core Engine & DSP (`src/engine/`)
- [x] **48셀 × 64보이스 폴리포닉 아키텍처**: 4-Queue Lock-Free 격리(`m_uiToAudioQueue` MPSC, `m_midiToAudioQueue` SPSC, `m_audioToUiReclaimQueue` SPSC, `m_meterQueue` SPSC) 및 4단계 안전한 메모리 반환.
- [x] **Standard / Hybrid 듀얼 모드**: Standard Bit-Exact 패스스루 + Hybrid 4계층 물리 증강(`Membrane`, `SnareRattler`, `Metallic` + CC4 연속 댐핑, `Rigid`) 및 연타 Anti-Machine-Gun.
- [x] **Velocity 110 기준점 엔진**: 1~109 로그 dB 감쇠 + TPT SVF LPF, 110 = 0 dB 원본 중립, 111~127 Hybrid 액센트 부스트.
- [x] **셀 단위 추가 기능**: Volume Envelope `ON/OFF` 바이패스(기본 OFF), `Mono` 센터 서밍 토글(`0.5*(L+R)` Pan 직전 적용), Choke Group(1~8), 8 스테레오 출력 버스, 비파괴 Crop/Reverse.
- [x] **Master Output Section & CPU 최적화**: 0-latency 스테레오 링크 Soft Clipper(`fastTanh`) + O(1) 단조 덱 1ms Lookahead `-0.3 dBFS` Safety Limiter + 무음 Idle Bypass + BS.1770 Drum LUFS + `Standard` SIMD 친화 고속 루프 + `Metallic` 초월함수 캐싱 + macOS UI 30/60 FPS 적응형 렌더.

### 직렬화 및 포맷 (`src/preset/`, `src/CellularPlugin.cpp`)
- [x] **4가지 키트/상태 저장 포맷**: `.bkit`(비파괴 Crop/Reverse 복원 포함), `Collect & Save`(이중 해시 중복 방지 + 대소문자 충돌 방지), `.bkitm`(v3 CRC32 무결성 검사), CLAP State.
- [x] **VST3 래핑, 샘플 단위 싱크 & Cubase ASIO-Guard 대응**: `free-audio/clap-wrapper` + `steinbergmedia/vst3sdk` 연동 (`Cellular48.vst3`), `hdr->time` 기반 샘플 단위 이벤트 슬라이싱, `clap_plugin_tail` 및 ASIO-Guard 전환 시 보이스 보존, `Release(-O3)` 기본화 및 macOS `.clap` Finder 번들 비트(`SetFile -a B`) 적용.

### 하드웨어 UI & 크로스플랫폼 (`src/ui/`, `src/platform/`, `src/standalone/`)
- [x] **고정 `840 × 608` (`Finder` 시 `1070 × 608`) 하드웨어 레이아웃**: TopBar + 12×4 드롭섀도우 드럼 패드(4 LED 인디케이터, 실시간 피크 미터) + 중단 파형/퀵셀 + 하단 2/3 `[Main | Editor]` 탭 + 우측 1/3 SSL 스타일 스테레오 Master 섹션.
- [x] **매트 블랙 7-레이어 노브 & 파형 뷰**: 11시 클리핑 하이라이트, 가로·세로 드래그 S/E 미니 노브, 실시간 AHDSR 커브 오버레이.
- [x] **타이포그래피 & 설정**: `DIN Alternate Bold` + 번들 `Daum_Regular.ttf`(macOS NFD→NFC 한글 정규화) + `SFNSMono`, `cellular48_config.json` 통합 설정/LRU 10개.
- [x] **OS 플랫폼 계층 & CI**: macOS (`Metal`/OpenGL3 + CoreMIDI), Windows (`Win32`/WGL OpenGL3), Linux (`X11`/GLX OpenGL3 + 2x 스킨 `stb_image` 임베딩 + XDND v5 드래그 앤 드롭 + `clap_plugin_timer_support` 16ms 임베디드 UI 루프 + 조건부 ALSA Sequencer MIDI) 구현 및 `.github/workflows/build.yml` 멀티 OS 빌드 구성.
- [x] **Linux 단일 파일 배포 (에셋 임베딩)**: `cmake/embed_assets.py` 및 `CELLULAR48_EMBED_ASSETS`(리눅스 기본 `ON`)로 `Daum_Regular.ttf`와 `assets/*.png`를 바이너리에 직접 내장(`build/cellular48.clap`, `build/cellular48`, `Cellular48.vst3`). Fedora/RHEL/Arch/Debian 크로스 배포판 폰트 fallback 포함.

---

## 2. v2.3+ 추후 확장 계획

1. **사운드 & 모듈레이션 확장**
   - 셀별 독립 수동 멀티모드 필터 (LPF / HPF / BPF, Cutoff / Resonance)
   - 벨로시티 커브 시각화 미니 그래프 및 피치 엔벨로프
   - 셀별 파라미터의 CLAP / VST3 DAW 오토메이션 노출 확장
2. **편의 기능 & 콘텐츠**
   - MIDI Learn 기능 (패드 노트 및 주요 노브 CC 매핑)
   - 팩토리 기본 드럼 키트 번들 (`.bkitm` 프리셋 내장)
   - `assets/` 기반 외부 사용자 커스텀 스킨 로더
3. **배포 포맷 및 OS 확장**
   - macOS Universal Binary (`x86_64;arm64`) 정식 릴리스 및 Linux 실 DAW/오디오 인터페이스 검증(Bitwig Studio 등)
   - Audio Unit (`AUv2` via `clap-wrapper`) 빌드 옵션 추가
