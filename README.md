# Cellular48 v2.2

48-Cell Hybrid Drum Sampler (**CLAP / VST3 / Standalone**) built in C++17 & Dear ImGui.

## Key Features
- **48 Cells (12×4 Matrix) & 64 Voices**: Lock-free real-time audio engine with 8 stereo output buses, Choke Groups, 1:N layering, and non-destructive Crop / Reverse / Mono summing.
- **Dual Engine (`Standard` / `Hybrid`)**: Bit-exact sample playback in Standard mode; 4-layer physical drum augmentation (`Membrane`, `SnareRattler`, `Metallic` + CC4 damping, `Rigid`) and Anti-Machine-Gun variation in Hybrid mode, anchored at MIDI Velocity 110 = 0 dB.
- **Master Output Section**: Zero-latency Soft Clipper + 1ms lookahead `-0.3 dBFS` Safety Limiter + BS.1770 Drum LUFS & SSL-style 16-segment Stereo L/R LED Peak Meter.
- **Hardware UI**: Fixed `840 × 608` (`1070 × 608` with Sample Finder) brushed Space Gray aluminum chassis, Matte Black 7-layer knobs, 4-LED pad indicators, live AHDSR waveform overlay, and `Main` / `Editor` module tabs.
- **Formats & OS**:
  - **macOS (10.13+ / Monterey x86_64)**: `CLAP`, `VST3`, `Standalone (.app)`
  - **Windows (x64)**: `CLAP`, `VST3`
  - **Linux (x64)**: `CLAP`, `VST3`, `Standalone` (self-contained single-file binary with embedded font & PNG skin assets)

## Build (macOS)
```bash
cmake -B build \
  -DCMAKE_C_COMPILER=/usr/bin/clang \
  -DCMAKE_CXX_COMPILER=/usr/bin/clang++ \
  -DCELLULAR48_OSX_ARCH="x86_64" \
  -DBUILD_TESTING=ON \
  -DBUILD_STANDALONE=ON \
  -DBUILD_VST3=ON
cmake --build build -j4
./build/cellular48_tests
```

## Build (Linux)
```bash
# Dependencies: cmake, ninja (or make), g++/clang++, libX11-devel, mesa-libGL-devel
# Optional: alsa-lib-devel (enables Standalone ALSA Sequencer MIDI input)
cmake -B build -G Ninja \
  -DBUILD_TESTING=ON \
  -DBUILD_STANDALONE=ON \
  -DBUILD_VST3=ON \
  -DCELLULAR48_EMBED_ASSETS=ON
cmake --build build -j$(nproc)
./build/cellular48_tests

# Install CLAP plugin (single self-contained file)
mkdir -p ~/.clap && cp build/cellular48.clap ~/.clap/
```

## Documentation
- [ARCHITECTURE.md](ARCHITECTURE.md) — Detailed technical & UI architecture reference
- [roadmapv2.2.md](roadmapv2.2.md) — Completed v2.2 milestones & v2.3+ roadmap
- [docs/cellular48_v2.2.md](docs/cellular48_v2.2.md) — Original v2.2 baseline specification
