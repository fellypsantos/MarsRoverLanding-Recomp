# MarsRoverLanding-Recomp

*English below.*

Port nativo para Windows do **Mars Rover Landing** (Xbox 360 + Kinect, 2012), feito por
**recompilação estática** com o [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk): o código
PowerPC do jogo é traduzido para C++ e compilado no seu PC. Joga-se com o **Kinect** ou com um
**controle**, que move um esqueleto virtual.

> **Projeto de um fã, não oficial**, sem ligação com a Microsoft, a NASA ou a Smoking Gun Interactive.
> **Não contém nenhum arquivo do jogo.** Você precisa da sua própria cópia (o pacote Games on
> Demand `58480836`). Como o C++ gerado vem do código do jogo, o build é feito no seu PC e nunca
> é distribuído.

## Como jogar

1. Baixe o zip **starter** e extraia **tudo** numa pasta com permissão de escrita (ex.: `C:\Jogos\MarsRover`).
2. Abra **`Mars Rover Launcher.exe`** e **escolha a sua cópia do jogo**: a pasta do pacote GOD
   (`58480836\...`), o `.zip` dele, ou uma pasta já extraída com o `default.xex` (também dá para arrastar
   para a janela).
3. **Pronto, o resto é automático:** o launcher extrai e confere os 339 arquivos (SHA-256; qualquer
   outra versão é recusada), baixa um **kit de compilação portátil** (~740 MB, só na primeira vez,
   ~1,7 GB em disco) para a pasta `tools\` e compila o jogo (alguns minutos). O kit tem LLVM/Clang,
   CMake, Ninja, as bibliotecas do Visual C++ e do Windows SDK (direto do catálogo da Microsoft) e o
   ReXGlue SDK. **Nada é instalado no Windows**, não precisa de administrador nem do Visual Studio;
   apagar a pasta remove tudo. Cada arquivo tem versão e SHA-256 fixos. Ao escolher o jogo, você aceita
   a licença das Ferramentas de Build do Visual Studio, que cobre as bibliotecas da Microsoft.
4. **JOGAR.** Antes, se quiser, ajuste as **configurações** no próprio launcher: tela cheia ou janela,
   tamanho da janela, resolução interna, suavização, FPS (30 a 240), vsync, monitor, Kinect e controle.
   São as mesmas da janela **F1** (ou **View + Start** no controle) dentro do jogo; as duas gravam o
   mesmo `marsrover.toml`.

Se o launcher for fechado no meio da preparação, ele continua sozinho na próxima vez que abrir.

Kinect (opcional): com o Kinect for Windows, instale o [Kinect for Windows Runtime 1.8](https://www.microsoft.com/download/details.aspx?id=40277);
com o Kinect do Xbox 360 (e adaptador), instale o [Kinect for Windows SDK 1.8](https://www.microsoft.com/download/details.aspx?id=40278),
porque o runtime sozinho só aceita o sensor de Windows. Sem Kinect, joga-se com o controle.

Atalho para jogar direto: `"Mars Rover Launcher.exe" --play`.

## Requisitos

Windows 10/11 64 bits, GPU com Direct3D 12 (ou Vulkan) e ~4 GB livres na pasta do jogo (jogo, kit
e build).

## Para desenvolvedores

```
recomp\     o port: hooks e reimplementações (src\), CMake; generated\ e out\ não são versionados
launcher\   o launcher (C++, Win32 + Direct3D 11 + Dear ImGui, zstd); launcher\build.ps1
scripts\    empacotamento do starter, listas fixas (jogo e kit), captura de testes
```

- Linha de comando do launcher: `--setup <caminho>` (o mesmo que escolher o jogo), `--import <caminho>`, `--accept-license`, `--install-tools`, `--build`,
  `--quit-when-done`, `--play`.
- `scripts\make_starter.ps1` gera o zip starter e recusa qualquer arquivo que pareça do jogo.
- `launcher\src\game_files.inc` (nomes, tamanhos e SHA-256 da cópia suportada) sai de
  `scripts\gen_game_files.py`; `launcher\src\toolchain.inc` (o kit) sai de `scripts\gen_toolchain.py`.
- Compilar à mão com o kit: ponha `tools\toolchain\{llvm\bin,cmake\bin,ninja}` no `PATH`, aponte `INCLUDE` e
  `LIB` para `tools\toolchain\{msvc,winsdk}` (veja `KitEnvironment` em `launcher\src\tasks.cpp`) e rode
  `cd recomp; cmake --preset win-amd64 -DCMAKE_PREFIX_PATH=<pasta>/tools/rexglue-sdk/win-amd64 -DCMAKE_RC_COMPILER=llvm-rc -DCMAKE_MT=llvm-mt; cmake --build --preset win-amd64-release`.

Licença: MIT (veja [LICENSE](LICENSE)); terceiros em [THIRD_PARTY.md](THIRD_PARTY.md).

---

# MarsRoverLanding-Recomp (English)

A native Windows port of **Mars Rover Landing** (Xbox 360 + Kinect, 2012), made by **static
recompilation** with the [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk): the game's PowerPC
code is translated to C++ and compiled on your PC. Play with a **Kinect** or a **gamepad**, which
drives a virtual skeleton.

> **Unofficial project by a fan**, not affiliated with Microsoft, NASA or Smoking Gun Interactive.
> **It contains no game files.** You need your own copy (the Games on Demand package `58480836`).
> The generated C++ comes from the game's code, so the build happens on your PC and is never shared.

## How to play

1. Download the **starter** zip and extract **all of it** to a writable folder (e.g. `C:\Games\MarsRover`).
2. Open **`Mars Rover Launcher.exe`** and **pick your copy of the game**: the GOD package folder
   (`58480836\...`), its `.zip`, or an extracted folder holding `default.xex` (or drop it on the window).
3. **That's it, the rest is automatic:** the launcher extracts and checks the 339 files (SHA-256; any
   other release is refused), downloads a **portable build kit** (~740 MB, the first time only, ~1.7 GB
   on disk) into `tools\` and builds the game (a few minutes). The kit holds LLVM/Clang, CMake, Ninja,
   the Visual C++ and Windows SDK libraries (straight from Microsoft's catalog) and the ReXGlue SDK.
   **Nothing is installed in Windows**, no admin rights and no Visual Studio needed; deleting the folder
   removes everything. Every file has a pinned version and SHA-256. Picking the game accepts the Visual
   Studio Build Tools license, which covers Microsoft's libraries.
4. **PLAY.** Before that, if you like, set the **settings** in the launcher itself: fullscreen or window,
   window size, render resolution, anti-aliasing, FPS (30 to 240), vsync, monitor, Kinect and pad. They
   are the same as the **F1** window (or **View + Start** on the pad) in game; both write the same
   `marsrover.toml`.

If the launcher is closed during the setup, it resumes by itself the next time it opens.

Kinect (optional): with a Kinect for Windows, install the [Kinect for Windows Runtime 1.8](https://www.microsoft.com/download/details.aspx?id=40277);
with an Xbox 360 Kinect (and adapter), install the [Kinect for Windows SDK 1.8](https://www.microsoft.com/download/details.aspx?id=40278),
because the runtime alone only accepts the Windows sensor. Without a Kinect, play with a pad.

Shortcut that starts the game at once: `"Mars Rover Launcher.exe" --play`.

## Requirements

Windows 10/11 64-bit, a Direct3D 12 (or Vulkan) GPU and ~4 GB free in the game folder (game, kit and
build).

License: MIT (see [LICENSE](LICENSE)); third-party software in [THIRD_PARTY.md](THIRD_PARTY.md).
