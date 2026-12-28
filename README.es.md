<p align="center">
  <img src="packaging/icon/monogram.png" alt="SP" width="160"><br>
  <img src="docs/images/spartanport-logo.png" alt="SpartanPort" width="600">
</p>

<div align="center">
  <a href="https://trendshift.io/repositories/299469?utm_source=trendshift-badge&amp;utm_medium=badge&amp;utm_campaign=badge-trendshift-299469" target="_blank" rel="noopener noreferrer"><img src="https://trendshift.io/api/badge/trendshift/repositories/299469/daily?language=C%2B%2B" alt="FelipePrado0%2FSpartanPort | Trendshift" width="250" height="55"/></a>
  <a href="https://recomplauncher.com/game/spartanport"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" alt="Get it on RecompLauncher" height="55"></picture></a>
</div>

<p align="center">
  <a href="https://discord.gg/WYvr634563"><img src="https://img.shields.io/badge/DISCORD_OFICIAL-5865F2?style=for-the-badge&amp;logo=discord&amp;logoColor=white" alt="Unite al Discord oficial de SpartanPort" height="40"></a>
</p>

<p align="center">
  <a href="https://github.com/FelipePrado0/SpartanPort/releases"><img src="https://img.shields.io/github/downloads/FelipePrado0/SpartanPort/total?style=flat-square&amp;label=descargas&amp;color=8B0000" alt="descargas"></a>
  <a href="https://github.com/FelipePrado0/SpartanPort/releases/latest"><img src="https://img.shields.io/github/v/release/FelipePrado0/SpartanPort?display_name=release&amp;label=versi%C3%B3n&amp;style=flat-square&amp;color=8B0000" alt="versión"></a>
  <a href="https://github.com/FelipePrado0/SpartanPort/stargazers"><img src="https://img.shields.io/github/stars/FelipePrado0/SpartanPort?label=estrellas&amp;style=flat-square&amp;color=8B0000" alt="estrellas"></a>
  <a href="https://github.com/FelipePrado0/SpartanPort/issues?q=is%3Aissue+is%3Aclosed"><img src="https://img.shields.io/github/issues-closed-raw/FelipePrado0/SpartanPort?label=issues%20resueltos&amp;style=flat-square&amp;color=8B0000" alt="issues resueltos"></a>
  <a href="#colaboradores"><img src="https://img.shields.io/github/contributors/FelipePrado0/SpartanPort?style=flat-square&amp;label=colaboradores&amp;color=8B0000" alt="colaboradores"></a>
</p>

