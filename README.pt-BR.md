<p align="center">
  <img src="packaging/icon/monogram.png" alt="SP" width="160"><br>
  <img src="docs/images/spartanport-logo.png" alt="SpartanPort" width="600">
</p>

<div align="center">
  <a href="https://trendshift.io/repositories/299469?utm_source=trendshift-badge&amp;utm_medium=badge&amp;utm_campaign=badge-trendshift-299469" target="_blank" rel="noopener noreferrer"><img src="https://trendshift.io/api/badge/trendshift/repositories/299469/daily?language=C%2B%2B" alt="FelipePrado0%2FSpartanPort | Trendshift" width="250" height="55"/></a>
  <a href="https://recomplauncher.com/game/spartanport"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" alt="Get it on RecompLauncher" height="55"></picture></a>
</div>

<p align="center">
  <a href="https://discord.gg/WYvr634563"><img src="https://img.shields.io/badge/DISCORD_OFICIAL-5865F2?style=for-the-badge&amp;logo=discord&amp;logoColor=white" alt="Entre no Discord oficial do SpartanPort" height="40"></a>
</p>

<p align="center">
  <a href="https://github.com/FelipePrado0/SpartanPort/releases"><img src="https://img.shields.io/github/downloads/FelipePrado0/SpartanPort/total?style=flat-square&amp;label=downloads&amp;color=8B0000" alt="downloads"></a>
  <a href="https://github.com/FelipePrado0/SpartanPort/releases/latest"><img src="https://img.shields.io/github/v/release/FelipePrado0/SpartanPort?display_name=release&amp;label=vers%C3%A3o&amp;style=flat-square&amp;color=8B0000" alt="versão"></a>
  <a href="https://github.com/FelipePrado0/SpartanPort/stargazers"><img src="https://img.shields.io/github/stars/FelipePrado0/SpartanPort?label=estrelas&amp;style=flat-square&amp;color=8B0000" alt="estrelas"></a>
  <a href="https://github.com/FelipePrado0/SpartanPort/issues?q=is%3Aissue+is%3Aclosed"><img src="https://img.shields.io/github/issues-closed-raw/FelipePrado0/SpartanPort?label=issues%20resolvidas&amp;style=flat-square&amp;color=8B0000" alt="issues resolvidas"></a>
  <a href="#contribuidores"><img src="https://img.shields.io/github/contributors/FelipePrado0/SpartanPort?style=flat-square&amp;label=contribuidores&amp;color=8B0000" alt="contribuidores"></a>
</p>

