# Cellular48 — Hardware LCD UI 미구현 버튼 및 추후 구현 명세

> 본 문서는 v2.2 Hardware Dot-Matrix LCD UI 디자인 리뉴얼 단계에서 **UI 버튼/표시만 우선 구현**하고, 세부 엔진·UX 기능 구현을 추후 단계로 보류한 항목들을 정리한 명세서입니다.

---

## 1. LCD 상단 네비게이션 (`← PREV` / `NEXT →`)

- **현재 상태**: 디자인 버튼 및 클릭/호버 반전 피드백 구현 완료 (실제 셀/샘플 전환 동작 미연결).
- **추후 구현 후보**:
  - **옵션 A (셀 탐색)**: 클릭 시 이전/다음 셀(`A1` ↔ `A2` ↔ ... ↔ `D12`)로 선택 이동하고, 좌/우 보조 라벨에 인접 셀 번호 및 샘플명 표시.
  - **옵션 B (폴더 내 샘플 순회)**: 현재 셀에 로드된 샘플의 동일 디렉토리 내 이전/다음 WAV/FLAC 파일을 즉시 로드해 스왑.

---

## 2. LCD 상태 바 (`LOOP: OFF` / `ZOOM: 1:1`)

- **`LOOP: OFF`**:
  - **현재 상태**: 반전 배지(`#2D3A0C` 배경 / `#C6E00F` 텍스트) 디자인 표시만 구현.
  - **추후 구현 사항**:
    - `CellParams`에 `bool loopEnabled`, `float loopStartNorm`, `float loopEndNorm` 추가 및 직렬화(`.bkit` / `.bkitm` / CLAP State) 확장.
    - `Voice::renderAdd()`에서 `loopEnabled == true`일 때 `endFrame` 도달 시 `startFrame`으로 크로스페이드 루프 점프 구현.
    - 배지 클릭 시 `OFF` ↔ `ON` 토글.
- **`ZOOM: 1:1`**:
  - **현재 상태**: `1:1` 텍스트 표시 구현.
  - **추후 구현 사항**:
    - 클릭 또는 마우스 휠로 `1:1` → `2:1` → `4:1` → `8:1` 단계별 확대/축소 및 수평 스크롤 오프셋 지원 (`S`/`E` 트림 정밀 편집).

---

## 3. LCD 하단 소프트키 6개 (`Utils▲`, `Name...`, `Crop`, `Edit`, `Export...`, `Info...`)

| 소프트키 | 현재 상태 (디자인 리뉴얼 단계) | 추후 구현 사항 |
| :--- | :--- | :--- |
| **`Utils▲`** | 소프트키 디자인 & 클릭/호버 반전 구현 | 클릭 시 LCD 상단으로 드롭업 팝업 메뉴 표시 (`Reverse`, `Normalize`, `Fade In/Out`, `Unload Sample`, `Reset Cell`, `Copy/Paste Cell`) |
| **`Name...`** | 소프트키 디자인 & 클릭/호버 반전 구현 | 클릭 시 셀 커스텀 표시명 편집 모달 팝업 (`CellParams::customName` 추가 및 직렬화 반영) |
| **`Crop`** | **기존 비파괴/파괴 `applyCropToCell()` 연결 완료** | 추후 Undo 스택 연동 검토 |
| **`Edit`** | **기존 `[Main | Editor]` 전환 토글 연결 완료** | 추후 LCD 확대 편집 모드 또는 Bus/Choke/Trim 통합 UX 고도화 |
| **`Export...`** | 소프트키 디자인 & 클릭/호버 반전 구현 | 클릭 시 OS 저장 다이얼로그를 열어 현재 셀의 Crop/Reverse가 반영된 버퍼를 `SampleLoader::saveWavFloat32()`로 단일 WAV 내보내기 |
| **`Info...`** | 소프트키 디자인 & 클릭/호버 반전 구현 | 클릭 시 샘플 상세 정보 모달/오버레이 표시 (원본 경로, 샘플레이트, 채널 수, 총 프레임, 길이 ms, Crop/Reverse 여부) |

---

## 4. 임베딩된 LCD 폰트 참고
- `src/ui/LcdFontsData.hpp`에 OFL 라이선스 폰트 2종이 ImGui 압축 C++ 배열(`AddFontFromMemoryCompressedTTF`)로 내장되어 있습니다.
  - **`Doto.ttf`** (`LcdDotMatrix`, SIL OFL 1.1): LCD 타이틀(`Sample Edit: Wave`) 및 하단 소프트키용 스퀘어 도트 매트릭스 폰트.
  - **`Silkscreen-Regular.ttf`** (`LcdSilkscreen`, SIL OFL 1.1): LCD 상태/메타데이터(`S: 0.0%`, `START: 00000` 등)용 콤팩트 픽셀 폰트 (+ 한글 파일명 깨짐 방지를 위해 `Daum_Regular.ttf` 한글 글리프 `MergeMode` 폴백 병합).