[English](https://github.com/FelipePrado0/SpartanPort/blob/main/README.md) | [Português (Brasil)](https://github.com/FelipePrado0/SpartanPort/blob/main/README.pt-BR.md) | **Español**

**SpartanPort** es un port no oficial para PC de **God of War III Remastered** (PlayStation 4) para Windows 10/11
y Linux.

> **No se incluyen archivos del juego.** Necesitás un dump de tu propia PS4 (probados: CUSA01623 y
> CUSA01715, versiones 01.00 y 01.02).
> Este proyecto no está afiliado a Sony Interactive Entertainment ni a Santa Monica Studio, ni cuenta con su respaldo.
> God of War es una marca registrada de Sony Interactive Entertainment.

<p align="center"><i>"Zeus! Your son has returned! I bring the destruction of Olympus!"</i></p>

<p align="center">
  <img src="docs/images/releases/3.4.0/launcher-home.jpg" alt="Página de inicio del launcher de SpartanPort" width="720">
</p>

## Índice

- [Requisitos del sistema](#requisitos-del-sistema)
- [Descargar y jugar](#descargar-y-jugar)
- [Linux](#linux)
- [Qué funciona](#qué-funciona)
- [Configuración](#configuración)
  - [Upscaling](#upscaling)
  - [Idioma del menú](#idioma-del-menú)
  - [Sin el launcher](#sin-el-launcher)
- [Controles](#controles)
- [Importar partidas de shadPS4](#importar-partidas-de-shadps4)
- [Overlays de terceros (Windows)](#overlays-de-terceros-windows)
- [Solución de problemas](#solución-de-problemas)
- [Reportar un bug](#reportar-un-bug)
- [Compilar desde el código fuente](#compilar-desde-el-código-fuente)
  - [Windows](#windows)
  - [Linux (Ubuntu 24.04)](#linux-ubuntu-2404)
  - [Launcher en Rust](#launcher-en-rust)
  - [Linux (Arch Linux)](#linux-arch-linux)
- [Tests](#tests)
- [Cómo contribuir](#cómo-contribuir)
- [Cómo funciona](#cómo-funciona)
- [Créditos](#créditos)
- [Colaboradores](#colaboradores)
- [Licencia](#licencia)

## Requisitos del sistema

<p align="center"><img src="docs/images/system-requirements.jpg" alt="Requisitos del sistema de SpartanPort para 720p 60, 1080p 60 y 4K 60" width="900"></p>

| | Mínimo (720p 60) | Recomendado (1080p 60) | 4K 60 |
|---|---|---|---|
| CPU | 4 núcleos con AVX, Haswell o posterior (i5-4570, Ryzen 3 1200) | 6 núcleos / 12 hilos: Ryzen 5 3600, i5-10400 o Xeon E5 v3/v4 | Ryzen 5 5600X, i5-12400 |
| GPU | GTX 1050 Ti 4 GB / RX 570 4 GB | GTX 1660 Super / RX 580 8 GB | RTX 3070 / RX 6700 XT (FSR); nativo: RTX 3080 / RX 6800 XT |
| VRAM | 4 GB | 6 GB u 8 GB | 10 GB o más |
| RAM | 8 GB + 16 GB de archivo de paginación | 16 GB | 16 a 32 GB |
| Configuración | Sombras desactivadas, motor en 60 FPS | Predeterminada | FSR Quality o nativo |

Estos niveles son estimaciones basadas en reportes de la comunidad y en el equipo de pruebas. No
se midieron en todas las placas y no garantizan el rendimiento.

**Resultado de referencia (3.4.0):** un Ryzen 5 5600X con una Radeon RX 6700 XT y 32 GB, FPS sin
límite, cámara quieta, sin upscaler y sin generación de fotogramas. Promedio de 32 lugares del juego:

| Resolución | 3.3.0 | 3.4.0 |
|---|---|---|
| 480p | 201 FPS | 458 FPS |
| 1080p | 203 FPS | 400 FPS |
| 4K | 156 FPS | 177 FPS |

En 4K el límite es la placa de video, por eso la mejora es menor.

**También se necesita**

- Windows 10 (1903 o posterior) o Windows 11, 64 bits. En Linux, glibc 2.39 o posterior (ver
  [Linux](#linux)).
- Driver de video con Vulkan 1.3, actualizado.
- CPU con AVX. Las CPU sin MOVBE, BMI1 o LZCNT (Ivy Bridge y anteriores, incluido Xeon E5 v2, y
  AMD FX) funcionan con instrucciones emuladas cuyo rendimiento todavía no se midió. Preferí
  Haswell (Xeon E5 v3) o posterior.
- Archivo de paginación en C: de 16384 MB inicial y 24576 MB máximo si el juego se cierra con
  `error 1450` (ver [Solución de problemas](#solución-de-problemas)).
- SSD para el juego y la caché de shaders. El primer inicio prepara los shaders y los guarda en el
  disco; los pocos que falten se compilan mientras jugás.
- Tu copia del juego: CUSA01623 o CUSA01715, versión 01.00 o 01.02.

**Requisitos de funciones**

- FSR 4: AMD Radeon RX 6000 o posterior e Intel Arc. FSR 4.1 y XeSS: solo en Windows (ver
  [Upscaling](#upscaling)).
- Generación de fotogramas: cualquier placa.

**Soporte limitado**

- AMD Polaris (RX 400 y RX 500, incluida la RX 580): se reportó un cierre intermitente de
  `SurfaceFormat` ([#1181](https://github.com/FelipePrado0/SpartanPort/issues/1181)). Ya salió una
  corrección, pero nadie la confirmó todavía en esas placas.
- Gráficos integrados Intel: se investigan cierres y errores de renderizado.
- Las placas con menos de 4 GB de VRAM pueden cerrarse con `ErrorOutOfDeviceMemory`. Bajá la
  resolución de render.

## Descargar y jugar

Necesitás una PC que cumpla los [requisitos del sistema](#requisitos-del-sistema) y tu copia del
juego (la carpeta con `eboot.bin`, `sce_module` y `sce_sys`).

**Pasos**

1. Descargá `spartanport-windows.zip` desde la
   [página de Releases](https://github.com/FelipePrado0/SpartanPort/releases/latest).
2. Extraelo en una carpeta a tu elección, por ejemplo `C:\Games\spartanport-windows`. No lo ejecutes
   desde dentro del zip.
3. Abrí **`SpartanPort.exe`**. Si Windows muestra "Windows protegió su PC", hacé clic en
   **Más información** y después en **Ejecutar de todas formas**: el programa no está firmado
   digitalmente.
4. En el primer inicio, **Initial setup** te guía en tres pasos. En **Folders**, hacé clic en
   **Browse…** junto a **Game folder** y elegí la carpeta que contiene `eboot.bin`. **Graphics card** y
   **Video** (modo de pantalla, resolución de render y FPS) pueden quedar como están.
5. Hacé clic en **Finish**. **Home** pasa a mostrar tu juego, por ejemplo "CUSA01623 · v01.02".
6. Hacé clic en **PLAY**. El primer inicio tarda más: prepara el juego y sus shaders. **Esc**, o
   **Círculo** en el control, omite los shaders, que entonces se compilan mientras jugás.

Podés cambiar todo después: la carpeta del juego en **Game**, la resolución y los FPS en
**Performance**, la imagen en **Graphics**. Hacé clic en **Save** después de un cambio.

El launcher se abre en inglés, y este texto usa los nombres en inglés. Para cambiar el idioma, usá
**Launcher → Launcher language**.

Los parches y correcciones vienen incluidos y se aplican solos: la corrección de texturas, saltar
videos con X, la corrección de las paredes que atrapan a Kratos con FPS altos y el motor a 120 FPS
están activados por defecto. La corrección de la pantalla negra al iniciar siempre se solicita. Un
parche se aplica solo donde coincide su firma, y un parche de resolución reemplaza la corrección de
texturas.

**Mientras jugás**

- **F1** en el teclado, o **R3 + L2** en el control, abre el menú del port: imagen, rendimiento,
  controles, sonido y trucos. Hasta la 3.3.0 la tecla era Insert.
- **F9** con **Derecha** o **Izquierda**, o **R3** mantenido con **R1** o **L1**, sube o baja los FPS
  del motor de a 5.

**La próxima vez**

- **`Play SpartanPort.exe`** inicia el juego directamente con tus ajustes guardados. Podés crear
  un acceso directo en el escritorio o agregarlo a Steam con **Agregar un juego que no es de Steam**.
- Tus partidas, la caché de shaders y el log están en la carpeta `user`, junto a
  `SpartanPort.exe`. Conservá esa carpeta cuando actualices.
- **Launcher → Check for updates** descarga e instala una versión nueva. Tus partidas y ajustes se
  conservan.

## Linux

La build de Linux ejecuta el mismo runtime nativo y el mismo launcher. Fue probada en Arch Linux con
una Radeon RX 7800 XT (RADV) en una sesión Wayland.

**Necesitás:** Linux x86-64 con glibc 2.39 o posterior, CPU con AVX, driver Vulkan 1.3 y tu
propio dump del juego. El inicio del launcher se verifica en Ubuntu 24.04, Debian 13,
Fedora 42, Arch y openSUSE Tumbleweed; esto no comprueba gameplay en todas las GPUs.

**Descargar y ejecutar**

1. Descargá `spartanport-x86_64.AppImage` desde la
   [página de Releases](https://github.com/FelipePrado0/SpartanPort/releases/latest).
2. En la carpeta del archivo, ejecutá:
   ```bash
   chmod +x spartanport-x86_64.AppImage
   ./spartanport-x86_64.AppImage
   ```
3. Seguí **Initial setup** para elegir la carpeta del juego y después presioná **PLAY**.

La versión para Linux se actualiza sola: **Launcher → Check for updates** (o el aviso al iniciar, si
activás **Check for updates when the launcher opens**) descarga la versión nueva del release, verifica su SHA-256 y reemplaza el archivo. Necesita una
carpeta con permiso de escritura; si no, abre la página de releases.

- **Archivos:** ver [dónde están los archivos](#configuración).
- **Carpeta de actualización:** si la actualización se volcó por separado del juego, elegila en
  **Game → Update folder**. Se superpone a la carpeta del juego sin modificar ninguna de las dos.
- **Launcher → Linux:** sistema de ventanas (automático, Wayland o X11), GameMode y MangoHud. Solo se
  pueden activar las herramientas instaladas en el sistema.
- **Steam:** **Launcher → Add to Steam** agrega "SpartanPort" como juego que no es de
  Steam, con el ícono, las cápsulas vertical y horizontal, el fondo de la biblioteca y el logo hechos
  a partir de las imágenes del dump. Cerrá Steam primero (reescribe sus accesos directos al salir).
  El botón también está en el launcher de Windows (aún no probado ahí).
- **Steam Deck / SteamOS (Gaming Mode):** si Steam intenta ejecutar SpartanPort con Proton, abrí
  **Propiedades → Compatibilidad** del acceso directo y seleccioná **Steam Linux Runtime** en lugar de Proton.
  SpartanPort es una aplicación nativa de Linux. Si no inicia con **Steam Linux Runtime**, seleccioná
  **Predeterminado** ahí para usar las bibliotecas del sistema.
- **Entrada de menú:** el launcher escribe `~/.local/share/applications/spartanport.desktop` al iniciar,
  para que él y la ventana del juego muestren su ícono en el dock; **Launcher → Linux** lo
  desactiva y elimina la entrada. Cuando otra herramienta (Gear Lever, AppImageLauncher…) ya creó una
  entrada que inicia el mismo archivo, no crea la suya y elimina la propia, sin duplicados.

## Qué funciona

| Función | Estado | Dónde / cómo activarla | Detalles |
|---|---|---|---|
| Gameplay, menús, cinemáticas | Funciona | Siempre | Videos H.264 |
| Audio | Funciona | Siempre | Música, voces y efectos (ATRAC9, MP3) |
| Control y teclado | Funciona | Página Controls | SDL3, ambos al mismo tiempo, remapeables |
| Partidas y autoguardado | Funciona | Siempre | Lista de partidas en pantalla, con una foto de cada lugar y espacio para 512 partidas |
| Copias y restauración de partidas | Funciona | Game → Save backups | Una copia al iniciar cuando las partidas cambiaron |
| Parches de resolución y FPS | Funciona | Performance | 480p a 8K; motor de 30 a 240 FPS (120 por defecto) o sin límite (desactivado) |
| Ultrawide | Beta | Render resolution | 21:9, 32:9, 48:9, 16:10, 4:3 y pantallas verticales; [docs/ultrawide.md](docs/ultrawide.md) |
| Upscaling (FSR 3.1, FSR 4, FSR 4.1, TAA, XeSS) | Funciona | Graphics → Upscaling (desactivado) | Qué puede usar cada placa: [Upscaling](#upscaling) |
| Generación de fotogramas (FSR 2x, 3x, 4x) | Funciona | Graphics → Upscaling (desactivada) | Cualquier placa, con o sin upscaler, en todas las resoluciones |
| Compilación de shaders en segundo plano | Funciona | Performance → Shaders (activada) | El primer inicio prepara los shaders; todavía puede haber un tirón la primera vez |
| Menú dentro del juego | Funciona | F1 / R3+L2 | Pestañas abajo |
| Overlay de rendimiento | Funciona | Graphics → Overlay o F1 → Performance (activado) | FPS, tiempo de cuadro, GPU, CPU, RAM, VRAM, renderizador en uso |
| Trofeos | Funciona | F8 / R3+R2 | Cuatro temas de notificación; [docs/TROPHIES.es.md](docs/TROPHIES.es.md) |
| Íconos de botones en el juego | Funciona | Controls (desactivado) | Xbox, Nintendo o teclado; [docs/CONTROLS.es.md](docs/CONTROLS.es.md) |
| Cámara libre | Funciona | Cheats (desactivada), G / L3 en el juego | [docs/CONTROLS.es.md](docs/CONTROLS.es.md#cámara-libre) |
| Cámara Over The Shoulder, fijado de objetivo | Funciona | Cheats (cámara desactivada, fijado activado), G / L3 y T / R3 en el juego | [docs/CONTROLS.es.md](docs/CONTROLS.es.md#cámara-over-the-shoulder) |
| New Game+ | Funciona | Una dificultad ya terminada | Con todas las armas y mejoras, desde cero, o una partida nueva normal |
| Barras de vida y números de daño | Funciona | Graphics o F1 → Game (desactivados) | Enemigos, jefes, daño del combo |
| Renderizador nativo | Experimental | Performance → GPU data (activado) | El juego dibujado por nuestro propio renderizador; [Cómo funciona](#cómo-funciona) |
| Mods | Funciona | `.zip` en la carpeta `mods` | [docs/MODS.es.md](docs/MODS.es.md) |
| Linux | Funciona | [Página de Releases](https://github.com/FelipePrado0/SpartanPort/releases/latest) | glibc 2.39 o posterior; [Linux](#linux) |

**Pestañas del menú dentro del juego**

- **Display:** modo de pantalla, VSync, monitor, relación de aspecto, brillo y colores, y HDR.
- **Graphics:** antialiasing, nitidez, upscaler, generación de fotogramas, efectos, sombras, texturas,
  campo de visión y el tamaño y el lugar del HUD.
- **Performance:** límite de FPS, FPS del motor, resolución de render y opciones de datos de la GPU, y
  el overlay de rendimiento. Sus números son el uso del propio juego, no el de todo el sistema.
- **Game:** idioma del menú, barras de vida de los enemigos y de los jefes, números de daño y ocultar
  el HUD.
- **Controls:** íconos de botones, vibración, barra de luz, mouse, las cámaras libre y Over The
  Shoulder y el fijado de objetivo.
- **Audio:** volumen y parlantes.
- **Cheats:** vida, magia, medidor de objeto y Furia de Esparta infinitos, máximo de orbes rojos, QTE
  automático y multiplicadores de 0,1x a 100x para orbes y daño.
- **Menu:** mantener el juego en marcha detrás del menú, la opacidad y el tamaño del menú, e
  información de tu sistema.

La mayoría de las opciones cambia al instante. El menú marca las que necesitan **Apply and restart**.
Sigue el idioma del launcher (ver [Idioma del menú](#idioma-del-menú)).

## Configuración

**Dónde están los archivos**

| Qué | Windows | Linux |
|---|---|---|
| Ajustes del juego y del menú dentro del juego (`spartanport.ini`) | Carpeta del port | `~/.local/share/spartanport` |
| Ajustes del launcher (`settings.json`) | Carpeta del port | `~/.config/spartanport-launcher` |
| Partidas | `user\savedata\1\<ID del juego>\` | `~/.local/share/spartanport/user/savedata/1/<ID del juego>/` |
| Caché de shaders | `user\cache\` | `~/.local/share/spartanport/user/cache/` |
| Log | `user\last_run.log` y `user\last_run.jsonl` | `~/.local/share/spartanport/user/` |

La carpeta del port es la que tiene `SpartanPort.exe`; `user\` está al lado. Con una **Saves
folder** personalizada, las partidas y el log van ahí.

Iniciado desde RecompLauncher, todo esto está en la carpeta `recompdata` del juego, en Windows y en
Linux (`SPARTAN_DATA_DIR` sigue teniendo prioridad cuando está definida). Mientras `recompdata` no
tiene partidas, las de antes (`user\savedata` y los trofeos) se copian ahí una sola vez, con
`settings.json` y `spartanport.ini` cuando `recompdata` no tiene los suyos; la carpeta vieja queda como
está. En Linux, una copia de seguridad vieja de RecompLauncher se restaura a mano: copiá su carpeta
`savedata` a `recompdata/user/`.

**Escala de la interfaz:** elegí **Auto (fits the screen)** (el valor por defecto), **1x** o
**1.5x** en la página **Launcher** y hacé clic en **Save**. Los textos, controles y el diseño
cambian de tamaño juntos, sin cambiar la resolución del juego. Auto sigue la escala del escritorio
que informa el sistema de ventanas, reducida cuando hace falta para que la ventana de 1280 × 800
entre en el 90 % del monitor, y nunca por debajo de 1x. 1x y 1.5x son tamaños fijos en píxeles de
pantalla.

**Performance → GPU data** (cada opción se aplica en el próximo inicio del juego)

| Opción | Valores | Por defecto | Cuándo cambiarla |
|---|---|---|---|
| Graphics card | Automatic, o una de tus placas | Automatic | El juego corre en la placa integrada: elegí la dedicada |
| Native renderer | On, Off | On | Sombras u objetos incorrectos o que faltan: Off, que vuelve al renderizador más lento de la 3.3.0. Necesita Two-stage GPU pipeline |
| Game reads GPU data without waiting | On, Off | On | Iluminación u objetos incorrectos: Off (cuesta muchos FPS) |
| Fast screen effects | On, Off | On | Un desenfoque, distorsión o efecto de color aparece estirado o corrido: Off |
| Two-stage GPU pipeline | Auto, On, Off | Auto | El juego está inestable: Off (también desactiva el renderizador nativo) |
| Stream buffer memory | System RAM (cached), System RAM (uncached), GPU memory | System RAM (cached) | GPU memory restaura el comportamiento anterior a esta opción; la RAM del sistema puede subir los FPS en notebooks con NVIDIA |
| Game multisampling | Automatic, Off, On | Automatic | Líneas negras en la iluminación: Off. Para mantener el multimuestreo igual: On |
| Deferred GPU readbacks | On, Off | On | Texturas o sombras incorrectas: Off (puede causar tirones) |
| GPU readbacks | Relaxed, Off, Precise | Relaxed | Solo cuando una corrección lo pida |

El multimuestreo **Automatic** usa una sola muestra en los drivers de Windows de AMD e Intel,
incluidas las integradas, donde el buffer de profundidad de 2 muestras dibujaba líneas negras en la
iluminación (familia Radeon RX 6600, Arc), y mantiene el multimuestreo en el resto (NVIDIA). La
etiqueta nombra la placa y la decisión, y la línea `GPU: guest multisampling off` u `on` del log
muestra lo que se aplicó.

### Upscaling

Elegí el upscaler y el preset de calidad en **Graphics → Upscaling** en el launcher, en el menú **F1**
(**Graphics**) o en el menú **Pantalla** del propio juego. El valor por defecto es Off. El preset
renderiza una fracción de la resolución de render y el upscaler reconstruye la resolución completa;
cada preset muestra la resolución en que renderiza. Los cambios se aplican al reiniciar (**Apply and
restart** en el juego).

| Upscaler | Placas de video | Sistemas | Notas |
|---|---|---|---|
| FSR 3.1 | Cualquier placa | Windows, Linux | Se usa en lugar de FSR 4.1 donde no está disponible |
| FSR 3.1 (native HUD and text) | Cualquier placa | Windows, Linux | FSR 3.1 con el HUD y los textos dibujados en la resolución completa. Mantiene el juego en 1920x1080 e ignora el preset |
| FSR 4 | AMD Radeon RX 6000 o posterior, Intel Arc | Windows, Linux | El modelo abierto de FSR 4, incluido |
| FSR 4.1 | AMD Radeon RX 7000 y RX 9000 (todavía no confirmado) | Windows | Necesita el runtime Vulkan del driver de AMD (`amdvkffx64.dll`, Adrenalin 26.10.1 o posterior). La RX 6000 lo tiene solo para DirectX 12 y usa FSR 3.1; el menú indica el motivo (**F1 → Graphics**) |
| TAA | Cualquier placa | Windows, Linux | Antialiasing a la resolución completa, sin upscaling |
| XeSS | Placas cuyo driver tiene las funciones de Vulkan que necesita | Windows | El antialiasing de Intel a la resolución completa, sin upscaling. Su biblioteca viene con el port |

La generación de fotogramas AMD FSR añade uno, dos o tres fotogramas generados entre los del juego (2x, 3x, 4x). Activala
en **Graphics → Upscaling** o en los menús del juego, con o sin upscaler. Funciona en cualquier placa y
en todas las resoluciones, y cambia al instante, sin reiniciar.

### Idioma del menú

El menú F1 / R3+L2 y la ventana de trofeos (F8 / R3+R2) usan el idioma del launcher
(**Launcher → Launcher language**): inglés, portugués, español, francés, alemán, italiano, polaco,
turco, indonesio, ruso, checo, japonés, coreano y chino. **Language**, arriba de la pestaña **Game** del menú (y de la página
**Notifications** de la ventana de trofeos), los cambia al instante y queda guardado en
`spartanport.ini` (`ui_language`); **Same as the launcher** vuelve a seguir al launcher. Los nombres
de los trofeos cambian con él (el launcher los escribe en todos los idiomas en `user/trophy_texts/`).
Esto no cambia el idioma del texto ni de las voces del propio juego. En árabe, el menú queda en inglés.

**Japonés, coreano y chino** se dibujan con una fuente ya instalada en tu sistema, y ninguna fuente
viene con el port. Sin ella, el menú queda en inglés y el log dice por qué.

**Chino:** seleccioná **简体中文** en **Launcher → Launcher language**. Sin el launcher, usá
`SPARTAN_UI_LANGUAGE=zh`. El launcher prefiere una fuente CJK instalada (Microsoft YaHei UI en
Windows, Noto Sans CJK SC u otra familia CJK en los demás sistemas). El menú del juego combina una
fuente china instalada con su fuente integrada: YaHei/SimHei en Windows, las ubicaciones comunes de
Noto/WenQuanYi en Linux o PingFang en macOS. No se distribuye ninguna fuente adicional. Si no se
encuentra una fuente CJK utilizable, el menú del juego queda en inglés y registra el motivo en el
log, en lugar de mostrar cuadrados en lugar de los caracteres.

### Sin el launcher

`run.sh` y los inicios directos leen estas variables. Cuando iniciás desde el launcher, sus ajustes
guardados tienen prioridad.

| Variable | Valores | Qué define |
|---|---|---|
| `SPARTAN_GAME_DIR` | Ruta de la carpeta | La carpeta del juego para `run.sh` |
| `SPARTAN_PORT_DIR` | Ruta de la carpeta | Un port empaquetado (con `bin/`) para el launcher abierto desde un checkout |
| `SPARTAN_GPU_ID` | Número de la placa | Graphics card |
| `SPARTAN_STREAM_MEMORY` | `cached`, `host`, `device` | Stream buffer memory |
| `SPARTAN_NO_MSAA` | `1` (desactiva), `0` (activa) | Game multisampling |
| `SPARTAN_DEFERRED_READBACK` | `1`, `0` | Deferred GPU readbacks |
| `SPARTAN_NATIVE_RENDERER` | `1`, `0` | Renderizador nativo. Un inicio directo sin esta variable usa el renderizador antiguo |
| `SPARTAN_UI_LANGUAGE` | Código de idioma, por ejemplo `zh` | Idioma del menú |
| `SPARTAN_KEY_MAP` | `cross=Space\|K,square=Mouse Left` | Mapeo del teclado, con teclas alternativas después de `\|` |
| `SPARTAN_SWITCH_ATTACKS` | `1` | Ataques de cambio con L1 |
| `SPARTAN_FREE_CAMERA` | `1` | Cámara libre |
| `SPARTAN_FREE_CAMERA_LIMITS` | `yaw,pitch` en grados | Cuánto gira la cámara libre |
| `SPARTAN_SHOULDER_CAMERA` | `1` | Cámara Over The Shoulder |
| `SPARTAN_TARGET_LOCK` | `1`, `0` | Fijado de objetivo |
| `SPARTAN_GLYPH_STYLE` | `auto`, `xbox`, `nintendo`, `keyboard` | Íconos de botones en el juego |

## Controles

Valores por defecto; cambialos en la página **Controls** del launcher, sección **Keyboard & Mouse Mapping**.

| Tecla | Botón |
|---|---|
| WASD | stick izquierdo |
| Flechas | stick derecho (cámara) |
| Espacio | Cruz (X) |
| Shift izquierdo | Círculo |
| Clic izquierdo | Cuadrado |
| Clic derecho | Triángulo |
| Q y E | L1 y R1 |
| R y el botón de avanzar del mouse | L2 y R2 |
| Z y X | L3 y R3 |
| F | Rage of Sparta (L3 + R3) |
| C | Agarre (L1 + Círculo) |
| El botón de retroceder del mouse | Esquivar |
| 1, 2, 3, 4 | cruceta: arriba, derecha, abajo, izquierda (armas) |
| Rueda del mouse hacia arriba y hacia abajo | arma siguiente y arma anterior (recorre las armas de la cruceta); en los menús del juego (título, pausa y Power Up) sube y baja la selección, y vuelve a las armas al caminar o esquivar |
| Tab | Options |
| P | clic del touchpad izquierdo (modo foto) |
| Esc | clic del touchpad derecho (menú de pausa) |
| F1 | el menú del port (R3+L2 en el control) |
| G | activa y desactiva la cámara libre o la Over The Shoulder (un toque de L3 en el control), cuando una de ellas está activada |
| T | fijado de objetivo de la cámara Over The Shoulder (un toque de R3 en el control) |

Más en [docs/CONTROLS.es.md](docs/CONTROLS.es.md): giros del stick y puntería con el mouse, teclas
alternativas, controles sin touchpad, controles USB genéricos, ataques de cambio, las cámaras
libre y Over The Shoulder y los íconos de botones en el juego.

## Importar partidas de shadPS4

Solo son compatibles las **partidas de shadPS4 de este juego**. Las partidas de RPCS3
son del juego de PS3 y no funcionan. Usá el mismo ID de título (este ejemplo usa `CUSA01623`).

1. Cerrá el juego y shadPS4. Hacé una copia de seguridad de ambas carpetas de partidas.
2. Buscá el origen en la carpeta de datos de shadPS4: `user\savedata\1\CUSA01623\` en versiones
   anteriores, o `home\<user-id>\savedata\CUSA01623\` en versiones más nuevas.
3. El destino es **`user\savedata\1\CUSA01623\` junto a `SpartanPort.exe`**.
   Ejemplo: `C:\Games\spartanport-windows\user\savedata\1\CUSA01623\`. Con una **Saves folder**
   personalizada en el launcher, usá `<carpeta personalizada>\savedata\1\CUSA01623\`.
4. Copiá cada carpeta de slot allí, conservando su nombre y los archivos del juego. No anides otra
   carpeta `CUSA01623`. Excluí la carpeta interna `sce_sys` del slot de los datos del juego.
5. Junto a cada slot, creá `<nombre del slot>.sce_sys` si no existe. Podés copiar allí el
   `sce_sys\icon0.png` de shadPS4. **No renombres `param.sfo` a `param.bin`**: los formatos son
   distintos. Conservá cualquier `param.bin` del port que ya exista. Sin uno, el slot aparece por el
   nombre de la carpeta; al guardar de nuevo en el port se escriben sus metadatos y se actualiza la
   información mostrada.
6. Iniciá el port y elegí **Load Game**. También se pueden importar partidas completadas.

La pantalla de partidas muestra las **512 más nuevas** e indica cuántas más antiguas quedaron fuera;
siguen en la carpeta.

### Copiar partidas en las dos direcciones con un script

[`tools/shadps4_saves.ps1`](tools/shadps4_saves.ps1) hace los pasos de arriba para cada slot, y también
el camino de vuelta, del port a shadPS4. Sirve para pasar un lugar que el port todavía no puede jugar:
lo jugás en shadPS4 y después traés la partida de vuelta. Convierte el `param.bin` y el `param.sfo` de
cada slot y conserva las fechas que muestra la lista de partidas.

Cerrá el juego, el launcher y shadPS4, y ejecutá en PowerShell desde la carpeta del código de SpartanPort (la que tiene `tools`; el zip de la release no la trae, bajala de GitHub con Code > Download ZIP):

```powershell
powershell -ExecutionPolicy Bypass -File .\tools\shadps4_saves.ps1 -To ShadPS4 -Port C:\Games\spartanport-windows -ShadPS4 C:\Games\shadPS4
powershell -ExecutionPolicy Bypass -File .\tools\shadps4_saves.ps1 -To Port -Port C:\Games\spartanport-windows -ShadPS4 C:\Games\shadPS4
```

- `-Port` es la carpeta con `SpartanPort.exe`, o tu **Saves folder** personalizada. `-ShadPS4` es la
  carpeta de shadPS4, o su carpeta de usuario (`%APPDATA%\shadPS4` si no es portable).
- Los slots con el mismo nombre del otro lado se reemplazan; los demás quedan. Antes se hace una copia
  de ambos lados: las partidas del port van a **Game → Save backups** (el launcher guarda las 10 más
  recientes), las de shadPS4 a `savedata_backups` en su carpeta de usuario.
- Un slot del port solo se copia a shadPS4 con su `<slot>.sce_sys\param.bin`. Un slot importado a
  mano con los pasos de arriba puede no tenerlo: cargalo y guardá una vez en el port antes.
- Si un slot es más de 2 segundos más nuevo del lado que se va a escribir, no se cambia nada y el
  script lo nombra (hasta 2 segundos cuenta como la misma partida, porque las horas de los archivos
  se redondean).
  Agregá `-Force` para reemplazarlo igual.
- Una partida que shadPS4 no terminó de escribir (dejó `sce_sys\corrupted`) no se copia: cargala en
  shadPS4 y guardá de nuevo.

## Overlays de terceros (Windows)

El proceso del juego es **`bin\spartanport-probe.exe`**, no `SpartanPort.exe` (las builds desde el código
fuente usan `out\spartanport-probe.exe`). Agregá ese ejecutable a RTSS y activá la visualización en pantalla
de Afterburner. En el instalador de ReShade, seleccioná ese mismo ejecutable y la API **Vulkan**.

Si el overlay sigue sin aparecer, informá las versiones del port y del overlay, la última versión del
port que funcionaba, y adjuntá `user\last_run.log`.

## Solución de problemas

Primero actualizá a la [release más reciente](https://github.com/FelipePrado0/SpartanPort/releases/latest): muchos
problemas ya están corregidos ahí. Si el tuyo no está en la lista, mirá [Reportar un bug](#reportar-un-bug).

### Mensajes de error

Abrí **Support → Log**, o `user\last_run.log`, y buscá el mensaje cerca del final.

| Mensaje en el log | Causa | Solución |
|---|---|---|
| `STOP: this CPU lacks` | La CPU no tiene AVX | Ninguna: el juego necesita una CPU con AVX |
| `prepare failed: expected PS4 SELF` | La carpeta elegida no es un dump preparado correctamente | Elegí la carpeta con `eboot.bin`. Si sigue fallando, extraé el PKG de nuevo o hacé un dump nuevo |
| `cannot create ... guest memory (error 1450)` o `cannot commit ... guest memory` | Windows se quedó sin memoria virtual | Aumentá el archivo de paginación (pasos abajo) |
| `ErrorOutOfDeviceMemory` (código 23) | La placa de video se quedó sin memoria, normalmente al cargar un área | Bajá la resolución de render y la **Calidad de texturas** (**Opciones → Gráficos** del juego); cerrá otros programas que usen la GPU |
| `SurfaceFormat: Unknown data_format` | Cierre conocido en AMD Polaris (RX 400, RX 500) | Actualizá el port y el driver de AMD y bajá la **Calidad de texturas** o la resolución de render. Si sigue pasando, [reportalo](#reportar-un-bug) con tu log |
| `Device lost` | Cierre del driver, más común en gráficos integrados Intel | Actualizá el driver de video y reportalo con tu log |

**Archivo de paginación:** **Win + R** → `SystemPropertiesAdvanced` → configuración de
**Rendimiento** → **Opciones avanzadas** → **Memoria virtual** Cambiar, desmarcá la administración
automática, seleccioná la unidad **C:**, definí un tamaño personalizado (16384 MB inicial,
24576 MB máximo), hacé clic en **Establecer**, **Aceptar** y reiniciá la PC.

`prepare failed` también acepta archivos PS4 SELF en texto plano y ELF x86-64 little-endian
desempaquetados; los segmentos SELF cifrados o comprimidos necesitan un dump bien preparado.

### El juego no abre

- **"Windows protegió su PC":** hacé clic en **Más información** y después en **Ejecutar de todas
  formas**. El programa no está firmado digitalmente.
- **Pantalla negra al iniciar:** en una notebook con dos placas de video, elegí la dedicada en
  **Performance → Graphics card**. Si el log se corta temprano, extraé el juego de nuevo: una
  extracción defectuosa también lo causa. Borrar la caché de shaders no es una solución general y
  hace más lento el próximo inicio.
- **La ventana se cierra sin mensaje:** leé las últimas líneas de **Support → Log** y reportalo
  con `user/last_run.log`.

### Gráficos

- **Sombras u objetos incorrectos o que faltan:** desactivá **Performance → GPU data → Native renderer**
  y volvé a abrir el juego. Si eso lo soluciona, [reportalo](#reportar-un-bug) con tu log y el lugar del
  juego, para que se corrija el renderizador.
- **Texturas de colores o corruptas después de un rato de juego**
  ([#1059](https://github.com/FelipePrado0/SpartanPort/issues/1059)): actualizá primero, porque esto se
  viene corrigiendo desde la 3.1.0. Si sigue pasando, reiniciar el juego lo soluciona en el momento;
  bajá la **Calidad de texturas** o la resolución de render.
- **Texturas amarillas, naranjas o blancas, o iluminación incorrecta:** desactivá **Performance →
  GPU data → Deferred GPU readbacks** y reiniciá. Puede causar tirones.
- **Líneas negras en la iluminación:** poné **Performance → GPU data → Game multisampling** en **Off**.
- **Falta el piso, Kratos cae a través del escenario o la pantalla de carga no termina:** seguidos
  en [#1133](https://github.com/FelipePrado0/SpartanPort/issues/1133) y [#1131](https://github.com/FelipePrado0/SpartanPort/issues/1131). Cargá el último checkpoint y adjuntá tu log en el issue.
- **Tirones y efectos que faltan la primera vez que ves un área:** un shader que no se
  preparó en el primer inicio se compila la primera vez y sale de la caché en las siguientes. No borres la caché de shaders salvo que una
  corrección lo pida.
- **El overlay (RTSS, Afterburner, ReShade) no aparece:** ver
  [Overlays de terceros](#overlays-de-terceros-windows).
- **Cierre siempre en la misma escena:** reportalo con una partida guardada de antes de ese punto.

### Rendimiento

- **FPS bajos con la CPU cerca del 100%:** revisá que **Performance → GPU data → Native renderer** esté
  activado y después bajá la resolución de render. Si los FPS no cambian, el
  límite es la CPU: poné el motor en 60 FPS, cerrá programas en segundo plano y, en una notebook,
  conectala a la corriente y usá el modo de energía de máximo rendimiento. Las CPU con 4 hilos o
  menos son las más afectadas.
- **Poco uso de la GPU, o el juego corre en los gráficos integrados:** elegí la placa dedicada en
  **Performance → Graphics card**. En **Configuración → Sistema → Pantalla → Gráficos** de Windows,
  poné `bin\spartanport-probe.exe` en **Alto rendimiento**.
- **FPS bajos en una notebook con NVIDIA:** dejá **Performance → GPU data → Stream buffer memory**
  en **System RAM (cached, default)**.
- **GPU débil:** las sombras son lo que más pesa. Desactivalas en **Opciones → Gráficos** del juego.
- **La generación de fotogramas baja los FPS:** ese trabajo lo hace la placa de video, así que una placa
  que ya está al límite puede perder cuadros del juego. Los reportes se siguen en
  [#1193](https://github.com/FelipePrado0/SpartanPort/issues/1193). Adjuntá un log con ella activada y
  otro con ella desactivada.

### Idioma y controles

- **El Idioma del juego del launcher no cambia nada:** solo se usa en el primer inicio del juego.
  Después, el juego restaura sus propios idiomas de texto y de diálogos desde su partida de ajustes,
  así que cambialos en el juego: **Opciones → Ajustes de juego → Texto del juego** y
  **Opciones → Audio → Diálogos**.
- **Un control USB genérico no se detecta:** configuralo en **Controls → Set up a controller** (ver
  [docs/CONTROLS.es.md](docs/CONTROLS.es.md#controles-usb-genéricos)).
- **Las teclas no hacen lo esperado:** usá **Reset keyboard & mouse to defaults** en la página
  Controls.

### Linux

- **`GLIBC_2.xx not found`:** la versión para Linux necesita glibc 2.39 o posterior. Actualizá la distribución
  o [compilá desde el código fuente](#linux-ubuntu-2404).
- **Steam abre SpartanPort con Proton:** seleccioná **Steam Linux Runtime** en la compatibilidad del
  acceso directo (ver [Linux](#linux)).

## Reportar un bug

1. Actualizá a la [release más reciente](https://github.com/FelipePrado0/SpartanPort/releases/latest)
   y probá de nuevo.
2. Buscá en los [issues](https://github.com/FelipePrado0/SpartanPort/issues?q=is%3Aissue), abiertos y
   cerrados, tu mensaje de error, escena y placa de video.
3. En el launcher, usá **Support → Report a bug**. Guarda un zip con los logs y abre el formulario en
   GitHub; adjuntá el zip ahí. Hacelo justo después de cerrar el juego.
4. Indicá en el formulario:
   - La versión del port, la placa de video y el driver, la CPU, y el ID y la versión del juego.
   - La resolución de render, el upscaler y el renderizador en uso (nativo o emulado).
   - En qué lugar del juego pasa. Una partida guardada de antes del problema ayuda mucho.

Sin el launcher, abrí un [issue nuevo](https://github.com/FelipePrado0/SpartanPort/issues/new/choose) y
adjuntá `user/last_run.log` y `user/last_run.jsonl`. Con una **Saves folder** personalizada, están en
esa carpeta.

Para ayuda rápida, preguntá en el [Discord](https://discord.gg/WYvr634563).

## Compilar desde el código fuente

### Windows

Instalá [rustup](https://rustup.rs) (stable) y Visual Studio Build Tools con la carga "Desarrollo
para el escritorio con C++"; el launcher se compila con cargo y no necesita Python. Los comandos de
compilación siguientes usan MSYS2 CLANG64; los comandos del launcher marcados como PowerShell se
ejecutan en Windows.

1. Instalá MSYS2 (`winget install MSYS2.MSYS2`) y, en la consola **MSYS2 CLANG64**, los paquetes
   listados en [packaging/windows/README.md](https://github.com/FelipePrado0/SpartanPort/blob/main/packaging/windows/README.md).
2. Cloná el repositorio con sus submódulos y compilá:

   ```bash
   git clone --recursive https://github.com/FelipePrado0/SpartanPort
   cd SpartanPort
   bash build.sh
   ```

3. Iniciá el launcher (en PowerShell, en la carpeta del proyecto):

   ```powershell
   cd launcher-rust
   cargo run --release
   ```

4. En **Game**, elegí la carpeta del juego y los parches. Ajustá **Graphics** y **Performance**,
   hacé clic en **Save** para guardar cambios pendientes y después en **PLAY**.

Para jugar con los ajustes guardados sin abrir la ventana del launcher (para un acceso directo o
Steam):

```powershell
cd launcher-rust
cargo build --release
.\target\release\spartanport-launcher.exe --play
```

O sin los ajustes del launcher, desde Git Bash o una terminal MSYS2:

```bash
SPARTAN_GAME_DIR='D:\ruta\CUSA01623' bash run.sh
```

### Linux (Ubuntu 24.04)

Para un clon nuevo, ejecutá los comandos siguientes en una terminal Linux. El script de
dependencias instala paquetes del sistema con sudo y selecciona GCC 14 como compilador
predeterminado. El launcher necesita además [rustup](https://rustup.rs) (stable). Está destinado a
Ubuntu 24.04; adaptá las dependencias en otras distribuciones. Si ya clonaste, empezá en la carpeta
del repositorio y omití los dos primeros comandos.

```bash
git clone --recursive https://github.com/FelipePrado0/SpartanPort
cd SpartanPort
bash packaging/linux/ci-deps.sh
bash build.sh
cd launcher-rust
cargo run --release
```

Para generar el paquete para Linux después de compilar:

```bash
bash packaging/linux/build.sh
./dist/spartanport-x86_64.AppImage
```

`packaging/linux/build.sh` compila el launcher en Rust por su cuenta. Compilar en una distribución
más nueva puede requerir una glibc más nueva; las builds públicas usan Ubuntu 24.04. En la carpeta
del repositorio, usá `bash run.sh` para iniciar directamente (compila lo que falta y ejecuta el exe
del launcher con `--run`), con `SPARTAN_GAME_DIR=/ruta/a/CUSA01623` para indicar la carpeta del
juego. Para los ajustes guardados del launcher sin la ventana, ejecutá
`launcher-rust/target/release/spartanport-launcher --play`.

### Launcher en Rust

El launcher está escrito en Rust (`launcher-rust/`, iced) y es el único que traen los paquetes.
Compila con [rustup](https://rustup.rs) (stable). En Windows, instalá Visual Studio Build Tools con
la carga "Desarrollo para el escritorio con C++"; en Ubuntu,
`sudo apt-get install build-essential pkg-config libwayland-dev libxkbcommon-dev`.

```bash
cd launcher-rust
cargo run --release
```

Abierto desde un checkout, encuentra solo las herramientas de `out/`; `SPARTAN_PORT_DIR` lo apunta
a un port empaquetado (con `bin/`). PLAY inicia el propio exe del launcher con `--run`, así que
nada necesita Python.

En macOS, `main` compila solo el launcher (PLAY todavía no tiene juego para iniciar); mirá los pasos en
[launcher-rust/README.md](launcher-rust/README.md#macos) (en inglés).

### Linux (Arch Linux)

El `PKGBUILD` está [aquí](packaging/linux/PKGBUILD).

Compilá e instalá (con [`yay`](https://github.com/jguer/yay) para la dependencia de compilación del
AUR):

```bash
sudo pacman -S --needed base-devel git curl robin-map
yay -S --needed vulkan-memory-allocator
mkdir -p ~/spartanport-build && cd ~/spartanport-build
curl -fLO https://raw.githubusercontent.com/FelipePrado0/SpartanPort/main/packaging/linux/PKGBUILD
makepkg -si
```

Abrí el launcher en **Juegos** en tu [menú de aplicaciones](https://wiki.archlinux.org/title/Desktop_entries)
o con `spartanport` en la terminal. Opcional: `sudo pacman -S --needed gamemode mangohud`.

## Tests

Ejecutá desde la raíz del repositorio después de compilar. En Windows, corré los tests C++ en la
consola MSYS2 CLANG64 después de `source ./msys2-env.sh` y agregá `.exe` a los programas de `out/`.

| Test | Comando | Sistemas | Necesita el dump |
|---|---|---|---|
| Launcher en Rust | `cd launcher-rust && cargo test` | Windows, Linux | No |
| Referencia en Python | `python -m unittest discover -s tests -p "test_*.py"` | Windows, Linux | No |
| GPU y menú | `ninja -C out/gpu perf-overlay-test warmup-inbox-test graphics-settings-test` y después ejecutá cada uno en `out/gpu/` | Windows, Linux | No |
| Runtime C | `bash build.sh --test` | Linux | No |
| Idiomas del menú | `ninja -C out/gpu ui-language-test` y después `out/gpu/ui-language-test` | Windows, Linux | No |
| Menú en chino | `ninja -C out/gpu chinese-ui-test` y después `out/gpu/chinese-ui-test` | Windows, Linux | No |
| Multiplicadores de trucos | `ninja -C out/gpu stat-multipliers-test` y después `out/gpu/stat-multipliers-test out/eboot.elf` | Windows, Linux | Sí |
| Imports del sistema | `out/spartanport-probe out/boot-linked.bin --app0 "<carpeta del juego>" --check-imports` | Windows, Linux | Sí |

- Los snapshots de las páginas en `launcher-rust/snapshots/` se comparan píxel a píxel solo en Windows.
- El código Python es la referencia congelada de la que se portó el runner en Rust; no se
  empaqueta. `python -m unittest discover -s tests -p "test_runner_parity_doc.py"` comprueba que
  cada test del runner en Python tiene su fila en `docs/specs/2026-10-22-rust-runner-parity.md`,
  y `tools/runner_fixtures.py` genera los fixtures de los tests de paridad del runner en Rust.
- `ui-language-test` comprueba que cada idioma del menú tenga todos los textos y conserve los
  argumentos de cada formato printf. `chinese-ui-test` omite sus verificaciones de caracteres, con un
  mensaje, sin una fuente CJK instalada.
- Las verificaciones que necesitan el dump usan `out/eboot.elf` y `out/boot-linked.bin` de tu juego
  preparado. `--check-imports` termina sin iniciar el gameplay.
- Hay más targets en [gpu/CMakeLists.txt](gpu/CMakeLists.txt).

## Cómo contribuir

SpartanPort lo mantienen dos personas en su tiempo libre, así que toda ayuda es bienvenida.

- **Pull requests** van a `main`. Mantené cada una con un solo cambio, contá cómo lo probaste y
  ejecutá los [tests](#tests) que lo cubren.
- **Triage de issues y revisión de PRs:** comentá en los issues abiertos con logs, duplicados y
  resultados de pruebas, o revisá las pull requests abiertas.
- **Traducciones:** los textos del launcher están en
  [launcher-rust/assets/i18n.json](launcher-rust/assets/i18n.json).
- Nunca agregues archivos del juego, dumps u otros contenidos con derechos de autor.

## Cómo funciona

La parte de la CPU es nativa: el ejecutable original del juego corre directamente en el procesador
de la PC (la PS4 usa la misma arquitectura x86-64), y un runtime escrito para este juego reemplaza
las bibliotecas del sistema de la PS4, sin emulación de CPU. Ejecutar el código del juego
directamente en la CPU es también como funciona [shadPS4](https://github.com/shadps4-emu/shadPS4).

Desde la 3.4.0, el dibujado también es nativo. El renderizador propio de SpartanPort toma lo que el
motor del juego quiere dibujar y lo envía directamente a Vulkan, en vez de armar antes los comandos de
la GPU de la PS4 para después traducirlos. En las escenas que contamos, dibuja del 99 al 100% del juego.
El port todavía usa partes del video core de shadPS4: la traducción de los shaders del juego y las
cachés de texturas y de buffers, con las correcciones de renderizado del juego de la
[rama `eltutz` de cuesta4](https://github.com/cuesta4/shadPS4/tree/eltutz). El video core también dibuja
lo que el renderizador nativo todavía no hace, y el juego entero cuando el renderizador nativo está
desactivado o no puede iniciar.

Es un fork del [port para Windows de Supermedo](https://github.com/Supermedo/bloodborne_pc) de
[bloodborne_pc de deadinside28](https://github.com/deadinside28/bloodborne_pc) (ver
[Créditos](#créditos)).

- Los parches y los hooks dentro del juego (trucos, multiplicadores, barra de vida) encuentran sus
  sitios por firma: los bytes originales alrededor de cada uno, donde sea que una versión haya
  colocado ese código (`tools/make_signatures.py`). Si no se encuentra un sitio, solo ese parche o
  hook queda desactivado; el juego inicia sin él, y el log y el menú explican por qué.

| Parte | Dónde | Qué hace |
|---|---|---|
| Preparación | `launcher-rust/src/core`, `launcher-rust/src/runner` | Lee `eboot.bin`, aplica sus relocaciones y enlaza las `libc` y `libSceFios2` propias del juego en una sola imagen |
| Loader | `src/probe.c` | Carga la imagen, instala los hooks validados (trucos, multiplicadores, barra de vida) e inicia el código original del juego |
| Runtime | `src/runtime_*.c` | Reimplementa las funciones del sistema de la PS4: memoria, hilos, archivos, audio, video, control, partidas y servicios |
| Renderizador nativo | `renderer/`, `src/native_mesh_hook.h`, `gpu/shim/` | Toma los dibujos del motor del juego y los envía a Vulkan |
| Video core | `gpu/shadps4/` | El video core de shadPS4: traduce los shaders del juego, mantiene las cachés de texturas y de buffers y traduce los comandos de la GPU de la PS4 cuando el renderizador nativo está desactivado, con las correcciones de cuesta4 para este juego (rama `eltutz`) y el trabajo de velocidad de este port (caché de shaders en segundo plano, lecturas diferidas) |
| Menú dentro del juego | `gpu/shim/spartanport_overlay.cpp` | El menú Dear ImGui y el overlay de rendimiento; ajustes en `gpu/shim/spartanport_settings.cpp` |
| Parches | `patches/CUSA01623.xml`, `launcher-rust/src/core` | Se aplican en memoria al iniciar, sin modificar los archivos del juego |
| Launcher | `launcher-rust/src/ui` | Ajustes, parches, mods, controles y el botón de jugar |

El Python de `scripts/` se conserva como la referencia congelada de la que se portó el código Rust; ya no se distribuye.

Más documentación: [mods](docs/MODS.es.md), [parches](docs/PATCHES.es.md),
[controles](docs/CONTROLS.es.md), [mapa de cuadros e historial de investigación de escaladores](docs/upscaler.md)
y [trabajo paralelo de GPU](docs/parallel_gpu.md).

## Créditos

Este proyecto es un fork del port para Windows de Supermedo, que se basa en el original de
deadinside28:

- **deadinside28**: [bloodborne_pc](https://github.com/deadinside28/bloodborne_pc), el port nativo
  original.
- **Supermedo** (Mohammed Albarghouthi): [bloodborne_pc para Windows](https://github.com/Supermedo/bloodborne_pc),
  el fork del que proviene este proyecto.
- **cuesta4**: [fork de shadPS4 enfocado en este juego](https://github.com/cuesta4/shadPS4/tree/eltutz)
  (rama `eltutz`). El renderizado del juego en este port se construyó sobre sus correcciones: la reescritura
  del blend GNM, el estado de depth/stencil y el aliasing de imágenes. cuesta4 también es coautor de
  los parches de resolución, corrección de texturas, 120 FPS y saltar videos (abajo). Si jugás en
  shadPS4, esta es la build a usar para este juego. El layout del HUD en los bordes en pantallas
  anchas está adaptado de su [GOW3rehooked](https://github.com/cuesta4/GOW3rehooked).
- **Equipo de shadPS4**: el video core de [shadPS4](https://github.com/shadps4-emu/shadPS4), la
  base sobre la que se construyó este port. Todavía traduce los shaders del juego a Vulkan y mantiene las
  cachés de texturas y de buffers, y dibuja el juego entero cuando el renderizador nativo está
  desactivado.
- **[WilkPrintes](https://github.com/WilkPrintes)**: diseñó y construyó el sitio web que
  tuvo el proyecto. Un agradecimiento especial por haberle dado un hogar.
- **IFreemz** (eFMann en GitHub): [shadPS4 Bloodborne DLSS & FSR](https://github.com/eFMann/shadPS4-Bloodborne-DLSS-FSR). La integración
  de los upscalers temporales en que se basan FSR 3.1 y FSR 4 de este port.
- **Carlos Lopez Jr. (clshortfuse) y los colaboradores de RenoDX**: [RenoDX](https://github.com/clshortfuse/renodx)
  (MIT). El mapeo de tonos, la gradación de color, la mejora de gradación y el AutoHDR de los videos del
  HDR nativo son ports en GLSL de la biblioteca de shaders de RenoDX ([docs/HDR.md](docs/HDR.md);
  licencia en `gpu/third_party/renodx/LICENSE`).

Parches: kvicken y cuesta4 (resolución, corrección de texturas, 120 FPS y saltar videos, sobre los
parches de PS3 de illusion0001), publicados para shadPS4 en
[shadps4-emu/ps4_cheats#145](https://github.com/shadps4-emu/ps4_cheats/pull/145) y adaptados a este
ejecutable. Los parches de 144 y 240 FPS fueron adaptados por Felipe Prado a partir del de 120 FPS; el de 100 FPS es
el mismo parche con 100.
Trucos: adaptados de los [GoldHEN cheats](https://github.com/GoldHEN/GoldHEN_Cheat_Repository) de
Celogamez.

También se usan: [LibAtrac9](https://github.com/Thealexbarney/LibAtrac9), [FFmpeg](https://ffmpeg.org),
[SDL3](https://github.com/libsdl-org/SDL), [Dear ImGui](https://github.com/ocornut/imgui),
[sirit](https://github.com/shadps4-emu/sirit), [magic_enum](https://github.com/Neargye/magic_enum),
[miniz](https://github.com/richgel999/miniz), [xbyak](https://github.com/herumi/xbyak),
[Vulkan Memory Allocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator),
[FSR-Vulkan](https://github.com/FireBurn/FSR-Vulkan) y el AMD FidelityFX SDK, [Q2RTX](https://github.com/FireBurn/Q2RTX) (los archivos
del modelo abierto de FSR 4),
[MSYS2](https://www.msys2.org), [LLVM](https://llvm.org) y [Pillow](https://python-pillow.org).

## Colaboradores

<p><img src="https://img.shields.io/github/contributors/FelipePrado0/SpartanPort?style=flat-square&amp;label=colaboradores" alt="Cantidad de colaboradores"></p>

<a href="https://github.com/FelipePrado0/SpartanPort/graphs/contributors">
  <img src="https://contrib.rocks/image?repo=FelipePrado0/SpartanPort&amp;max=200" alt="Colaboradores de SpartanPort">
</a>

La lista se actualiza sola. Hecho con [contrib.rocks](https://contrib.rocks).

## Licencia

GNU GPL v2 o posterior ([LICENSE](https://github.com/FelipePrado0/SpartanPort/blob/main/LICENSE)). Los componentes de terceros conservan sus propias
licencias.
