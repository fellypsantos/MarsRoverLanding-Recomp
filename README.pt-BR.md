# Mars Rover Landing — PC Recomp (português)

*English: [README.md](README.md). O README em inglês é o principal e traz também como o port foi
feito, as funcionalidades e detalhes para desenvolvedores.*

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

Port nativo para Windows do **Mars Rover Landing** (Xbox 360 + Kinect, 2012), feito por
**recompilação estática**: o código PowerPC do jogo é traduzido para C++ e compilado no seu PC.
Joga-se com o **Kinect**, como no console, ou com um **controle**.

> **Projeto de um fã, não oficial**, sem ligação com a Microsoft, a NASA ou a Smoking Gun Interactive.
> **Este repositório e as releases não contêm nenhum arquivo do jogo.** Você precisa da sua própria
> cópia (o pacote Games on Demand `58480836`). O C++ gerado a partir do código do jogo é compilado no
> seu PC e nunca é distribuído.

## Baixar e jogar

1. Entre em **[Releases](../../releases/latest)** e baixe `MarsRoverLanding-PC-starter-<versão>-Windows-x64.zip`.
2. Extraia **tudo** numa pasta com permissão de escrita (ex.: `C:\Jogos\MarsRover`).
3. Abra o **`Mars Rover Launcher.exe`** e **escolha a sua cópia do jogo**: a pasta do pacote GOD
   (`58480836\...`), o `.zip` dele, ou uma pasta já extraída com o `default.xex`. Também dá para
   arrastar para a janela.
4. Aguarde. O launcher faz o resto sozinho:
   - extrai o jogo e confere os 339 arquivos por SHA-256 (outras versões são recusadas);
   - só na primeira vez, baixa um **kit de compilação portátil** (~740 MB, ~1,7 GB em disco) para a
     pasta `tools\`: LLVM/Clang, CMake, Ninja, as bibliotecas do Visual C++ e do Windows SDK (direto do
     catálogo da Microsoft) e o ReXGlue SDK, todos com versão e SHA-256 fixos;
   - compila o jogo (alguns minutos).

   **Nada é instalado no Windows.** Não precisa de administrador nem do Visual Studio, e apagar a
   pasta remove tudo. Ao escolher o jogo, você aceita a licença das Ferramentas de Build do Visual
   Studio, que cobre as bibliotecas da Microsoft. Se o launcher for fechado no meio da preparação, ele
   continua sozinho na próxima vez.
5. Clique em **JOGAR**. As configurações (janela ou tela cheia, resolução, FPS, Kinect, controle e
   outras) ficam no launcher e no jogo (**F1**, ou **View + Start** no controle).

Atalho para jogar direto: `"Mars Rover Launcher.exe" --play`.

**Com o [RecompLauncher](https://recomplauncher.com):** instale o jogo por lá e escolha a sua cópia
na tela de preparação. O RecompLauncher faz a mesma preparação (conferência, kit, compilação) e depois
abre o jogo pelo JOGAR; as configurações também ficam na página do jogo.

### Requisitos

- Windows 10/11, 64 bits.
- GPU com Direct3D 12 (ou Vulkan).
- Uns 4 GB livres na pasta do jogo (jogo, kit e build).
- **Kinect (opcional):** com o *Kinect for Windows*, instale o
  [Kinect for Windows Runtime 1.8](https://www.microsoft.com/download/details.aspx?id=40277). Com o
  *Kinect do Xbox 360* (e o adaptador USB/fonte), instale o
  [Kinect for Windows SDK 1.8](https://www.microsoft.com/download/details.aspx?id=40278), porque o
  runtime sozinho só aceita o sensor de Windows. Sem Kinect, joga-se com o controle.

## Controles

**Kinect:** como no Xbox. O seu corpo é o controle.

**Controle** (ele move um esqueleto virtual):

| Botão | Ação |
|---|---|
| D-pad / A / B | Andar entre os botões do menu / confirmar / voltar |
| Analógico esquerdo ou direito | Levanta aquela mão e a move (cursor do menu, alvos, motores) |
| LB / RB | Levanta aquela mão sem mexer no analógico |
| View (Back) | Modo Corpo: o analógico esquerdo move o corpo todo, o direito inclina e o RT agacha. A troca também é automática em cada fase |
| A durante a cena de abertura | Pula a cena |
| F1, ou View + Start | Janela de configurações |

## Dicas para jogar com o Kinect

- **Espaço:** fique a uns 1,5–2,5 m do sensor, sem nada entre você e ele, e com espaço para dar
  passos para os lados, para a frente e para trás.
- **Altura do sensor:** de uns 0,7 m a 1,5 m funciona (uma mesa ou um móvel), virado para você.
- **Inclinação automática:** quando você entra na frente do sensor, o motor te enquadra uma vez.
  Depois disso, ele só se mexe se a sua cabeça ou o quadril estiverem saindo da imagem; andar
  durante a entrada não reinclina o sensor. Dá para desligar ou inclinar à mão na aba Kinect (F1).
- **Só um programa usa o sensor por vez.** Feche o Kinect Studio e os exemplos do Developer Toolkit
  antes de jogar.
- **As fases:**
  - *Entrada na atmosfera:* guie a cápsula com o corpo. Passos para os lados a movem para os lados;
    um passo em direção ao sensor faz subir, e para trás faz descer.
  - *Paraquedas, escudo térmico e separação do rover:* uma energia corre até cada quadrado nos
    cantos. Aponte o braço para o quadrado quando a energia entrar nele. Cedo demais aparece
    **Early**, tarde demais aparece **Late**, e se passar, queima um fusível.
  - *Descida motorizada e pouso:* levante um braço para ligar o motor daquele lado, os dois para
    frear.
- **Taxa de quadros:** 30 FPS é o original, e de 60 a 240 FPS todas as fases funcionam. O Kinect
  continua mandando 30 esqueletos por segundo, e o cursor do menu desliza entre eles.

### Problemas conhecidos

- Um jogador relatou que a última rodada de energias (a separação do rover) pareceu bem mais rápida
  a 240 FPS. Os próprios cronômetros do jogo deram o mesmo tempo a 30 e a 240 FPS, mas, se acontecer
  com você, jogue essa parte a 30 FPS (F1 → Gráficos → Taxa de quadros).

## Licença

MIT, veja [LICENSE](LICENSE). Software de terceiros em [THIRD_PARTY.md](THIRD_PARTY.md). O Mars
Rover Landing e o seu conteúdo pertencem aos seus donos e nada disso está incluído aqui.
