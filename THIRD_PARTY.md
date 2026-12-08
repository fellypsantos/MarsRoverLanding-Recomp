# Third-party software

## In this repository

| Component | Where | License |
|---|---|---|
| [Dear ImGui](https://github.com/ocornut/imgui) 1.92.5 | `launcher/third_party/imgui/` | MIT (`LICENSE.txt` there) |
| [Zstandard](https://github.com/facebook/zstd) 1.6.0, decoder only | `launcher/third_party/zstd/` | BSD (`LICENSE` there) |
| [libmspack](https://www.cabextract.org.uk/libmspack/) (LZX decoder) | `recomp/third_party/libmspack/` | LGPL 2.1 (`COPYING.LIB` there); our change is marked `marsrover:` in `lzxd.c` |

## Downloaded by the launcher into `tools/` (not in this repository)

Each one is pinned by URL and SHA-256 in `launcher/src/toolchain.inc` (`scripts/gen_toolchain.py`)
or `launcher/src/tasks.cpp` (ReXGlue SDK).

| Component | Source | License |
|---|---|---|
| [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk) 0.13.1 | GitHub release | see `tools/rexglue-sdk/win-amd64/licenses/`; portions derived from [Xenia](https://xenia.jp) |
| [LLVM](https://llvm.org) 23.1.7 (clang, lld, llvm-ar/rc/mt, clang headers) | GitHub release | Apache 2.0 with LLVM exceptions (`tools/toolchain/llvm/LICENSE.TXT`) |
| [CMake](https://cmake.org) 4.5.1 | GitHub release | BSD 3-Clause |
| [Ninja](https://ninja-build.org) 1.13.2 | GitHub release | Apache 2.0 |
| Visual C++ 14.52 runtime headers, libraries and redistributable DLLs; Windows SDK 10.0.26100 headers and libraries | Microsoft's Visual Studio package catalog | [Visual Studio Build Tools license](https://go.microsoft.com/fwlink/?LinkId=2327714), accepted by the player in the launcher. The VC++ runtime DLLs are copied next to `marsrover.exe` as the license allows for redistributable code. |
| Kinect for Windows Runtime 1.8 | optional, installed by the player from Microsoft | Microsoft license; loaded at run time (`Kinect10.dll`), never shipped |

The game itself (code, data, names and marks) belongs to its owners (Microsoft,
NASA/JPL, Smoking Gun Interactive). Nothing of it is in this repository or in
the starter zip: every player supplies their own copy.
