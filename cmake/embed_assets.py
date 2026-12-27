#!/usr/bin/env python3
"""Generate EmbeddedAssets.hpp / EmbeddedAssets.cpp from font and PNG assets."""

import os
import re
import sys


def sanitize_ident(name: str) -> str:
    return re.sub(r"[^a-zA-Z0-9_]", "_", name)


def main() -> int:
    if len(sys.argv) < 3:
        print("Usage: embed_assets.py <out_dir> <file1> [file2 ...]", file=sys.stderr)
        return 1

    out_dir = sys.argv[1]
    inputs = sys.argv[2:]
    os.makedirs(out_dir, exist_ok=True)

    assets = []
    for path in inputs:
        if os.path.isfile(path):
            assets.append((os.path.basename(path), path))

    hpp_path = os.path.join(out_dir, "EmbeddedAssets.hpp")
    cpp_path = os.path.join(out_dir, "EmbeddedAssets.cpp")

    with open(hpp_path, "w", encoding="utf-8") as hpp:
        hpp.write(
            "#pragma once\n\n"
            "#include <cstddef>\n\n"
            "namespace cellular48 {\n"
            "namespace embedded {\n\n"
            "struct AssetView {\n"
            "    const unsigned char* data = nullptr;\n"
            "    std::size_t size = 0;\n"
            "    explicit operator bool() const noexcept { return data != nullptr && size > 0; }\n"
            "};\n\n"
            "AssetView getAsset(const char* name) noexcept;\n\n"
            "} // namespace embedded\n"
            "} // namespace cellular48\n"
        )

    with open(cpp_path, "w", encoding="utf-8") as cpp:
        cpp.write('#include "EmbeddedAssets.hpp"\n\n')
        cpp.write("#include <cstring>\n\n")
        cpp.write("namespace cellular48 {\nnamespace embedded {\nnamespace {\n\n")

        entries = []
        for basename, path in assets:
            sym = f"kAsset_{sanitize_ident(basename)}"
            with open(path, "rb") as f:
                data = f.read()
            cpp.write(f"alignas(16) const unsigned char {sym}[] = {{\n")
            for i in range(0, len(data), 16):
                chunk = data[i : i + 16]
                cpp.write("    " + ", ".join(f"0x{b:02x}" for b in chunk) + ",\n")
            cpp.write("};\n\n")
            entries.append((basename, sym, len(data)))

        cpp.write("} // namespace\n\n")
        cpp.write("AssetView getAsset(const char* name) noexcept {\n")
        cpp.write("    if (!name) return {};\n")
        for basename, sym, size in entries:
            cpp.write(
                f'    if (std::strcmp(name, "{basename}") == 0) '
                f"return AssetView{{{sym}, {size}u}};\n"
            )
        cpp.write("    return {};\n")
        cpp.write("}\n\n")
        cpp.write("} // namespace embedded\n")
        cpp.write("} // namespace cellular48\n")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
