# spirit-tracks-recomp

Port nativo para PC de *The Legend of Zelda: Spirit Tracks* (Nintendo DS) mediante
**recompilación estática**: el código ARM del juego se traduce a C y se compila como un
programa nativo, junto con un *runtime* que sustituye al hardware de la DS.

> **Este repositorio no contiene nada del juego.** Solo hay herramientas. Cada persona
> usa su propio volcado de la ROM, y todo lo que se extrae o se genera a partir de ella
> va a `build/`, `gen/` y `dist/`, que git ignora. No subas la ROM ni esas carpetas.

Proyecto de aficionados, no oficial: no está afiliado a Nintendo ni cuenta con su apoyo.

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

## Cómo jugar

1. Descarga de [Releases](https://github.com/fmercado24/Spirit-Tracks-Recomp/releases)
   `Spirit-Tracks-Recomp-…-Windows-x64.zip` o, en Linux, `…-Linux-x64.tar.gz`, y
   descomprímelo.
2. Abre `spirit-tracks.exe` (en Linux, `spirit-tracks`) y elige tu copia del juego: la
   ROM europea o la de Estados Unidos (ver *ROM compatible*). El programa reconoce cuál
   es. La partida se guarda a su lado.
3. F1 abre el menú (gráficos, controles, red local...). El resto está en `LEEME.txt`.

El juego sale en inglés, francés, alemán, italiano o español con la versión europea, y en
inglés, francés o español con la de Estados Unidos: de serie, el idioma del ordenador (o
inglés), y se cambia en F1 > Sistema o en los ajustes de RecompLauncher. Otros idiomas se
añaden con paquetes de idioma (ver *Paquetes de idioma*). El menú F1, la primera pantalla y
los avisos del port están en español, inglés y portugués (F1 > Sistema > Idioma del menú).

La versión de Linux funciona en cualquier Linux de 64 bits con glibc 2.35 o más nueva
(Ubuntu 22.04, Debian 12, Fedora 36, SteamOS 3.5...), con X11 o Wayland. Por ahora solo
está probada en Ubuntu (WSL).

**Con [RecompLauncher](https://recomplauncher.com)**: cada release lleva su
`recomplauncher.json`, así que el launcher instala el juego desde este repositorio en
Windows y en Linux, comprueba la ROM, abre el juego con ella y tiene en su página los
ajustes principales (idioma, pantalla, gráficos, controles, velocidad de Link, sonido).
Todo lo que el juego escribe va a la carpeta `recompdata` (ver *Opciones del programa*).

**English.** A native PC port of *The Legend of Zelda: Spirit Tracks* (Nintendo DS,
European and US releases) made by static recompilation: the game's ARM code is translated
to C and built together with a runtime on top of melonDS. No game data is included: you
need your own dump of the ROM, and the build extracts and generates everything from it
into folders git ignores. Windows and Linux builds are on the
[Releases](https://github.com/fmercado24/Spirit-Tracks-Recomp/releases) page; one program
runs the European ROM (BKIP) and the US ROM (BKIE), telling them apart by the ROM's header,
and each one carries a `recomplauncher.json`, so it can also be installed with
[RecompLauncher](https://recomplauncher.com). The game runs in English, French, German,
Italian or Spanish (the US release: English, French or Spanish; your computer's language
by default; F1 > Sistema > Idioma del juego, or the launcher's settings). Other languages
can be added with language packs, plain text files made from your own ROM with
`tools/langpack.py` (see *Paquetes de idioma*). The port's F1 menu, first screen and
messages are in Spanish, English or Portuguese. The
documentation is in Spanish; the build steps are under *Compilar y jugar en Ubuntu / WSL*,
*Versión para Windows* and *Versión para Linux*. Licence: GPL-3.0.

## ROM compatible

| Versión              | Código | Tamaño                     | CRC32      | SHA-1                                      |
|----------------------|--------|----------------------------|------------|--------------------------------------------|
| Europa rev 0         | BKIP   | 134.217.728 bytes (128 MB) | `84aa2400` | `9e99cc803a14ce038eb908db585431f8254f09ee` |
| Estados Unidos rev 0 | BKIE   | 134.217.728 bytes (128 MB) | `38392357` | `1f0921b5e99db9d92d24710f1b004e4f3c997b73` |

El mismo programa lleva el código de las dos versiones ya recompilado y usa el de la ROM
que se le da: lo reconoce por el código del juego y la suma de comprobación de la
cabecera. En el PC del jugador no se recompila nada. Las partidas (`.sav`) de una versión
sirven en la otra. La red local y el cooperativo solo juntan copias de la misma versión.
La versión japonesa (BKIJ) todavía no funciona: cambian unas 870 funciones.

Con una ROM que no puede usar, el programa dice por qué (no es una ROM de DS, es otro
juego, es otra versión, o es Spirit Tracks con el código cambiado: un hack o un volcado
defectuoso, que se ve en el CRC32 del código) y qué versiones sirven. RecompLauncher lo
comprueba al instalar con `--check-rom` (ver *Opciones del programa*).

**Cómo se añade una versión** (`tools/recomp/regions.py`): el mapa de funciones del
proyecto de decompilación es el de la europea. Para otra versión, cada función se busca
en su código con las direcciones y los saltos enmascarados (primero donde se espera,
luego en una ventana alrededor); las que no se encuentran se colocan entre sus vecinas.
Los datos se ubican por votos de las cargas de direcciones de las funciones encontradas.
Cada reubicación se comprueba en la ROM nueva (el salto decodificado, la palabra cargada)
y la que no cuadra se deja fuera. Con la de Estados Unidos: 32.517 de 32.520 funciones
idénticas, 3 colocadas entre vecinas; de 95.711 llamadas, 60 fuera (todas dentro de las
funciones cifradas de DS Protect), y de 78.185 cargas, 12. Salen `build/config/usa/` (el
mapa) y `addrmap.json`, con el que el recompilador traslada a la otra versión los ganchos
de `tools/recomp/hooks.py` y las direcciones que usa el runtime (`RT_GAME_ADDRS` en
`runtime/recomp.h`). Las funciones generadas se llaman `f_<versión>_<módulo>_<dirección>`
y cada versión tiene su tabla de módulos (`RProgram`, en `gen/<versión>/dispatch.c`).

## Estado

- [x] Verificación y extracción de la ROM (`tools/ndsrom.py`)
- [x] Mapa de funciones: 32.479 funciones en 117 módulos (`tools/fetch_decomp_config.sh`)
- [x] Versiones europea y estadounidense en el mismo programa, que elige la de la ROM
      (`tools/recomp/regions.py` hace el mapa de la otra a partir del europeo)
- [x] Recompilador ARM/Thumb → C (`tools/recomp/`): 1,13 millones de instrucciones
- [x] Runtime sobre melonDS: memoria, interrupciones, DMA, temporizadores, hilos, BIOS
- [x] Gráficos 2D y 3D, entrada (ratón como lápiz táctil, teclado, mando)
- [x] Arranque, intro, título, menús, creación de partida y primer mapa 3D
- [x] Guardado en `.sav` junto a la ROM
- [x] Menú F1: gráficos, pantallas, controles, juego, sonido, sistema (`spirit-tracks.ini`)
- [x] 3D por GPU (OpenGL / compute) en alta resolución, texturas xBRZ, paquetes de texturas
- [x] Textos, menús e iconos (las capas 2D) suavizados con xBRZ en la GPU, a la resolución interna
- [x] Build para Windows (`tools/build_windows.sh`): un `.exe` sin DLLs, probado en Windows con una RTX 4070
- [x] Pantalla de inicio que pregunta dónde está el juego (no busca nada por su cuenta)
- [x] Controles de mando sin pantalla táctil (mover, hablar, espada, voltereta), como en una consola de sobremesa
- [x] Windows: presentación por Vulkan con NVIDIA DLSS Frame Generation (x2) y Reflex, opcional
- [x] El juego a su velocidad original: 30 actualizaciones por segundo, como en la DS (iba a 20)
- [x] Cambios de jugabilidad opcionales (F1 > Juego): velocidad de Link
- [x] Con mando: el tren (palancas, silbato, cañón, mirar alrededor) y la espada (ataque al
      enemigo más cercano, ataque giratorio y gran ataque circular)
- [x] Con mando: los objetos se apuntan con el stick izquierdo (mantener el botón, soltar para
      usarlo) y las respuestas se eligen con la cruceta; explicado en F1 > Cómo jugar
- [x] Panel táctil del DualSense (PS5) y del DualShock 4 (PS4) como pantalla táctil de la DS
- [x] Sensibilidad y zona muerta de cada stick por separado
- [x] Pantalla híbrida con minimapa (16:9) que se pone en vertical cuando el juego usa las dos
- [x] Resolución automática que mide el tiempo de la tarjeta gráfica (pensado para una RTX 2060)
- [x] Trucos (F1 > Trucos): corazones, rupias, objetos, munición, pociones...
- [x] Red local (F1 > Red local): dos partidas comparten objetos, corazones, avance de la historia
      y lo hecho en cada mazmorra (cofres, puertas, interruptores)
- [x] Cooperativo: cada uno ve al Link del otro en su mundo cuando estáis en la misma sala
- [x] De 30 a 1000 FPS (o los de la pantalla con VSync), con el 3D interpolado entre las escenas del juego
      (experimental, desactivado de fábrica)
- [x] Un `.zip` con el `.exe` y el LEEME para llevar el juego a otro PC (`dist/spirit-tracks-windows.zip`)
- [x] Versión para Linux (`tools/build_linux.sh`): un solo programa para glibc 2.35 o más nueva
- [x] RecompLauncher (`recomplauncher.json`): instalación, comprobación de la ROM, ajustes y una carpeta de datos
- [x] Idioma del juego: los cinco de la versión europea, los tres de la estadounidense (el de
      la DS se elige al arrancar, `language` en el ini)
- [x] Paquetes de idioma (`idiomas/`, `tools/langpack.py`): el juego en otro idioma desde
      archivos de texto, sin cambiar la ROM
- [x] Menú F1, primera pantalla y avisos en español, inglés y portugués (`runtime/i18n_text.inc`)
- [x] Aviso claro con una ROM que no sirve (otro juego, otra versión, hack o volcado defectuoso)
- [ ] Sonido y micrófono: implementados, falta comprobarlos jugando
- [ ] Partida completa de principio a fin

El diseño y los hitos están en [docs/PLAN.md](docs/PLAN.md).

## Gráficos y rendimiento

La parte gráfica sigue la idea de los ports por recompilación bien optimizados
(Longshot/Hookshot para Ocarina of Time, los de Breath of the Wild): todo el trabajo
gráfico en la tarjeta, sin tirones al compilar shaders y con opciones de imagen modernas.
En un juego de DS no tienen sentido el trazado de rayos ni el escalado DLSS/FSR (la
imagen de origen es de 256x192); su equivalente es dibujar el 3D directamente a alta
resolución. Lo que sí aporta algo, en pantallas rápidas, son las imágenes intermedias:
el juego emula 60 fotogramas por segundo y dibuja el 3D a 30, y el port interpola el 3D
entre esas escenas para mostrar 60, 72, 144 o las que dé la pantalla (opción "Movimiento
3D fluido", experimental). En una RTX 40/50 también puede hacerlo DLSS Frame Generation (x2).

- **3D en la GPU**: el renderizador *compute* de melonDS dibuja a 1x-8x (hasta 2048x1536
  por pantalla). En automático usa unas dos veces la resolución de la ventana y reduce
  con supermuestreo (bordes sin dientes de sierra).
- **Resolución automática con límite**: si la tarjeta no llega a 60 FPS, la resolución
  baja y se recuerda para esa tarjeta. Con consultas `GL_TIME_ELAPSED` alrededor de cada
  parte del trabajo de la GPU se sabe cuánto tarda la tarjeta en cada imagen; si es mucho
  más de lo que cabe en 60 FPS (una RTX 2060 a 8x), baja directamente a la resolución que
  cabe en vez de ir paso a paso. F1 > Sistema muestra ese tiempo. Solo baja si el hilo del juego pasa el
  tiempo esperando a la GPU; si el límite es la CPU, no la toca. La espera se mide con el
  reloj y no con el tiempo de CPU, porque el driver de NVIDIA gira en vacío mientras
  espera y parecería CPU ocupada. En F1 > Gráficos se puede quitar el límite.
- **Shaders precompilados** al arrancar, con barra de progreso: durante el juego no se
  compila nada. La primera vez tardan ~2 s; después, gracias a la caché del driver, ~0,3 s.
- **Gráficos 2D suaves**: los diálogos, menús, iconos, el mapa y el marcador son capas 2D
  de la DS (256x192). Con "Suavizar textos, menús e iconos" (F1 > Gráficos, activado de
  serie) el compositor de melonDS los dibuja a la resolución interna con las reglas de
  xBRZ, en la GPU. Una pasada a la resolución de la DS decide por dónde van los bordes,
  y otra dibuja cada píxel de salida. Donde el 2D está encima del 3D, el 3D se sigue
  tomando a resolución completa: solo se redondean los bordes del 2D.
- **Texturas**: escalado xBRZ 2x-6x repartido entre varios hilos, con caché de resultados,
  y filtrado bilineal de texturas (con los recortes de transparencia intactos), paquetes
  de texturas HD (`texturas/`) y volcado para crearlos, escrito en un hilo aparte. Ni el
  xBRZ ni el filtro miran al otro lado del borde de una textura salvo que se repita de
  verdad: el juego parte imágenes grandes (los adoquines de un camino) en texturas
  sueltas y dibuja rocas y otros sprites con texturas marcadas para repetirse, y mezclar
  el borde opuesto dejaba líneas a lo largo de los polígonos. Las que se ven en espejo
  (las sombras redondas) se extienden en espejo.
- **OpenGL clásico**: la prueba de profundidad "igual" de la DS, con su margen, para lo
  que el juego pone sobre el suelo (la sombra redonda de los personajes): la hace el
  shader contra una copia del buffer de profundidad, en vez de `GL_LEQUAL`, con el que
  esas sombras aparecían y desaparecían. Las coordenadas de textura se redondean hacia
  abajo, como en la DS: con las negativas, el `int()` de melonDS movía la textura un
  texel y, en el borde del polígono, pintaba una columna del lado opuesto (líneas
  oscuras de un texel a lo largo de los suelos, como en la cueva hacia la torre).
- **Optimización guiada por perfiles (PGO)**: `tools/pgo.sh` compila una versión
  instrumentada, juega el mismo tramo con cada renderizador y recompila con ese perfil
  (unos 3 % menos de CPU); `tools/build_windows.sh` usa el mismo perfil.
- **NVIDIA/AMD**: en portátiles con dos gráficas el `.exe` pide la dedicada
  (`NvOptimusEnablement`, `AmdPowerXpressRequestHighPerformance`). En WSL se usa la GPU
  real a través de Direct3D 12 (`GALLIUM_DRIVER=d3d12`), con la NVIDIA si la hay.
- **Ritmo de fotogramas**: VSync adaptativo, ritmo de la DS (59,83 Hz) y control dinámico
  de la frecuencia del audio para que no haya cortes ni desfase.
- **FPS y 3D interpolado** (F1 > Gráficos: límite de FPS y "Movimiento 3D fluido
  (experimental)"; `runtime/interp.cpp`). Es experimental y viene desactivado
  (`smooth_3d=0`): aún tiene algunos fallos, algún objeto que se ve raro o se mueve mal un
  momento. Sin él, como mucho 60 FPS.
  melonDS guarda cada matriz de recorte con la que el juego envía vértices, y los
  vértices de cada polígono tal como se enviaron (posición en el modelo y matriz, antes
  del recorte). Un modelo enviado otra vez tiene sus vértices en las mismas posiciones
  del modelo, con otra matriz si se movió la cámara o el modelo: así se empareja cada
  matriz de la escena nueva con la de la anterior (votos de los vértices iguales; entre
  modelos repetidos, como las matas de un campo, manda el orden en que el juego los
  envía) y se sabe exactamente dónde estaba cada vértice. En cada imagen intermedia cada
  polígono se rehace a medio camino en coordenadas de recorte: se descarta si mira hacia
  atrás, se recorta por los bordes de la pantalla y se proyecta igual que en melonDS (al
  final del camino el resultado es idéntico bit a bit al del juego). Lo que entra por los
  bordes o se gira hacia la cámara aparece como lo haría, y los polígonos que el juego
  deja de enviar (caras que se giran, lo que sale de la pantalla) se siguen dibujando a
  medio camino. Los vértices que mueve el propio juego (el volumen de la sombra, chispas)
  toman la posición del polígono emparejado, y un vértice compartido tiene una sola
  posición para todos sus polígonos. Un modelo que el juego rehace en cada escena (el
  lecho de la vía bajo el tren) toma su matriz de los polígonos emparejados en orden, y lo
  que se desvanece (destellos, humo) cambia su transparencia a medio camino. Lo que no
  tiene matriz emparejada sigue el método anterior: alineación de Myers por la firma de
  cada polígono, movimiento por regiones de la pantalla y de los vecinos. Una escena con
  menos del 60 % emparejado (un corte de cámara) se ve tal cual. El
  renderizador compute dibuja la lista interpolada en texturas propias
  (`RenderExtraFrame`), y el compositor la junta con el 2D del último fotograma en una
  tercera salida, sin tocar la imagen del propio fotograma ni la captura de pantalla de la
  DS. Por encima de 60 FPS las imágenes se muestran en una rejilla regular (el periodo
  del límite o de la pantalla), también mientras se emula el fotograma siguiente: el bucle
  de la emulación llama al frontend cada 4 líneas de barrido. Cada imagen enseña el juego
  como estaba unos milisegundos antes (el 95 % del tiempo que tarda en emularse un
  fotograma, más 1 ms), así que el fotograma que necesita ya está hecho y cada paso es
  igual. Con VSync a pantalla completa, cada imagen se dibuja para un refresco concreto
  de la pantalla y se envía unos milisegundos antes; dónde caen los refrescos lo dice un
  intercambio (swap) que tuvo que esperar, que acaba justo en uno. Así ninguno espera a
  la pantalla: con la rejilla al reloj, su fase derivaba hasta el refresco, cada
  intercambio esperaba hasta 14 ms, la emulación llegaba tarde y la imagen que perdía su
  refresco se veía tarde o cortada. En una ventana de Windows las pone en pantalla el
  compositor del escritorio, sin cortes, y nada espera al VSync. En la RTX 4070 de portátil, cada imagen intermedia cuesta ~0,7 ms de CPU y
  menos de 1 ms de GPU a 3x; con VSync en una pantalla de 72 Hz se ven 72,0 por segundo,
  sin VSync a 144, unas 136.
- **Pantallas**: vertical, horizontal, híbrida (la del 3D grande, la otra pequeña al lado
  como minimapa, de un 20 a un 50 % de ancho; con 33 % llenan una pantalla 16:9) o una
  sola; escalado entero opcional; filtros de salida nítido, suave y bilineal nítido. En
  la híbrida, cuando el juego usa las dos pantallas a la vez (escenas con texto o imágenes
  en las dos, menús, título) se pasa a vertical con una animación y vuelve al terminar
  (`runtime/video.cpp`: lo decide por lo que dibuja cada motor 2D y el 3D).
- **NVIDIA DLSS Frame Generation y Reflex** (Windows, opcional; F1 > Gráficos > NVIDIA):
  con la presentación por Vulkan, DLSS 4.5 (Frame Generation 310.9.16, a través de NVIDIA
  Streamline 2.14.16) genera una imagen entre cada dos (x2, el máximo de una RTX 40) y
  Reflex recorta la latencia. Solo se activa con pantallas de 100 Hz o más: en Vulkan,
  NVIDIA no permite VSync con generación de imágenes, y a 60 Hz solo se verían cortes.
  Se pausa en el menú y en el avance rápido. OpenGL sigue dibujando todo: la imagen pasa
  a Vulkan por memoria compartida entre las dos API (`runtime/vkpresent.cpp`), y
  Streamline se carga en tiempo de ejecución tras comprobar la firma de NVIDIA de cada
  DLL (`runtime/win/slbridge.cpp`). Por ahora los vectores de movimiento van a cero: DLSS
  calcula el movimiento con su flujo óptico.
- **Registro de rendimiento**: cada 5 segundos `spirit-tracks.log` dice en qué se va el
  tiempo de cada fotograma (emulación, 3D, composición, lectura del 3D para la captura de
  pantalla de la DS, texturas, presentación y espera).

## Compilar y jugar en Ubuntu / WSL

Requisitos:

```bash
sudo apt install build-essential clang cmake ninja-build libsdl3-dev python3 git curl
```

Pasos (desde la carpeta del proyecto, con la ROM europea en `Zelda-Spirit-Tracks.nds` y,
si la tienes, la de Estados Unidos en `Zelda-Spirit-Tracks-USA.nds`):

```bash
python3 tools/ndsrom.py extract Zelda-Spirit-Tracks.nds build/extract/eur       # código y overlays de tu ROM
python3 tools/ndsrom.py extract Zelda-Spirit-Tracks-USA.nds build/extract/usa   # opcional: la de EE. UU.
tools/fetch_decomp_config.sh                                            # mapa de funciones -> build/st-config
tools/fetch_melonds.sh                                                  # melonDS 1.1 -> third_party/
tools/fetch_deps.sh                                                     # ImGui, stb, xBRZ + parche de melonDS
python3 -m tools.recomp.main                                            # genera el C del juego -> gen/eur, gen/usa
cmake -S . -B build/cmake -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
ninja -C build/cmake
./build/cmake/spirit-tracks Zelda-Spirit-Tracks.nds
tools/pgo.sh        # opcional: recompila con optimización guiada por perfiles (~5 minutos)
```

La europea hace falta siempre: el mapa de funciones es el suyo, y el de la otra se hace a
partir de él (`build/config/usa/`). El recompilador genera una carpeta por cada versión
extraída en `build/extract/` y el programa lleva las que haya en `gen/`; `--version usa`
genera solo esa.

Desde una copia limpia del repositorio, todo eso tarda unos tres minutos en un procesador
de 32 hilos. Cada archivo generado necesita unos 400 MB de memoria al compilarse: con
poca RAM, limita los trabajos en paralelo (`ninja -C build/cmake -j4`).

Sin argumento, la primera vez el programa pregunta dónde está la ROM y lo recuerda.
La partida se guarda en `Zelda-Spirit-Tracks.sav`, al lado de la ROM (o en el `.sav` que
se elija en esa pantalla).

En WSL, OpenGL llega a la tarjeta traducido a Direct3D 12 (Mesa), bastante más lento
que el driver nativo de Windows: la resolución automática suele quedarse en 2x-3x. Ese
driver además se quedaba bloqueado a veces al subir texturas; con él, el port las sube
por otro camino (un buffer de píxeles) y sin el hilo propio de Mesa (`GALLIUM_THREAD=0`).
Para jugar, mejor la versión de Windows.

## Versión para Windows

Se compila desde Ubuntu / WSL (clang + MinGW-w64) en menos de dos minutos y sale un
`.exe` de unos 100 MB (la mitad es el código de cada versión del juego) que funciona solo. A su lado van las DLL oficiales de NVIDIA (Streamline, DLSS Frame
Generation y Reflex, que `tools/fetch_streamline.sh` descarga de la versión publicada en
GitHub y comprueba con su SHA-256); solo se usan con la presentación por Vulkan.
Con el driver nativo de NVIDIA (RTX 4070 de portátil) va a 60 FPS
con el 3D a 8x, el máximo, también en la pantalla de título, que dibuja 3D en las dos
pantallas; sin límite de velocidad hace el principio del juego a 130-400 FPS:

```bash
sudo apt install mingw-w64 lld-21     # lld es opcional: solo enlaza más rápido
tools/build_windows.sh                # -> dist/windows/ (spirit-tracks.exe, LEEME.txt, texturas/)
tools/build_windows.sh --copiar /mnt/c/Juegos/SpiritTracks   # y además lo copia a una carpeta de Windows
```

Luego se abre `spirit-tracks.exe`: la primera vez pregunta dónde está la ROM (también se
puede arrastrar a la ventana) y lo recuerda; se cambia en F1 > Sistema. El script no
copia la ROM a ningún sitio. Las instrucciones para jugar están en
[docs/LEEME-windows.txt](docs/LEEME-windows.txt), que se copia como `LEEME.txt`.

Para otro PC basta con `dist/spirit-tracks-windows.zip` (lo crea el mismo script): el
`.exe`, `LEEME.txt` y `LICENCIA.txt` en una carpeta. El `.exe` está enlazado de forma
estática (solo usa DLL del propio Windows) y compilado para cualquier procesador x86-64,
sin instrucciones del de este PC. El otro PC necesita, además, la ROM.

## Versión para Linux

`tools/build_linux.sh` hace un solo programa, `dist/linux/spirit-tracks`, que funciona en
cualquier Linux de 64 bits con glibc 2.35 o más nueva, no solo en el que lo compila (la
compilación normal de arriba usa la glibc y la SDL del sistema, y con una glibc reciente
no arranca en distribuciones más antiguas):

```bash
sudo apt install clang cmake ninja-build libwayland-bin binutils curl xz-utils lld   # lld es opcional
tools/build_linux.sh                  # -> dist/linux/ (spirit-tracks, LEEME.txt, LICENCIA.txt)
```

- Se compila contra las bibliotecas de Ubuntu 22.04 (glibc 2.35), no las de este sistema:
  `tools/fetch_linux_sysroot.sh` descarga sus paquetes oficiales a `build/sysroot-jammy`
  y comprueba cada uno con el SHA-256 de la lista de paquetes de Ubuntu, que a su vez
  se comprueba con el SHA-256 fijado en el script (de la lista firmada de esa versión).
  Solo se extraen; no se ejecuta nada de ellos.
- SDL3 va dentro del programa, compilado desde su código, y abre en tiempo de ejecución
  lo que haya en el sistema: X11 o Wayland (con libdecor), PipeWire, PulseAudio o ALSA,
  udev para los mandos. La biblioteca de C++ también va dentro (`-static-libstdc++`).
- El script comprueba al final que el programa no pide nada más nuevo que glibc 2.35 y
  que solo enlaza con `libc`, `libm` y el cargador del sistema.

## Publicar una versión

`tools/package_release.sh v0.2.0`, con esa etiqueta de git en el commit actual y sin
cambios pendientes, compila las dos versiones y deja en `dist/release/`
`Spirit-Tracks-Recomp-v0.2.0-Windows-x64.zip` y `…-Linux-x64.tar.gz`, cada uno con el
programa, `LEEME.txt`, `LICENCIA.txt` y `recomplauncher.json` en una carpeta, y su
SHA-256. La versión tiene que coincidir con la de `runtime/version.h` y
`runtime/win/spirit-tracks.rc`. No lleva las DLL de NVIDIA, que no se pueden
redistribuir junto al programa.

## Opciones del programa

```text
spirit-tracks [--game=ROM.nds] [--data=CARPETA]
```

- `--game` (o la ROM sin más, como primer argumento): el juego que abre. Si no vale (otra
  ROM, otro juego), lo dice y termina. Sin él, el que se eligió la vez anterior o la
  pantalla que pregunta.
- `--data`: la carpeta donde va todo lo que el programa escribe: `spirit-tracks.ini`, el
  registro (`spirit-tracks.log` y el de la vez anterior, `spirit-tracks.previous.log`),
  `texturas/`, `capturas/` y la partida, en `saves/spirit-tracks.sav` (salvo que se elija
  otro `.sav`). RecompLauncher la da en `RECOMPLAUNCHER_DATA` (su carpeta `recompdata`),
  que se usa cuando no hay `--data`. Sin ninguna de las dos, todo va junto al programa y
  la partida junto a la ROM.
- `--check-rom=ROM.nds`: solo comprueba la ROM, sin abrir ventana, y escribe en una línea
  si sirve o por qué no (con las versiones que sí); termina con 0 o con 20. Es el paso
  `prepare` de `recomplauncher.json`.
- Con `RECOMPLAUNCHER_MODE=bigpicture` (el modo de pantalla completa del launcher) se
  abre a pantalla completa sin cambiar la preferencia guardada.
- Termina con 0 si todo va bien, y si no: 20, la ROM no es la de este juego; 21, no se
  pudo leer; 22, no hay OpenGL 3.3 o la ventana no se pudo abrir; 23, melonDS no pudo
  cargar el cartucho. En Linux el registro solo se escribe en archivo con `--data` (o
  `RECOMPLAUNCHER_DATA`) o en la versión de `tools/build_linux.sh`; si no, va a la
  terminal.

## Paquetes de idioma

Un paquete pone los textos del juego en otro idioma. Es una carpeta en `idiomas/`, en la
carpeta de datos del programa (junto a `spirit-tracks.ini`; con RecompLauncher, en
`recompdata`, con el botón *Open Language Packs Folder*):

```text
idiomas/pt/
    idioma.ini        name=Português (Brasil)
                      language=pt     el idioma del ordenador para el que es
                      base=es         el idioma del juego que sustituye (es, en, fr, de, it)
    Message/*.txt     los textos de <base>/Message/*.bmg, un archivo por cada uno
    archivos/...      opcional: archivos que sustituyen al de la ROM con la misma ruta
```

Al arrancar, `runtime/langpack.cpp` rehace la ROM en memoria con los mensajes del paquete
en lugar de los del idioma base (el archivo de la ROM no cambia) y añade a las fuentes las
letras que les faltan cuando se pueden hacer con otras (ã õ Ã Õ, con a o A O y la tilde
de ñ Ñ). Los paquetes salen en F1 > Sistema > Idioma del juego (`language_pack` en el
ini); *El del ordenador* elige uno si el ordenador prefiere su idioma y el juego no lo
trae. En RecompLauncher, *Game Language > Português* es el paquete `pt`. Si un paquete no
sirve para la versión de la ROM o tiene un error, el juego arranca sin él y lo avisa. Lo
que en el juego es una imagen (el «¡Toca la pantalla!» del título, los botones Menú,
Guardar, Inventario y Mapa...) no está en los mensajes: sigue en el idioma base, salvo que
el paquete traiga esas imágenes en `archivos/`.

Cada archivo de texto tiene los mensajes en orden, cada uno tras una línea `@número`, con
sus saltos de línea. Los códigos del juego (colores, pausas, el nombre del jugador,
respuestas...) se escriben `[grupo.tipo:parámetros]` y se dejan como están; en
`[4.1:0000|rupias|rupia|rupias]` se traducen las palabras (0, 1 y varias). Una página de
diálogo son tres líneas de unos 180 píxeles (dos en las escenas): las líneas vacías
rellenan el final de una página, y la línea que sigue a una página llena empieza otra.

```sh
python3 tools/langpack.py export ROM.nds mi-paquete --base es   # los textos de tu ROM, para traducir
python3 tools/langpack.py check mi-paquete EUR.nds [USA.nds]     # lo que esté mal
```

`check` dice los mensajes que no existen, los códigos que no coinciden con los del mismo
mensaje en alguna de las ROM, las letras que las fuentes no tienen, las líneas más anchas
que el cuadro y las líneas vacías que empiezan una página. Un paquete hecho con el
español europeo sirve para la versión de Estados Unidos (y al revés): se aceptan los
códigos de cualquiera de las dos.

El repositorio no trae ningún paquete: los textos salen de la ROM, así que un paquete es
de quien lo hace, y no se sube aquí.

## Controles por defecto

Todo se cambia en **F1 > Controles** (teclado y mando), donde también se elige la forma
de jugar:

- **Mando: sin pantalla táctil** (la de fábrica, experimental; F1 > Cómo jugar lo explica
  con los nombres de los botones del mando conectado). Link se mueve con el stick y los botones
  hacen lo que en la DS se hace tocando la pantalla: el port los convierte en el toque o
  el gesto equivalente (`runtime/padtouch.cpp`). Hablar toca a la persona más cercana
  hacia la que mira Link; la espada toca al enemigo más cercano (Link salta hacia él) o
  traza un tajo, mantenida y soltada es el ataque giratorio y, con el Esgrimidorium y casi
  un segundo, el gran ataque circular; la voltereta es el doble toque. En el tren: el stick
  izquierdo mueve la palanca de marchas (arriba / abajo, una marcha por empujón) y la del
  desvío (izquierda / derecha), la voltereta tira del silbato, la espada dispara el cañón y
  el stick derecho mira alrededor (deslizando el lápiz desde el borde de la pantalla, como
  en la DS). Los objetos: mantener el botón de objeto pulsa la R de la DS (Link saca el
  objeto) y el stick izquierdo mueve un punto de mira (al principio, el enemigo más cercano);
  al soltarlo se hace el gesto del objeto hacia allí: un toque (arco, bombas), un trazo
  desde Link (látigo; bumerán y Báculo de las Arenas por el camino del punto de mira) o el
  lápiz mantenido mientras se sopla (Vórtice del viento). Las preguntas: se buscan en la OAM
  de la pantalla táctil las filas de globos de respuesta; la cruceta elige una y Hablar la
  toca. Fuera del control directo de Link (menús, diálogos, escenas), esos botones son A, B
  e Y de la DS y el stick hace de cruceta. Lo dice el
  jugador de tierra (`0x027e0478`, el que apunta `*(0x027e0ce0) + 0x40`): sus marcas de
  `+0x104` cuando el juego lleva a Link (bit 2), no le deja moverse (10), mueve a Zelda (5)
  o tiene un objeto fuera (8 y 9); las demás (Zelda acompañándole en la Torre) no cuentan.
- **Pantalla táctil (como en la DS)**: los botones son los de la consola y la pantalla de
  abajo se toca con el ratón o con un puntero que mueve el stick derecho.

Forma "Mando: sin pantalla táctil" (los botones del mando por posición, como en uno de Nintendo):

| Acción (botón de la DS fuera del control de Link) | Mando | Teclado |
|---|---|---|
| Mover a Link (cruceta en los menús) | Stick izquierdo | Flechas (Mayús izquierda: andar) |
| Hablar, mirar, pasar mensajes (A) | Botón derecho | X |
| Espada: tajo; mantener y soltar, ataque giratorio (Y) | Botón izquierdo | A |
| Voltereta (B) | Botón inferior | Z |
| Usar objeto: mantener, apuntar con el stick, soltar (R) | Botón superior | S |
| Barra de menús (Y) / mapa (B) | LB / RB | Q / W |
| Cruceta de la DS | Cruceta | I, J, K, L |
| Start / Select | Start / Back | Intro / Retroceso |
| Elegir una respuesta | Cruceta (o stick) y Hablar | Flechas y X |
| Tocar la pantalla (mapa, flauta...) | Stick derecho mueve un puntero, gatillo derecho toca; panel táctil | Ratón |
| Soplar al micrófono | Gatillo izquierdo | M (mantener) |

Forma "Pantalla táctil":

| DS | Teclado | Mando (disposición de Nintendo) |
|---|---|---|
| Cruceta | Flechas | Cruceta o stick izquierdo |
| A / B / X / Y | X / Z / S / A | Botón derecho / inferior / superior / izquierdo |
| L / R | Q / W | LB / RB |
| Start / Select | Intro / Retroceso | Start / Back |
| Pantalla táctil | Ratón (clic izquierdo) sobre la pantalla de abajo | Stick derecho mueve un puntero, gatillo derecho toca; panel táctil |
| Soplar al micrófono | M (mantener) | Gatillo izquierdo |

Cada stick tiene su sensibilidad y su zona muerta (F1 > Controles). La flauta se desliza
arrastrando con el ratón, con el puntero (gatillo derecho pulsado) o con el dedo en el panel
táctil, y se sopla con el gatillo izquierdo o la M (o con el micrófono del PC, F1 > Sonido).

El panel táctil del DualSense y del DualShock 4 (SDL3, `SDL_GetGamepadTouchpadFinger`) es la
pantalla de abajo, en las dos formas: "Toca donde está el dedo" (la de fábrica) o "El dedo
mueve el puntero" (pulsar el panel toca), en F1 > Controles (`touchpad=1` / `2`, `0` lo
desactiva). Por Bluetooth, el port pide a SDL los informes completos del mando
(`SDL_HINT_JOYSTICK_ENHANCED_REPORTS`). Con Steam Input activo el panel no llega al juego.

En las dos: F1 o Esc (o el botón Home del mando), menú. Tab o clic del stick derecho,
avance rápido (mantener). F3 o clic del stick izquierdo, intercambiar pantallas. F11,
pantalla completa. F12, captura (carpeta `capturas/`).

## Jugabilidad

El juego va a su velocidad original: la lógica se actualiza 30 veces por segundo, como
en la DS. Hasta el 19-12-2026 iba a 20 (Link y todo lo demás, a dos tercios de su
velocidad) por una carrera entre los dos procesadores emulados con el contador de
VBlank; está explicado en [docs/PLAN.md](docs/PLAN.md).

**F1 > Juego** reúne cambios sobre el juego original; con sus valores por defecto, el
juego es como en la DS:

- **Velocidad de Link** (100-200 %): lo rápido que va Link cuando lo mueve el jugador,
  al correr y al caminar. El juego calcula el ritmo de la animación a partir de esa
  velocidad, así que las piernas siguen el paso. Las escenas en las que el juego mueve
  a Link y el tren no cambian.

**F1 > Trucos** (`runtime/cheats.cpp`) cambia los datos de la aventura entre fotogramas:
corazones, rupias, objetos, carcaj y bolsa de bombas, pociones, lágrimas, llaves, y vida o
munición infinitas. Lo que el HUD guarda aparte (los corazones, el objeto en la mano) pasa
por las propias funciones del juego, llamadas desde el bucle principal (`rt_main_loop`).

**F1 > Red local** (`runtime/netsync.cpp`): copias del juego en la misma red comparten su
progreso. Cada una envía por UDP (difusión a cada red del PC, puerto 47820, y además a las
copias que ya conoce y a una IP opcional) sus objetos, carcaj, bolsa de bombas, corazones y
las 1024 marcas de la historia (`*(0x027e09b8) + 0x14`). Lo que otra tiene y esta no, se le
da como lo da el juego. Cada copia envía solo lo que ha hecho su propio juego, no lo que
le ha llegado de otra (si lo devolviera, una marca que el juego pone solo un rato y ya ha
quitado le volvería a la copia de la que salió). No se quita nada, salvo lo que la copia de
la que vino quita ella misma dentro de una misma sesión: los objetos que pierde (una espada
cambiada por otra) y las marcas que su juego borra (un pasajero que se baja). Al cargar
otra partida empieza una sesión nueva y desde ella solo se añade, así que una partida
antigua no quita nada.
También van las marcas que el juego guarda de cada curso (mazmorra, pueblo, campo) y de
cada sala (cofres abiertos, puertas abiertas con llave, interruptores que se quedan) y,
entre dos copias en la misma escena, las marcas pasajeras que una activa (un interruptor
pulsado se pulsa también en el mundo de la otra) (`runtime/cheats.cpp`, `CheatWorld`).

**Cooperativo** (`runtime/coop.cpp`): con la red local, cada copia ve al Link de la otra
cuando las dos están en la misma escena y sala, con su postura, su animación y su espada.
El recompilador envuelve `NNS_G3dDraw` (`WRAPS` en `tools/recomp/hooks.py`); alrededor de
los modelos de Link el runtime pone dos marcas en la FIFO de geometría y melonDS graba lo
que se dibuja entre ellas (`GPU3D::GhostRec`, en el parche). Esa imagen va en espacio del
mundo en un datagrama UDP (unos 8,6 KB, una vez por escena) y la otra copia la manda a su
motor de geometría justo después de su propio Link, con su cámara. Cada mundo sigue
siendo de cada uno: enemigos y objetos sueltos no se comparten. En el tren no se ve.

Los cambios de F1 > Juego son ganchos que el recompilador pone en el código generado
(`tools/recomp/hooks.py`): cada uno nombra una instrucción del juego (módulo, dirección
y qué instrucción tiene que ser, para no parchear el sitio equivocado) y el C que se
ejecuta justo antes, que llama al runtime (`runtime/gameplay.cpp`).

El recompilador también envuelve `MIi_CheckAnotherAutoDMA` del SDK, que detiene el juego
para siempre (`OS_Terminate`) si arranca un DMA automático mientras otro de otro tipo
sigue activo. El juego lee archivos de la tarjeta en segundo plano mientras dibuja, y el
código recompilado puede llegar a dibujar antes de que la lectura acabe en tiempo emulado
(la pantalla se quedaba en negro tras el dúo del Santuario del Bosque). melonDS hace los
dos DMA sin problema, así que el runtime solo lo apunta en el log (`runtime/machine.cpp`).

## Para desarrollo

Variables de entorno de depuración (`runtime/frontend.cpp`): `ST_MAX_FRAMES`, `ST_FAST`,
`ST_INPUT` (entrada con guion: `fotograma:teclas` separados por comas, con `touch=XxY`,
`stick=XxY` y `rstick=XxY` (sticks izquierdo y derecho) en porcentaje, `talk`, `sword`,
`roll`, `blow` (soplar) y botones unidos con `+`), `ST_CHEAT` (`fotograma:truco=n`, como F1 > Trucos),
`ST_SCREEN_LOG` (cada n fotogramas, el estado de los dos motores 2D y lo que decide la
pantalla híbrida),
`ST_SHOT_DIR`/`ST_SHOT_EVERY` (capturas), `ST_INTERP_SHOTS` (con las capturas, también
las imágenes intermedias de cada fotograma), `ST_DUMP` (RAM y DTCM en fotogramas concretos),
`ST_MENU_AT` (abre el menú y guarda cada página, arriba y al final), `ST_SCALE_AT`
(cambia la resolución en fotogramas concretos), `ST_SAVE` (otro `.sav`), `ST_FIXED_TIME`
(el reloj de la DS siempre a la misma hora: con la misma entrada, la misma partida),
`ST_FAST_UNTIL` (sin esperas hasta ese fotograma, luego a tiempo real), `ST_GLDEBUG`
(contexto OpenGL de depuración), `ST_WATCH`/`ST_WATCH_FROM`/`ST_WATCH_FRAMES` (anota
cada escritura del juego en hasta 4 rangos de memoria durante unos fotogramas, con los
registros y la dirección del código dentro del ejecutable, que `nm -n` traduce a la
función generada; también las interrupciones, las esperas de la BIOS y las lecturas del
contador de VBlank). En Windows, para la presentación por Vulkan:
`ST_NO_VULKAN` (OpenGL aunque la configuración pida Vulkan), `ST_FG_FORCE` (Frame
Generation también en pantallas de menos de 100 Hz), `ST_FG_TOGGLE_AT` (la activa y
desactiva en fotogramas concretos), `ST_NO_STREAMLINE` (Vulkan sin NVIDIA Streamline),
`ST_SL_VERBOSE` (todos los mensajes de Streamline en el registro) y
`ST_VK_SHOT`/`ST_VK_SHOT_AT` (lee la imagen de la cadena de presentación y la guarda en PNG).

Los cambios a melonDS están en `patches/melonDS-port.patch` (los aplica
`tools/fetch_deps.sh`): ganchos para escalar texturas, filtrado de texturas en el
renderizador compute, la prueba de profundidad "igual" y el redondeo de las coordenadas
de textura en el OpenGL clásico, dos arreglos para el driver D3D12 de WSL (subida de
texturas por buffer, una subida redundante menos), contadores de tiempo del 3D para el
registro, el suavizado de las capas 2D en el compositor (`CompositorSmooth2D`) y las
imágenes intermedias (`ComputeRenderer::RenderExtraFrame` y una tercera salida del
compositor).

## Créditos

- Hardware de la DS (ARM7, vídeo 2D/3D, sonido, cartucho): [melonDS](https://melonds.kuribo64.net)
  (GPL-3.0). Por eso el programa compilado queda bajo la GPL-3.0.
- Mapa de funciones, tamaños y nombres: proyecto de decompilación
  [zeldaret/st](https://github.com/zeldaret/st) (CC0-1.0).
- Comportamiento de DS Protect: documentación de [taxicat1/dsprot](https://github.com/taxicat1/dsprot).
- Documentación del hardware: GBATEK (Martin Korth).
- Menú: [Dear ImGui](https://github.com/ocornut/imgui) (MIT). Ventana, entrada y sonido:
  [SDL3](https://libsdl.org) (zlib). PNG: [stb](https://github.com/nothings/stb) (dominio público / MIT).
- NVIDIA DLSS Frame Generation y Reflex, a través de [NVIDIA Streamline](https://github.com/NVIDIA-RTX/Streamline)
  2.14.16 (MIT; los binarios de DLSS y Reflex, bajo la licencia de NVIDIA). Se usan las
  DLL publicadas por NVIDIA, sin modificar; sus licencias van en `licencias-nvidia/`.
  No están en este repositorio: las descarga `tools/fetch_streamline.sh` al compilar
  para Windows, y el programa funciona igual sin ellas (sin esas dos funciones).
- Escalado de texturas: xBRZ de Zenju (GPL-3.0), en la copia que mantiene
  [PPSSPP](https://github.com/hrydgard/ppsspp). El suavizado de las capas 2D aplica sus
  reglas en un shader propio (`GPU_OpenGL_shaders.h`, en el parche de melonDS).

## Licencia

El código de este repositorio se publica bajo la GPL-3.0 ([LICENSE](LICENSE)), la licencia
de melonDS y de xBRZ, con los que se compila. Las herramientas y bibliotecas que los
scripts de `tools/` descargan tienen sus propias licencias (ver *Créditos*).

No se incluye nada de Nintendo: ni la ROM, ni el código o los datos que se extraen o se
generan a partir de ella. *The Legend of Zelda* y *Nintendo DS* son marcas de Nintendo.