[English](https://github.com/FelipePrado0/SpartanPort/blob/main/README.md) | **Português (Brasil)** | [Español](https://github.com/FelipePrado0/SpartanPort/blob/main/README.es.md)

**SpartanPort** é um port não oficial para PC de **God of War III Remastered** (PlayStation 4) para Windows 10/11
e Linux.

> **Nenhum arquivo do jogo está incluído.** É preciso um dump do seu próprio PS4 (testados:
> CUSA01623 e CUSA01715, versões 01.00 e 01.02). Este projeto não tem relação com a Sony Interactive Entertainment nem com o
> Santa Monica Studio, nem é endossado por elas. God of War é marca registrada da Sony Interactive Entertainment.

<p align="center"><i>"Zeus! Your son has returned! I bring the destruction of Olympus!"</i></p>

<p align="center">
  <img src="docs/images/releases/3.4.0/launcher-home.jpg" alt="Página inicial do launcher do SpartanPort" width="720">
</p>

## Sumário

- [Requisitos de sistema](#requisitos-de-sistema)
- [Baixar e jogar](#baixar-e-jogar)
- [Linux](#linux)
- [O que funciona](#o-que-funciona)
- [Configurações](#configurações)
  - [Upscaling](#upscaling)
  - [Idioma do menu](#idioma-do-menu)
  - [Sem o launcher](#sem-o-launcher)
- [Controles](#controles)
- [Importar saves do shadPS4](#importar-saves-do-shadps4)
- [Overlays externos (Windows)](#overlays-externos-windows)
- [Solução de problemas](#solução-de-problemas)
- [Relatar um bug](#relatar-um-bug)
- [Compilar a partir do código](#compilar-a-partir-do-código)
  - [Windows](#windows)
  - [Linux (Ubuntu 24.04)](#linux-ubuntu-2404)
  - [Launcher em Rust](#launcher-em-rust)
  - [Linux (Arch Linux)](#linux-arch-linux)
- [Testes](#testes)
- [Como contribuir](#como-contribuir)
- [Como funciona](#como-funciona)
- [Créditos](#créditos)
- [Contribuidores](#contribuidores)
- [Licença](#licença)

## Requisitos de sistema

<p align="center"><img src="docs/images/system-requirements.jpg" alt="Requisitos de sistema do SpartanPort para 720p 60, 1080p 60 e 4K 60" width="900"></p>

| | Mínimo (720p 60) | Recomendado (1080p 60) | 4K 60 |
|---|---|---|---|
| CPU | 4 núcleos com AVX, Haswell ou mais nova (i5-4570, Ryzen 3 1200) | 6 núcleos / 12 threads: Ryzen 5 3600, i5-10400 ou Xeon E5 v3/v4 | Ryzen 5 5600X, i5-12400 |
| GPU | GTX 1050 Ti 4 GB / RX 570 4 GB | GTX 1660 Super / RX 580 8 GB | RTX 3070 / RX 6700 XT (FSR); nativo: RTX 3080 / RX 6800 XT |
| VRAM | 4 GB | 6 GB ou 8 GB | 10 GB ou mais |
| RAM | 8 GB + 16 GB de arquivo de paginação | 16 GB | 16 a 32 GB |
| Configurações | Sombras desligadas, motor a 60 FPS | Padrão | FSR Quality ou nativo |

Esses níveis são estimativas a partir de relatos da comunidade e da máquina de teste. Não foram
medidos em todas as placas e não garantem desempenho.

**Resultado de referência (3.4.0):** um Ryzen 5 5600X com uma Radeon RX 6700 XT e 32 GB, FPS sem
limite, câmera parada, sem upscaler e sem geração de quadros. Média de 32 lugares do jogo:

| Resolução | 3.3.0 | 3.4.0 |
|---|---|---|
| 480p | 201 FPS | 458 FPS |
| 1080p | 203 FPS | 400 FPS |
| 4K | 156 FPS | 177 FPS |

Em 4K o limite é a placa de vídeo, por isso o ganho é menor.

**Também é preciso**

- Windows 10 (1903 ou mais novo) ou Windows 11, 64 bits. No Linux, glibc 2.39 ou mais nova (veja
  [Linux](#linux)).
- Driver de vídeo com Vulkan 1.3, atualizado.
- CPU com AVX. CPUs sem MOVBE, BMI1 ou LZCNT (Ivy Bridge e anteriores, incluindo Xeon E5 v2, e
  AMD FX) rodam com instruções emuladas, cujo desempenho ainda não foi medido. Prefira Haswell
  (Xeon E5 v3) ou mais nova.
- Arquivo de paginação no C: de 16384 MB inicial e 24576 MB máximo se o jogo fechar com
  `error 1450` (veja [Solução de problemas](#solução-de-problemas)).
- SSD para o jogo e o cache de shaders. A primeira abertura prepara os shaders e os salva no disco;
  os poucos que faltarem compilam enquanto você joga.
- Sua cópia do jogo: CUSA01623 ou CUSA01715, versão 01.00 ou 01.02.

**Requisitos de recursos**

- FSR 4: AMD Radeon RX 6000 ou mais nova e Intel Arc. FSR 4.1 e XeSS: só no Windows (veja
  [Upscaling](#upscaling)).
- Geração de quadros: qualquer placa.

**Suporte limitado**

- AMD Polaris (RX 400 e RX 500, incluindo a RX 580): foi relatado um crash intermitente de
  `SurfaceFormat` ([#1181](https://github.com/FelipePrado0/SpartanPort/issues/1181)). Uma correção já
  saiu, mas ninguém a confirmou nessas placas ainda.
- Gráficos integrados Intel: crashes e erros de renderização estão em investigação.
- Placas com menos de 4 GB de VRAM podem fechar com `ErrorOutOfDeviceMemory`. Reduza a resolução
  de render.

## Baixar e jogar

Você precisa de um PC que atenda aos [requisitos de sistema](#requisitos-de-sistema) e da sua cópia
do jogo (a pasta com `eboot.bin`, `sce_module` e `sce_sys`).

**Passos**

1. Baixe o `spartanport-windows.zip` na
   [página de releases](https://github.com/FelipePrado0/SpartanPort/releases/latest).
2. Extraia numa pasta de sua escolha, por exemplo `C:\Jogos\spartanport-windows`. Não abra direto de
   dentro do zip.
3. Abra o **`SpartanPort.exe`**. Se o Windows mostrar "O Windows protegeu o computador",
   clique em **Mais informações** e depois em **Executar assim mesmo**: o programa não tem
   assinatura digital.
4. Na primeira abertura, o **Initial setup** guia você em três etapas. Em **Folders**, clique em
   **Browse…** ao lado de **Game folder** e escolha a pasta que tem o `eboot.bin`. **Graphics card** e
   **Video** (modo de tela, resolução de render e FPS) podem ficar como estão.
5. Clique em **Finish**. A **Home** passa a mostrar o seu jogo, por exemplo "CUSA01623 · v01.02".
6. Clique em **PLAY**. A primeira abertura demora mais: ela prepara o jogo e os shaders. **Esc**, ou
   **Círculo** no controle, pula os shaders, e aí eles compilam enquanto você joga.

Dá para mudar tudo depois: a pasta do jogo em **Game**, a resolução e o FPS em **Performance**, a
imagem em **Graphics**. Clique em **Save** depois de mudar.

O launcher abre em inglês, e este texto usa os nomes em inglês. Para trocar o idioma, use
**Launcher → Launcher language**.

Patches e correções já vêm incluídos e são aplicados sozinhos: a correção de texturas, pular vídeos
com X, a correção das paredes que prendem o Kratos com FPS alto e o motor a 120 FPS vêm ligados. A
correção da tela preta na abertura é sempre solicitada. Um patch só é aplicado onde a assinatura dele
corresponde, e um patch de resolução substitui a correção de texturas.

**Durante o jogo**

- **F1** no teclado, ou **R3 + L2** no controle, abre o menu do port: imagem, desempenho, controles,
  som e trapaças. Até a 3.3.0 a tecla era Insert.
- **F9** com **Direita** ou **Esquerda**, ou **R3** segurado com **R1** ou **L1**, aumenta ou diminui o
  FPS do motor de 5 em 5.

**Das próximas vezes**

- O **`Play SpartanPort.exe`** abre o jogo direto, com as configurações salvas. Dá para criar
  um atalho na área de trabalho ou adicionar à Steam em **Adicionar um jogo que não é da Steam**.
- Saves, cache de shaders e log ficam na pasta `user`, ao lado do `SpartanPort.exe`. Guarde
  essa pasta ao atualizar.
- **Launcher → Check for updates** baixa e instala a versão nova. Saves e configurações são
  mantidos.

## Linux

A versão para Linux usa o mesmo runtime nativo e o mesmo launcher. Foi testada no Arch Linux com uma
Radeon RX 7800 XT (RADV) numa sessão Wayland.

**Você precisa de:** Linux x86-64 com glibc 2.39 ou mais nova, CPU com AVX, driver Vulkan 1.3 e
seu próprio dump do jogo. A abertura do launcher é verificada em Ubuntu 24.04, Debian 13,
Fedora 42, Arch e openSUSE Tumbleweed; isso não comprova gameplay em todas as GPUs.

**Baixar e rodar**

1. Baixe `spartanport-x86_64.AppImage` na
   [página de releases](https://github.com/FelipePrado0/SpartanPort/releases/latest).
2. Na pasta do arquivo, execute:
   ```bash
   chmod +x spartanport-x86_64.AppImage
   ./spartanport-x86_64.AppImage
   ```
3. Siga o **Initial setup** para escolher a pasta do jogo e depois pressione **PLAY**.

A versão para Linux se atualiza sozinha: **Launcher → Check for updates** (ou o aviso na abertura, se
você ligar **Check for updates when the launcher opens**) baixa a versão nova do release, confere o SHA-256 e troca o arquivo. Precisa de uma pasta com
permissão de escrita; senão abre a página de releases.

- **Arquivos:** veja [onde ficam os arquivos](#configurações).
- **Pasta do update:** se o update foi dumpado separado do jogo, escolha-a em **Game → Update
  folder**. Ela é colocada por cima da pasta do jogo sem alterar nenhuma das duas.
- **Launcher → Linux:** sistema de janelas (automático, Wayland ou X11), GameMode e MangoHud. Só as
  ferramentas instaladas no sistema podem ser ligadas.
- **Steam:** **Launcher → Add to Steam** inclui "SpartanPort" como jogo de fora da
  Steam, com o ícone, as capas vertical e horizontal, o fundo da biblioteca e o logotipo feitos a
  partir das imagens do dump. Feche a Steam antes (ela reescreve os atalhos quando fecha). O botão
  também está no launcher do Windows (ainda sem teste lá).
- **Steam Deck / SteamOS (Gaming Mode):** se a Steam tentar executar o SpartanPort com Proton, abra
  **Propriedades → Compatibilidade** do atalho e selecione **Steam Linux Runtime** no lugar de Proton.
  O SpartanPort é um aplicativo nativo de Linux. Se ele não abrir com **Steam Linux Runtime**, selecione
  **Padrão** ali para usar as bibliotecas do sistema.
- **Entrada no menu:** o launcher grava `~/.local/share/applications/spartanport.desktop` ao iniciar, para ele
  e a janela do jogo mostrarem o ícone no dock; **Launcher → Linux** desliga e remove a entrada.
  Quando outra ferramenta (Gear Lever, AppImageLauncher…) já criou uma entrada que inicia o mesmo
  arquivo, ele não cria a dele e remove a que tiver criado, sem duplicar.

## O que funciona

| Recurso | Status | Onde / como ligar | Detalhes |
|---|---|---|---|
| Gameplay, menus, cutscenes | Funciona | Sempre | Vídeos H.264 |
| Áudio | Funciona | Sempre | Música, vozes e efeitos (ATRAC9, MP3) |
| Controle e teclado | Funciona | Página Controls | SDL3, os dois ao mesmo tempo, configuráveis |
| Saves e autosave | Funciona | Sempre | Lista de saves na tela, com uma foto de cada lugar e espaço para 512 saves |
| Backup e restauração de saves | Funciona | Game → Save backups | Um backup na abertura quando os saves mudaram |
| Patches de resolução e FPS | Funciona | Performance | 480p a 8K; motor de 30 a 240 FPS (120 por padrão) ou sem limite (desligado) |
| Ultrawide | Beta | Render resolution | 21:9, 32:9, 48:9, 16:10, 4:3 e telas em pé; [docs/ultrawide.md](docs/ultrawide.md) |
| Upscaling (FSR 3.1, FSR 4, FSR 4.1, TAA, XeSS) | Funciona | Graphics → Upscaling (desligado) | O que cada placa pode usar: [Upscaling](#upscaling) |
| Geração de quadros (FSR 2x, 3x, 4x) | Funciona | Graphics → Upscaling (desligada) | Qualquer placa, com ou sem upscaler, em todas as resoluções |
| Compilação de shaders em segundo plano | Funciona | Performance → Shaders (ligada) | A primeira abertura prepara os shaders; ainda pode haver uma travada na primeira vez |
| Menu no jogo | Funciona | F1 / R3+L2 | Abas abaixo |
| Contador de desempenho | Funciona | Graphics → Overlay ou F1 → Performance (ligado) | FPS, tempo de quadro, GPU, CPU, RAM, VRAM, renderizador em uso |
| Troféus | Funciona | F8 / R3+R2 | Quatro temas de notificação; [docs/TROPHIES.pt-BR.md](docs/TROPHIES.pt-BR.md) |
| Ícones de botões no jogo | Funciona | Controls (desligado) | Xbox, Nintendo ou teclado; [docs/CONTROLS.pt-BR.md](docs/CONTROLS.pt-BR.md) |
| Câmera livre | Funciona | Cheats (desligada), G / L3 no jogo | [docs/CONTROLS.pt-BR.md](docs/CONTROLS.pt-BR.md#câmera-livre) |
| Câmera Over The Shoulder, trava de alvo | Funciona | Cheats (câmera desligada, trava ligada), G / L3 e T / R3 no jogo | [docs/CONTROLS.pt-BR.md](docs/CONTROLS.pt-BR.md#câmera-over-the-shoulder) |
| New Game+ | Funciona | Uma dificuldade já terminada | Com todas as armas e melhorias, do zero, ou um jogo novo normal |
| Barras de vida e números de dano | Funciona | Graphics ou F1 → Game (desligados) | Inimigos, chefes, dano do combo |
| Renderizador nativo | Experimental | Performance → GPU data (ligado) | O jogo desenhado pelo nosso próprio renderizador; [Como funciona](#como-funciona) |
| Mods | Funciona | `.zip` na pasta `mods` | [docs/MODS.pt-BR.md](docs/MODS.pt-BR.md) |
| Linux | Funciona | [Página de releases](https://github.com/FelipePrado0/SpartanPort/releases/latest) | glibc 2.39 ou mais nova; [Linux](#linux) |

**Abas do menu no jogo**

- **Display:** modo de tela, VSync, monitor, proporção da tela, brilho e cores, e HDR.
- **Graphics:** antisserrilhamento, nitidez, upscaler, geração de quadros, efeitos, sombras, texturas,
  campo de visão e o tamanho e o lugar do HUD.
- **Performance:** limite de FPS, FPS do motor, resolução de render e opções de dados da GPU, e o
  contador de desempenho. Os números dele são o uso do próprio jogo, não do sistema inteiro.
- **Game:** idioma do menu, barras de vida dos inimigos e dos chefes, números de dano e esconder o HUD.
- **Controls:** ícones de botões, vibração, barra de luz, mouse, as câmeras livre e Over The Shoulder e
  a trava de alvo.
- **Audio:** volume e alto-falantes.
- **Cheats:** vida, magia, item e Fúria de Esparta infinitos, orbes vermelhos no máximo, QTE automático
  e multiplicadores de 0,1x a 100x para orbes e dano.
- **Menu:** manter o jogo rodando atrás do menu, a opacidade e o tamanho do menu, e informações do seu
  sistema.

A maioria das opções muda na hora. O menu marca as que precisam de **Apply and restart**. Ele segue o
idioma do launcher (veja [Idioma do menu](#idioma-do-menu)).

## Configurações

**Onde ficam os arquivos**

| O quê | Windows | Linux |
|---|---|---|
| Configurações do jogo e do menu do jogo (`spartanport.ini`) | Pasta do port | `~/.local/share/spartanport` |
| Configurações do launcher (`settings.json`) | Pasta do port | `~/.config/spartanport-launcher` |
| Saves | `user\savedata\1\<ID do jogo>\` | `~/.local/share/spartanport/user/savedata/1/<ID do jogo>/` |
| Cache de shaders | `user\cache\` | `~/.local/share/spartanport/user/cache/` |
| Log | `user\last_run.log` e `user\last_run.jsonl` | `~/.local/share/spartanport/user/` |

A pasta do port é a que tem o `SpartanPort.exe`; a `user\` fica ao lado dele. Com uma **Saves
folder** personalizada, os saves e o log vão para ela.

Aberto pelo RecompLauncher, tudo isso fica na pasta `recompdata` do jogo, no Windows e no Linux
(`SPARTAN_DATA_DIR` continua tendo prioridade quando está definida). Enquanto a `recompdata` não tem
saves, os saves de antes (`user\savedata` e os troféus) são copiados para lá uma única vez, com o
`settings.json` e o `spartanport.ini` quando a `recompdata` não tem os dela; a pasta antiga fica como
está. No Linux, um backup antigo do RecompLauncher é restaurado à mão: copie a pasta `savedata` dele
para `recompdata/user/`.

**Escala da interface:** escolha **Auto (fits the screen)** (o padrão), **1x** ou **1.5x** na
página **Launcher** e clique em **Save**. Textos, controles e layout mudam de tamanho juntos,
sem mudar a resolução do jogo. O Auto segue a escala da área de trabalho informada pelo sistema de
janelas, reduzida quando preciso para a janela de 1280 × 800 caber em 90 % do monitor, e nunca
abaixo de 1x. 1x e 1.5x são tamanhos fixos em pixels de tela.

**Performance → GPU data** (cada opção vale na próxima abertura do jogo)

| Opção | Valores | Padrão | Quando mudar |
|---|---|---|---|
| Graphics card | Automatic, ou uma das suas placas | Automatic | O jogo roda na placa integrada: escolha a dedicada |
| Native renderer | On, Off | On | Sombras ou objetos errados ou faltando: Off, que volta ao renderizador mais lento da 3.3.0. Precisa do Two-stage GPU pipeline |
| Game reads GPU data without waiting | On, Off | On | Iluminação ou objetos errados: Off (custa muito FPS) |
| Fast screen effects | On, Off | On | Um desfoque, distorção ou efeito de cor aparece esticado ou fora do lugar: Off |
| Two-stage GPU pipeline | Auto, On, Off | Auto | O jogo está instável: Off (também desliga o renderizador nativo) |
| Stream buffer memory | System RAM (cached), System RAM (uncached), GPU memory | System RAM (cached) | GPU memory volta ao comportamento de antes desta opção; a RAM do sistema pode aumentar o FPS em notebooks com NVIDIA |
| Game multisampling | Automatic, Off, On | Automatic | Linhas pretas na iluminação: Off. Para manter a multiamostragem mesmo assim: On |
| Deferred GPU readbacks | On, Off | On | Texturas ou sombras erradas: Off (pode causar travadas) |
| GPU readbacks | Relaxed, Off, Precise | Relaxed | Só quando uma correção pedir |

A multiamostragem **Automatic** usa uma única amostra nos drivers de Windows da AMD e da Intel,
inclusive em placas integradas, onde o buffer de profundidade de duas amostras desenhava linhas
pretas na iluminação (família RX 6600 e Arc), e mantém a multiamostragem nos outros (NVIDIA). O
rótulo mostra a placa e a decisão, e a linha `GPU: guest multisampling off` ou `on` no log mostra
o que foi aplicado.

### Upscaling

Escolha o upscaler e o preset de qualidade em **Graphics → Upscaling** no launcher, no menu **F1**
(**Graphics**) ou no menu **Exibição** do próprio jogo. O padrão é Off. O preset renderiza uma fração
da resolução de render, e o upscaler reconstrói a resolução completa; cada preset mostra a resolução em
que renderiza. As mudanças valem ao reiniciar (**Apply and restart** no jogo).

| Upscaler | Placas de vídeo | Sistemas | Observações |
|---|---|---|---|
| FSR 3.1 | Qualquer placa | Windows, Linux | Usado no lugar do FSR 4.1 onde ele não está disponível |
| FSR 3.1 (native HUD and text) | Qualquer placa | Windows, Linux | FSR 3.1 com o HUD e os textos desenhados na resolução completa. Mantém o jogo em 1920x1080 e ignora o preset |
| FSR 4 | AMD Radeon RX 6000 ou mais nova, Intel Arc | Windows, Linux | O modelo aberto do FSR 4, incluso |
| FSR 4.1 | AMD Radeon RX 7000 e RX 9000 (ainda não confirmado) | Windows | Precisa do runtime Vulkan do driver da AMD (`amdvkffx64.dll`, Adrenalin 26.10.1 ou mais recente). A RX 6000 só tem para DirectX 12 e usa o FSR 3.1; o menu mostra o motivo (**F1 → Graphics**) |
| TAA | Qualquer placa | Windows, Linux | Antisserrilhamento na resolução completa, sem upscaling |
| XeSS | Placas cujo driver tem os recursos do Vulkan que ele pede | Windows | O antisserrilhamento da Intel na resolução completa, sem upscaling. A biblioteca vem com o port |

A geração de quadros AMD FSR adiciona um, dois ou três quadros gerados entre os quadros do jogo (2x, 3x, 4x). Ative em
**Graphics → Upscaling** ou nos menus do jogo, com ou sem upscaler. Funciona em qualquer placa e em
todas as resoluções, e muda na hora, sem reiniciar.

### Idioma do menu

O menu F1 / R3+L2 e a janela de troféus (F8 / R3+R2) usam o idioma do launcher
(**Launcher → Launcher language**): inglês, português, espanhol, francês, alemão, italiano,
polonês, turco, indonésio, russo, tcheco, japonês, coreano e chinês. **Language**, no topo da aba **Game** do menu (e da página
**Notifications** da janela de troféus), troca os dois na hora e fica salvo em `spartanport.ini`
(`ui_language`); **Same as the launcher** volta a seguir o launcher. Os nomes dos troféus mudam junto
(o launcher grava todos os idiomas em `user/trophy_texts/`). Isso não muda o idioma do texto nem das
vozes do próprio jogo. Em árabe, o menu fica em inglês.

**Japonês, coreano e chinês** são desenhados com uma fonte já instalada no seu sistema, e nenhuma
fonte vem com o port. Sem ela, o menu fica em inglês e o log diz o motivo.

**Chinês:** selecione **简体中文** em **Launcher → Launcher language**. Sem o launcher, use
`SPARTAN_UI_LANGUAGE=zh`. O launcher prefere uma fonte CJK instalada (Microsoft YaHei UI no
Windows, Noto Sans CJK SC ou outra família CJK nos outros sistemas). O menu do jogo junta uma fonte
chinesa instalada com a fonte embutida: YaHei/SimHei no Windows, os locais comuns de Noto/WenQuanYi
no Linux ou PingFang no macOS. Nenhuma fonte extra é distribuída. Se nenhuma fonte CJK utilizável
for encontrada, o menu do jogo fica em inglês e registra o motivo no log, em vez de mostrar
quadrados no lugar dos caracteres.

### Sem o launcher

O `run.sh` e as aberturas diretas leem estas variáveis. Quando você abre pelo launcher, as
configurações salvas nele têm prioridade.

| Variável | Valores | O que define |
|---|---|---|
| `SPARTAN_GAME_DIR` | Caminho da pasta | A pasta do jogo para o `run.sh` |
| `SPARTAN_PORT_DIR` | Caminho da pasta | Um port empacotado (com `bin/`) para o launcher aberto a partir de um checkout |
| `SPARTAN_GPU_ID` | Número da placa | Graphics card |
| `SPARTAN_STREAM_MEMORY` | `cached`, `host`, `device` | Stream buffer memory |
| `SPARTAN_NO_MSAA` | `1` (desliga), `0` (liga) | Game multisampling |
| `SPARTAN_DEFERRED_READBACK` | `1`, `0` | Deferred GPU readbacks |
| `SPARTAN_NATIVE_RENDERER` | `1`, `0` | Renderizador nativo. Uma abertura direta sem esta variável usa o renderizador antigo |
| `SPARTAN_UI_LANGUAGE` | Código do idioma, por exemplo `zh` | Idioma do menu |
| `SPARTAN_KEY_MAP` | `cross=Space\|K,square=Mouse Left` | Mapeamento do teclado, com teclas alternativas depois de `\|` |
| `SPARTAN_SWITCH_ATTACKS` | `1` | Ataques de troca no L1 |
| `SPARTAN_FREE_CAMERA` | `1` | Câmera livre |
| `SPARTAN_FREE_CAMERA_LIMITS` | `yaw,pitch` em graus | Quanto a câmera livre gira |
| `SPARTAN_SHOULDER_CAMERA` | `1` | Câmera Over The Shoulder |
| `SPARTAN_TARGET_LOCK` | `1`, `0` | Trava de alvo |
| `SPARTAN_GLYPH_STYLE` | `auto`, `xbox`, `nintendo`, `keyboard` | Ícones de botões no jogo |

## Controles

Padrão; mude na tela **Controls** do launcher, seção **Keyboard & Mouse Mapping**.

| Tecla | Botão |
|---|---|
| WASD | analógico esquerdo |
| Setas | analógico direito (câmera) |
| Espaço | Xis (Cross) |
| Shift esquerdo | Círculo |
| Clique esquerdo | Quadrado |
| Clique direito | Triângulo |
| Q e E | L1 e R1 |
| R e o botão de avançar do mouse | L2 e R2 |
| Z e X | L3 e R3 |
| F | Rage of Sparta (L3 + R3) |
| C | Agarrar (L1 + Círculo) |
| O botão de voltar do mouse | Esquiva |
| 1, 2, 3, 4 | direcional: cima, direita, baixo, esquerda (armas) |
| Roda do mouse para cima e para baixo | próxima arma e arma anterior (percorre as armas do direcional); nos menus do jogo (título, pausa e Power Up) sobe e desce a seleção, e volta às armas quando você anda ou esquiva |
| Tab | Options |
| P | clique esquerdo do touchpad (modo foto) |
| Esc | clique direito do touchpad (menu de pausa) |
| F1 | menu do port (R3+L2 no controle) |
| G | liga e desliga a câmera livre ou a Over The Shoulder (um toque no L3 no controle), quando uma delas está ligada |
| T | trava de alvo da câmera Over The Shoulder (um toque no R3 no controle) |

Mais em [docs/CONTROLS.pt-BR.md](docs/CONTROLS.pt-BR.md): prompts de analógico e mira com o mouse,
teclas alternativas, controles sem touchpad, controles USB genéricos, ataques de troca, as
câmeras livre e Over The Shoulder e os ícones de botões no jogo.

## Importar saves do shadPS4

Apenas **saves deste jogo no shadPS4** são compatíveis. Saves do
RPCS3 pertencem ao jogo de PS3 e não funcionam. Use o mesmo identificador do jogo
(este exemplo usa `CUSA01623`).

1. Feche o jogo e o shadPS4. Faça backup das duas pastas de saves.
2. No diretório de dados do shadPS4, procure `user\savedata\1\CUSA01623\` nas versões
   antigas, ou `home\<user-id>\savedata\CUSA01623\` nas versões mais recentes.
3. O destino é **`user\savedata\1\CUSA01623\` ao lado de `SpartanPort.exe`**.
   Exemplo: `C:\Games\spartanport-windows\user\savedata\1\CUSA01623\`. Com uma **Saves folder**
   personalizada no launcher, use `<pasta escolhida>\savedata\1\CUSA01623\`.
4. Copie cada pasta de slot para lá, mantendo o nome e os arquivos do jogo. Não crie
   outra pasta `CUSA01623` dentro dela. Exclua o `sce_sys` interno dos dados copiados.
5. Ao lado de cada slot, crie `<nome do slot>.sce_sys` se não existir. Você pode copiar
   o `sce_sys\icon0.png` do shadPS4 para lá. **Não renomeie `param.sfo` para `param.bin`**:
   os formatos são diferentes. Preserve qualquer `param.bin` existente do port. Sem ele,
   o slot aparece pelo nome da pasta; salvar novamente no port grava os metadados e
   atualiza as informações exibidas.
6. Abra o port e selecione **Carregar jogo**. Saves com o jogo concluído também podem ser importados.

A tela de saves lista os **512 saves mais novos** e informa quantos mais antigos ficaram de fora;
eles continuam na pasta.

### Copiar saves nos dois sentidos com um script

[`tools/shadps4_saves.ps1`](tools/shadps4_saves.ps1) faz os passos acima para cada slot, e também o
caminho de volta, do port para o shadPS4. Assim dá para passar de um trecho que o port ainda não roda:
jogue-o no shadPS4 e depois traga o save de volta. Ele converte o `param.bin` e o `param.sfo` de cada
slot e mantém as datas mostradas na lista de saves.

Feche o jogo, o launcher e o shadPS4 e execute no PowerShell a partir da pasta do código do SpartanPort (a que tem `tools`; o zip da release não traz essa pasta, baixe pelo GitHub em Code > Download ZIP):

```powershell
powershell -ExecutionPolicy Bypass -File .\tools\shadps4_saves.ps1 -To ShadPS4 -Port C:\Games\spartanport-windows -ShadPS4 C:\Games\shadPS4
powershell -ExecutionPolicy Bypass -File .\tools\shadps4_saves.ps1 -To Port -Port C:\Games\spartanport-windows -ShadPS4 C:\Games\shadPS4
```

- `-Port` é a pasta com `SpartanPort.exe`, ou a sua **Saves folder** personalizada. `-ShadPS4` é a
  pasta do shadPS4, ou a pasta de usuário dele (`%APPDATA%\shadPS4` quando não é portátil).
- Slots com o mesmo nome do outro lado são substituídos; os demais ficam. Antes, os dois lados ganham
  backup: os saves do port em **Game → Save backups** (o launcher mantém os 10 mais recentes), os do
  shadPS4 em `savedata_backups` na pasta de usuário dele.
- Um slot do port só é copiado para o shadPS4 com o seu `<slot>.sce_sys\param.bin`. Um slot importado
  à mão com os passos acima pode não ter esse arquivo: carregue-o e salve uma vez no port antes.
- Se um slot for mais de 2 segundos mais novo no lado que será gravado, nada muda e o script mostra
  qual é (até 2 segundos conta como o mesmo save, porque os horários dos arquivos arredondam). Adicione
  `-Force` para substituí-lo mesmo assim.
- Um save que o shadPS4 não terminou de gravar (deixou `sce_sys\corrupted`) não é copiado: carregue-o
  no shadPS4 e salve de novo.

## Overlays externos (Windows)

O processo do jogo é **`bin\spartanport-probe.exe`**, não `SpartanPort.exe` (builds do código
usam `out\spartanport-probe.exe`). Adicione esse executável ao RTSS e ative a exibição na tela
do Afterburner. No instalador do ReShade, selecione esse executável e a API **Vulkan**.

Se o overlay continuar ausente, informe as versões do port e do overlay, a última versão
do port em que funcionou e envie `user\last_run.log`.

## Solução de problemas

Atualize primeiro para a [release mais recente](https://github.com/FelipePrado0/SpartanPort/releases/latest): muitos
problemas já estão corrigidos nela. Se o seu não estiver na lista, veja [Relatar um bug](#relatar-um-bug).

### Mensagens de erro

Abra **Support → Log**, ou o `user\last_run.log`, e procure a mensagem perto do fim.

| Mensagem no log | Causa | Solução |
|---|---|---|
| `STOP: this CPU lacks` | A CPU não tem AVX | Nenhuma: o jogo precisa de uma CPU com AVX |
| `prepare failed: expected PS4 SELF` | A pasta escolhida não é um dump preparado corretamente | Escolha a pasta com o `eboot.bin`. Se continuar, extraia o PKG de novo ou faça um dump novo |
| `cannot create ... guest memory (error 1450)` ou `cannot commit ... guest memory` | O Windows ficou sem memória virtual | Aumente o arquivo de paginação (passos abaixo) |
| `ErrorOutOfDeviceMemory` (código 23) | A placa de vídeo ficou sem memória, normalmente ao carregar uma área | Reduza a resolução de render e a **Qualidade de textura** (**Opções → Gráficos** do jogo); feche outros programas que usam a GPU |
| `SurfaceFormat: Unknown data_format` | Crash conhecido nas AMD Polaris (RX 400, RX 500) | Atualize o port e o driver da AMD e reduza a **Qualidade de textura** ou a resolução de render. Se continuar, [relate](#relatar-um-bug) com o seu log |
| `Device lost` | Crash do driver, mais comum em gráficos integrados Intel | Atualize o driver de vídeo e relate com o seu log |

**Arquivo de paginação:** pressione **Win + R**, digite `SystemPropertiesAdvanced`, vá em
Configurações de **Desempenho** → guia **Avançado** → **Memória virtual** Alterar, desmarque o
gerenciamento automático, selecione a unidade **C:**, defina um tamanho personalizado (16384 MB
inicial, 24576 MB máximo), clique em **Definir**, **OK** e reinicie o PC.

O `prepare failed` também aceita arquivos PS4 SELF em texto puro e ELF x86-64 little-endian
descompactados; segmentos SELF criptografados ou comprimidos precisam de um dump bem preparado.

### O jogo não abre

- **"O Windows protegeu o computador":** clique em **Mais informações** e depois em **Executar
  assim mesmo**. O programa não tem assinatura digital.
- **Tela preta ao abrir:** num notebook com duas placas de vídeo, escolha a dedicada em
  **Performance → Graphics card**. Se o log parar cedo, extraia o jogo de novo: uma extração com
  defeito também causa isso. Apagar o cache de shaders não é uma solução geral e deixa a próxima
  abertura mais lenta.
- **A janela fecha sem mensagem:** leia as últimas linhas de **Support → Log** e relate com o
  `user/last_run.log`.

### Gráficos

- **Sombras ou objetos errados ou faltando:** desligue **Performance → GPU data → Native renderer** e
  abra o jogo de novo. Se isso resolver, [relate](#relatar-um-bug) com o seu log e o lugar do jogo, para
  o renderizador ser corrigido.
- **Texturas coloridas ou corrompidas depois de um tempo jogando**
  ([#1059](https://github.com/FelipePrado0/SpartanPort/issues/1059)): atualize primeiro, porque isso
  vem sendo corrigido desde a 3.1.0. Se ainda acontecer, reiniciar o jogo resolve na hora; reduza a
  **Qualidade de textura** ou a resolução de render.
- **Texturas amarelas, laranjas ou brancas, ou iluminação errada:** desligue **Performance → GPU
  data → Deferred GPU readbacks** e reinicie. Isso pode causar travadas.
- **Linhas pretas na iluminação:** coloque **Performance → GPU data → Game multisampling** em **Off**.
- **Chão sumindo, Kratos caindo pelo cenário ou tela de carregamento que não termina:**
  acompanhados na [#1133](https://github.com/FelipePrado0/SpartanPort/issues/1133) e na [#1131](https://github.com/FelipePrado0/SpartanPort/issues/1131). Carregue o último checkpoint e anexe
  o seu log na issue.
- **Travadas e efeitos faltando na primeira vez que você vê uma área:** um shader que não foi
  preparado na primeira abertura compila na primeira vez e vem do cache nas próximas. Não apague o cache de shaders a menos que uma correção
  peça.
- **O overlay (RTSS, Afterburner, ReShade) não aparece:** veja
  [Overlays externos](#overlays-externos-windows).
- **Crash sempre na mesma cena:** relate com um save de antes desse ponto.

### Desempenho

- **FPS baixo com a CPU perto de 100%:** confira se **Performance → GPU data → Native renderer** está
  ligado e depois reduza a resolução de render. Se o FPS não mudar, o limite
  é a CPU: coloque o motor a 60 FPS, feche programas em segundo plano e, no notebook, ligue na
  tomada e use o modo de energia de melhor desempenho. CPUs com 4 threads ou menos são as mais
  afetadas.
- **GPU com pouco uso, ou o jogo rodando nos gráficos integrados:** escolha a placa dedicada em
  **Performance → Graphics card**. Em **Configurações → Sistema → Tela → Elementos gráficos** do
  Windows, coloque `bin\spartanport-probe.exe` em **Alto desempenho**.
- **FPS baixo em notebook com NVIDIA:** deixe **Performance → GPU data → Stream buffer memory** em
  **System RAM (cached, default)**.
- **GPU fraca:** as sombras são o que mais pesa. Desligue em **Opções → Gráficos** do jogo.
- **A geração de quadros diminui o FPS:** quem faz esse trabalho é a placa de vídeo, então uma placa
  que já está no limite pode perder quadros do jogo. Os relatos são acompanhados na
  [#1193](https://github.com/FelipePrado0/SpartanPort/issues/1193). Anexe um log com ela ligada e outro
  com ela desligada.

### Idioma e controles

- **O Idioma do jogo do launcher não muda nada:** ele só vale no primeiro início do jogo. Depois, o
  jogo restaura os próprios idiomas de texto e de falas do save de configurações, então troque no
  jogo: **Opções → Configurações de jogo → Texto de jogo** e **Opções → Áudio → Falas**.
- **Controle USB genérico não reconhecido:** configure em **Controls → Set up a controller** (veja
  [docs/CONTROLS.pt-BR.md](docs/CONTROLS.pt-BR.md#controles-usb-genéricos)).
- **Teclas fazendo coisas inesperadas:** use **Reset keyboard & mouse to defaults** na tela
  Controls.

### Linux

- **`GLIBC_2.xx not found`:** a versão para Linux precisa da glibc 2.39 ou mais nova. Atualize a
  distribuição ou [compile a partir do código](#linux-ubuntu-2404).
- **A Steam abre o SpartanPort com Proton:** selecione **Steam Linux Runtime** na compatibilidade do
  atalho (veja [Linux](#linux)).

## Relatar um bug

1. Atualize para a [release mais recente](https://github.com/FelipePrado0/SpartanPort/releases/latest)
   e teste de novo.
2. Procure nas [issues](https://github.com/FelipePrado0/SpartanPort/issues?q=is%3Aissue), abertas e
   fechadas, pela sua mensagem de erro, cena e placa de vídeo.
3. No launcher, use **Support → Report a bug**. Ele salva um zip com os logs e abre o formulário no
   GitHub; anexe o zip nele. Faça isso logo depois de fechar o jogo.
4. Informe no formulário:
   - A versão do port, a placa de vídeo e o driver, a CPU, e o ID e a versão do jogo.
   - A resolução de render, o upscaler e o renderizador em uso (nativo ou emulado).
   - Em que lugar do jogo acontece. Um save de antes do problema ajuda muito.

Sem o launcher, abra uma [issue nova](https://github.com/FelipePrado0/SpartanPort/issues/new/choose) e
anexe `user/last_run.log` e `user/last_run.jsonl`. Com uma **Saves folder** personalizada, eles ficam
nessa pasta.

Para ajuda rápida, pergunte no [Discord](https://discord.gg/WYvr634563).

## Compilar a partir do código

### Windows

Instale o [rustup](https://rustup.rs) (stable) e o Visual Studio Build Tools com a carga
"Desenvolvimento para desktop com C++"; o launcher é compilado com o cargo e não precisa de Python.
Os comandos de compilação abaixo usam MSYS2 CLANG64; os comandos do launcher identificados como
PowerShell rodam no Windows.

1. Instale o MSYS2 (`winget install MSYS2.MSYS2`) e, no terminal **MSYS2 CLANG64**, os pacotes
   listados em [packaging/windows/README.md](https://github.com/FelipePrado0/SpartanPort/blob/main/packaging/windows/README.md).
2. Clone o repositório com os submódulos e compile:

   ```bash
   git clone --recursive https://github.com/FelipePrado0/SpartanPort
   cd SpartanPort
   bash build.sh
   ```

3. Abra o launcher (no PowerShell, na pasta do projeto):

   ```powershell
   cd launcher-rust
   cargo run --release
   ```

4. Em **Game**, escolha a pasta do jogo e os patches. Ajuste **Graphics** e **Performance**,
   clique em **Save** para guardar alterações pendentes e depois em **PLAY**.

Para jogar com as configurações salvas sem abrir a janela do launcher (para um atalho ou a
Steam):

```powershell
cd launcher-rust
cargo build --release
.\target\release\spartanport-launcher.exe --play
```

Ou sem as configurações do launcher, no Git Bash ou num terminal MSYS2:

```bash
SPARTAN_GAME_DIR='D:\caminho\CUSA01623' bash run.sh
```

### Linux (Ubuntu 24.04)

Para um clone novo, execute os comandos abaixo num terminal Linux. O script de dependências
instala pacotes do sistema usando sudo e seleciona GCC 14 como compilador padrão. O launcher
precisa também do [rustup](https://rustup.rs) (stable). Ele é destinado ao Ubuntu 24.04; adapte as
dependências em outras distribuições. Se já clonou, comece na pasta do repositório e pule os
dois primeiros comandos.

```bash
git clone --recursive https://github.com/FelipePrado0/SpartanPort
cd SpartanPort
bash packaging/linux/ci-deps.sh
bash build.sh
cd launcher-rust
cargo run --release
```

Para gerar o pacote para Linux depois de compilar:

```bash
bash packaging/linux/build.sh
./dist/spartanport-x86_64.AppImage
```

O `packaging/linux/build.sh` compila o launcher em Rust sozinho. Compilar numa distribuição
mais nova pode exigir uma glibc mais nova; os builds públicos usam Ubuntu 24.04. Na pasta do
repositório, use `bash run.sh` para iniciar diretamente (ele compila o que falta e executa o exe do
launcher com `--run`), com `SPARTAN_GAME_DIR=/caminho/para/CUSA01623` para indicar a pasta do jogo.
Para as configurações salvas do launcher sem a janela, execute
`launcher-rust/target/release/spartanport-launcher --play`.

### Launcher em Rust

O launcher é escrito em Rust (`launcher-rust/`, iced) e é o único que os pacotes trazem.
Compila com o [rustup](https://rustup.rs) (stable). No Windows, instale
o Visual Studio Build Tools com a carga "Desenvolvimento para desktop com C++"; no Ubuntu,
`sudo apt-get install build-essential pkg-config libwayland-dev libxkbcommon-dev`.

```bash
cd launcher-rust
cargo run --release
```

Aberto a partir de um checkout, ele acha sozinho as ferramentas de `out/`; `SPARTAN_PORT_DIR`
aponta para um port empacotado (com `bin/`). O PLAY inicia o próprio exe do launcher com `--run`,
então nada precisa de Python.

No macOS, a `main` compila só o launcher (o PLAY ainda não tem jogo para iniciar); veja os passos em
[launcher-rust/README.md](launcher-rust/README.md#macos) (em inglês).

### Linux (Arch Linux)

O `PKGBUILD` está [aqui](packaging/linux/PKGBUILD).

Compile e instale (usando o [`yay`](https://github.com/jguer/yay) para a dependência de compilação
do AUR):

```bash
sudo pacman -S --needed base-devel git curl robin-map
yay -S --needed vulkan-memory-allocator
mkdir -p ~/spartanport-build && cd ~/spartanport-build
curl -fLO https://raw.githubusercontent.com/FelipePrado0/SpartanPort/main/packaging/linux/PKGBUILD
makepkg -si
```

Abra o launcher em **Jogos** no [menu de aplicativos](https://wiki.archlinux.org/title/Desktop_entries)
ou com `spartanport` no terminal. Opcional: `sudo pacman -S --needed gamemode mangohud`.

## Testes

Execute na raiz do repositório depois de compilar. No Windows, rode os testes C++ no terminal
MSYS2 CLANG64 depois de `source ./msys2-env.sh` e acrescente `.exe` aos programas de `out/`.

| Teste | Comando | Sistemas | Precisa do dump |
|---|---|---|---|
| Launcher em Rust | `cd launcher-rust && cargo test` | Windows, Linux | Não |
| Referência em Python | `python -m unittest discover -s tests -p "test_*.py"` | Windows, Linux | Não |
| GPU e menu | `ninja -C out/gpu perf-overlay-test warmup-inbox-test graphics-settings-test` e depois rode cada um em `out/gpu/` | Windows, Linux | Não |
| Runtime C | `bash build.sh --test` | Linux | Não |
| Idiomas do menu | `ninja -C out/gpu ui-language-test` e depois `out/gpu/ui-language-test` | Windows, Linux | Não |
| Menu em chinês | `ninja -C out/gpu chinese-ui-test` e depois `out/gpu/chinese-ui-test` | Windows, Linux | Não |
| Multiplicadores das trapaças | `ninja -C out/gpu stat-multipliers-test` e depois `out/gpu/stat-multipliers-test out/eboot.elf` | Windows, Linux | Sim |
| Imports do sistema | `out/spartanport-probe out/boot-linked.bin --app0 "<pasta do jogo>" --check-imports` | Windows, Linux | Sim |

- Os snapshots das páginas em `launcher-rust/snapshots/` são comparados pixel a pixel só no Windows.
- O código Python é a referência congelada da qual o runner em Rust foi portado; ele não é
  empacotado. `python -m unittest discover -s tests -p "test_runner_parity_doc.py"` confere que
  cada teste do runner Python tem sua linha em `docs/specs/2026-10-22-rust-runner-parity.md`,
  e `tools/runner_fixtures.py` gera as fixtures dos testes de paridade do runner em Rust.
- O `ui-language-test` confere que cada idioma do menu tem todos os textos e mantém os argumentos
  de cada formato printf. O `chinese-ui-test` pula as verificações de caracteres, com uma mensagem,
  sem uma fonte CJK instalada.
- As verificações que precisam do dump usam `out/eboot.elf` e `out/boot-linked.bin` do seu jogo
  preparado. O `--check-imports` encerra sem iniciar o gameplay.
- Outros alvos estão em [gpu/CMakeLists.txt](gpu/CMakeLists.txt).

## Como contribuir

O SpartanPort é mantido por duas pessoas no tempo livre, então toda ajuda é bem-vinda.

- **Pull requests** vão para a `main`. Mantenha cada uma com uma única mudança, diga como testou e
  rode os [testes](#testes) que cobrem a mudança.
- **Triagem de issues e revisão de PRs:** comente nas issues abertas com logs, duplicatas e
  resultados de teste, ou revise as pull requests abertas.
- **Traduções:** os textos do launcher ficam em
  [launcher-rust/assets/i18n.json](launcher-rust/assets/i18n.json).
- Nunca inclua arquivos do jogo, dumps ou outros conteúdos protegidos por direitos autorais.

## Como funciona

A parte da CPU é nativa: o executável original do jogo roda direto no processador do PC (o PS4
usa a mesma arquitetura x86-64), e um runtime escrito para este jogo substitui as bibliotecas de
sistema do PS4, sem emulação de CPU. Rodar o código do jogo direto na CPU também é como o
[shadPS4](https://github.com/shadps4-emu/shadPS4) funciona.

Desde a 3.4.0, o desenho também é nativo. O renderizador próprio do SpartanPort pega o que o motor do
jogo quer desenhar e envia direto para o Vulkan, em vez de montar antes os comandos da GPU do PS4 para
depois traduzi-los. Nas cenas que contamos, ele desenha de 99 a 100% do jogo. O port ainda usa partes do
núcleo de vídeo do shadPS4: a tradução dos shaders do jogo e os caches de texturas e de buffers, com as
correções de renderização do jogo da
[branch `eltutz` de cuesta4](https://github.com/cuesta4/shadPS4/tree/eltutz). O núcleo de vídeo também
desenha o que o renderizador nativo ainda não faz, e o jogo inteiro quando o renderizador nativo está
desligado ou não consegue iniciar.

É um fork do [port para Windows de Supermedo](https://github.com/Supermedo/bloodborne_pc) do
[bloodborne_pc de deadinside28](https://github.com/deadinside28/bloodborne_pc) (veja os
[Créditos](#créditos)).

- Os patches e os ganchos do menu (trapaças, multiplicadores, barra de vida) acham seus pontos
  por assinatura: os bytes originais em volta de cada um, onde quer que a versão do jogo tenha
  colocado esse código (`tools/make_signatures.py`). Um ponto que não é achado deixa só aquele
  patch ou gancho desligado; o jogo abre sem ele, e o log e o menu dizem o motivo.

| Parte | Onde | O que faz |
|---|---|---|
| Preparação | `launcher-rust/src/core`, `launcher-rust/src/runner` | Lê o `eboot.bin`, aplica as realocações e junta a `libc` e a `libSceFios2` do próprio jogo numa imagem |
| Loader | `src/probe.c` | Carrega a imagem, instala os ganchos conferidos (trapaças, multiplicadores, barra de vida) e inicia o código original do jogo |
| Runtime | `src/runtime_*.c` | Reimplementa as funções de sistema do PS4: memória, threads, arquivos, áudio, vídeo, controle, saves e serviços |
| Renderizador nativo | `renderer/`, `src/native_mesh_hook.h`, `gpu/shim/` | Pega os desenhos do motor do jogo e os envia para o Vulkan |
| Núcleo de vídeo | `gpu/shadps4/` | O núcleo de vídeo do shadPS4: traduz os shaders do jogo, mantém os caches de texturas e de buffers e traduz os comandos da GPU do PS4 quando o renderizador nativo está desligado, com as correções de cuesta4 para este jogo (branch `eltutz`) e as otimizações deste port (cache de shaders em segundo plano, leituras adiadas) |
| Menu do jogo | `gpu/shim/spartanport_overlay.cpp` | Menu e contador de desempenho em Dear ImGui; configurações em `gpu/shim/spartanport_settings.cpp` |
| Patches | `patches/CUSA01623.xml`, `launcher-rust/src/core` | Aplicados na memória ao iniciar, sem alterar os arquivos do jogo |
| Launcher | `launcher-rust/src/ui` | Configurações, patches, mods, controles e o botão de jogar |

O Python de `scripts/` fica como a referência congelada da qual o código Rust foi portado; ele não é mais distribuído.

Mais documentação: [mods](docs/MODS.pt-BR.md), [patches](docs/PATCHES.pt-BR.md),
[controles](docs/CONTROLS.pt-BR.md), [mapa do quadro e histórico de pesquisa de upscalers](docs/upscaler.md)
e [trabalho paralelo da GPU](docs/parallel_gpu.md).

## Créditos

Este projeto é um fork do port para Windows de Supermedo, que parte do original de deadinside28:

- **deadinside28**: [bloodborne_pc](https://github.com/deadinside28/bloodborne_pc), o port nativo
  original.
- **Supermedo** (Mohammed Albarghouthi): [bloodborne_pc para Windows](https://github.com/Supermedo/bloodborne_pc),
  o fork de onde este projeto vem.
- **cuesta4**: [fork do shadPS4 focado neste jogo](https://github.com/cuesta4/shadPS4/tree/eltutz)
  (branch `eltutz`). A renderização do jogo neste port foi construída sobre as correções dele: a regravação
  de blends da GNM, o estado de profundidade e stencil e as correções de imagens que
  compartilham memória. cuesta4 também é coautor dos patches de resolução, correção de texturas,
  120 FPS e pular vídeos (abaixo). Para jogar este jogo no shadPS4, este é o build indicado. O
  layout do HUD nas bordas em telas largas é adaptado do
  [GOW3rehooked](https://github.com/cuesta4/GOW3rehooked) de cuesta4.
- **Equipe do shadPS4**: o núcleo de vídeo do [shadPS4](https://github.com/shadps4-emu/shadPS4),
  a base sobre a qual este port foi construído. Ele ainda traduz os shaders do jogo para Vulkan e
  mantém os caches de texturas e de buffers, e desenha o jogo inteiro quando o renderizador nativo está
  desligado.
- **[WilkPrintes](https://github.com/WilkPrintes)**: criou o design e construiu o site que o
  projeto teve. Agradecimento especial por ter dado uma casa a ele.
- **IFreemz** (eFMann no GitHub): [shadPS4 Bloodborne DLSS & FSR](https://github.com/eFMann/shadPS4-Bloodborne-DLSS-FSR). A integração
  dos upscalers temporais em que o FSR 3.1 e o FSR 4 deste port se baseiam.
- **Carlos Lopez Jr. (clshortfuse) e os contribuidores do RenoDX**: [RenoDX](https://github.com/clshortfuse/renodx)
  (MIT). O mapeamento de tons, a gradação de cores, o upgrade de gradação e o AutoHDR dos vídeos do HDR
  nativo são ports em GLSL da biblioteca de shaders do RenoDX ([docs/HDR.md](docs/HDR.md); licença em
  `gpu/third_party/renodx/LICENSE`).

Patches: kvicken e cuesta4 (resolução, correção de texturas, 120 FPS e pular vídeos, a partir
dos patches de PS3 de illusion0001), publicados para o shadPS4 em
[shadps4-emu/ps4_cheats#145](https://github.com/shadps4-emu/ps4_cheats/pull/145) e adaptados a
este executável. Os patches de 144 e 240 FPS foram adaptados por Felipe Prado a partir do de 120 FPS; o de 100 FPS é
o mesmo patch com 100.
Trapaças: adaptadas dos [cheats GoldHEN](https://github.com/GoldHEN/GoldHEN_Cheat_Repository) de
Celogamez.

Também usados: [LibAtrac9](https://github.com/Thealexbarney/LibAtrac9),
[FFmpeg](https://ffmpeg.org), [SDL3](https://github.com/libsdl-org/SDL),
[Dear ImGui](https://github.com/ocornut/imgui), [sirit](https://github.com/shadps4-emu/sirit),
[magic_enum](https://github.com/Neargye/magic_enum), [miniz](https://github.com/richgel999/miniz),
[xbyak](https://github.com/herumi/xbyak),
[Vulkan Memory Allocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator),
[FSR-Vulkan](https://github.com/FireBurn/FSR-Vulkan) e o AMD FidelityFX SDK, [Q2RTX](https://github.com/FireBurn/Q2RTX) (os arquivos do
modelo aberto do FSR 4),
[MSYS2](https://www.msys2.org), [LLVM](https://llvm.org) e [Pillow](https://python-pillow.org).

## Contribuidores

<p><img src="https://img.shields.io/github/contributors/FelipePrado0/SpartanPort?style=flat-square&amp;label=contribuidores" alt="Número de contribuidores"></p>

<a href="https://github.com/FelipePrado0/SpartanPort/graphs/contributors">
  <img src="https://contrib.rocks/image?repo=FelipePrado0/SpartanPort&amp;max=200" alt="Contribuidores do SpartanPort">
</a>

A lista se atualiza sozinha. Feito com [contrib.rocks](https://contrib.rocks).

## Licença

GNU GPL v2 ou posterior ([LICENSE](https://github.com/FelipePrado0/SpartanPort/blob/main/LICENSE)). Componentes de terceiros mantêm suas licenças.
