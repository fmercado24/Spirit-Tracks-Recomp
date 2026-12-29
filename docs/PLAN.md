# Plan técnico

## Qué hay dentro de la ROM (Europa, BKIP rev 0)

| Pieza | Datos |
|---|---|
| ARM9 principal | carga en `0x02000000`, 212 KiB comprimidos (BLZ) → 308 KiB; NitroSDK 4.2 |
| Autoloads | ITCM `0x01FF8000` (31,5 KiB de código rápido), DTCM `0x027E0000` |
| Overlays ARM9 | 114, todos comprimidos, 4,5 MiB en total; comparten solo 22 direcciones de carga (hasta 16 overlays en la misma zona) |
| ARM7 | 156 KiB: sonido, pantalla táctil, micrófono, reloj, wifi |
| NitroFS | 3.442 archivos (102 MiB): mapas, modelos, texturas, música, textos en 5 idiomas |
| Código | 32.479 funciones (30.707 ARM, 1.772 Thumb); 23.368 ya tienen nombre en el decomp |

Referencias entre módulos según el mapa del decomp: ~83.000 llamadas ARM, ~10.000 cambios
ARM↔Thumb y 1.558 llamadas cuyo destino depende de qué overlay está cargado en ese momento.

## Cómo funciona el port

Cada función ARM/Thumb del juego se convierte en una función C. Todo se compila junto con un
runtime que hace de hardware de la DS. Los datos del juego (archivos, modelos, música) se
siguen leyendo de la ROM del usuario al ejecutar.

```
ROM ──ndsrom.py──► arm9 + itcm/dtcm + 114 overlays ─┐
                                                    ├─► recompilador ─► gen/*.c ─┐
zeldaret/st (CC0) ──► funciones, modos, referencias ─┘                          ├─► clang ─► ejecutable
                                         runtime (memoria, vídeo, sonido, SDL3) ─┘
```

### 1. Extracción (hecho): `tools/ndsrom.py`
Verifica la cabecera, descomprime el ARM9 y los overlays (BLZ), separa ITCM y DTCM y vuelca
el sistema de archivos. Sin dependencias.

### 2. Mapa de funciones (hecho): `tools/fetch_decomp_config.sh`
Descarga solo la configuración de texto de zeldaret/st (direcciones, tamaños, modo ARM/Thumb,
nombres y referencias entre módulos), fijada a un commit. Ningún código del juego.

### 3. Recompilador: `tools/recomp/` (Python, genera C)
- Estado de CPU en una estructura: r0–r15, banderas N Z C V Q, modo y registros con banco.
- Una función C por función del juego, p. ej. `void f_ov000_02062b34(CPU *cpu)`.
- Saltos internos → `goto`; ejecución condicional → `if`; cargas de literales → constantes.
- Llamadas a destinos conocidos → llamadas C directas. Llamadas cuyo destino depende del
  overlay cargado, punteros a función y vtables de C++ → despacho por tabla
  dirección → función, teniendo en cuenta qué overlay ocupa cada zona.
- Memoria: lecturas/escrituras con camino rápido para RAM y TCM y camino lento para E/S.
- Interrupciones: se entregan en puntos de sondeo (saltos hacia atrás, esperas de VBlank).
- Hilos del NitroSDK: cada hilo del juego es una corrutina del host; se interceptan los
  cambios de contexto (`OS_SaveContext` / `OS_LoadContext`).
- BIOS: las llamadas SWI (división, raíz, copias, descompresión, esperas) en alto nivel.
- Pruebas: un intérprete ARM de referencia ejecuta las mismas funciones y se compara el
  estado de la CPU con el del código recompilado.

### 4. Runtime (C + SDL3)
- Mapa de memoria: RAM de 4 MiB, ITCM/DTCM (configurados por CP15), WRAM compartida,
  VRAM con bancos A–I, paletas, OAM, E/S.
- Periféricos: interrupciones, temporizadores, DMA (incluida la FIFO de geometría),
  IPC ARM9↔ARM7, división/raíz por hardware, lecturas de cartucho servidas desde la ROM,
  guardado en un archivo `.sav`.
- Vídeo 2D: los dos motores (fondos, sprites, ventanas, mezclas, brillo, captura).
- Vídeo 3D: motor de geometría (matrices, luces, recorte) y rasterizador con las
  particularidades de la DS: formatos de textura propios, sombreado *toon*, contornos
  (*edge marking*), niebla, translucidez y sombras.
- ARM7: se ejecuta el binario ARM7 original con un intérprete (es pequeño y lento, 33 MHz),
  así el driver de sonido original funciona sin reimplementarlo; más la SPU de 16 canales.
- Frontend: ventana con las dos pantallas en disposición configurable, ratón como lápiz
  táctil, mando, y una tecla que simula soplar al micrófono (para la flauta).

### Decisión: el hardware del runtime sale de melonDS (opción A)

El código del juego es el programa principal y melonDS hace de "placa": cuando el código
recompilado agota su porción de tiempo o toca un registro de hardware, `Machine::Sync`
(`runtime/machine.cpp`) ejecuta el resto de la consola (ARM7 interpretado, temporizadores,
DMA, vídeo, sonido) hasta el mismo instante. La BIOS del ARM9 (IRQ y SWI) está en C, los
hilos del sistema operativo del juego son corrutinas (`runtime/threads.cpp`) y DS Protect
se sustituye por el resultado que da en una consola y cartucho originales.

## Hitos

1. ✅ El recompilador genera C que compila para los 117 módulos.
2. ✅ Arranque: aparece la primera pantalla (el aviso de salud lo muestra el firmware, no el
   juego; la primera pantalla del juego es la del copyright).
3. ✅ Pantalla de título y menús con el ratón como lápiz.
4. ✅ Primer mapa jugable (3D): casa de Niko en la Aldea Aboda.
5. Sonido y micrófono (implementados; falta comprobarlos jugando).
6. Guardado; partida completa de principio a fin.
7. 🔶 Build para Windows y mejoras. Hecho: frontend OpenGL con menú F1 (ImGui), 3D por GPU
   a 1x-8x con resolución automática y límite por rendimiento, shaders precompilados al
   arrancar, texturas xBRZ / filtradas / paquetes HD, disposiciones de pantallas, controles
   configurables, VSync adaptativo y control dinámico del audio, pantalla de inicio que
   pregunta dónde está la ROM, controles de mando sin pantalla táctil y optimización
   guiada por perfiles. El `.exe` de Windows (`tools/build_windows.sh`) funciona con el
   driver nativo de NVIDIA: 60 FPS a 8x en una RTX 4070 de portátil.

## Frontend (hito 7)

| Pieza | Archivo |
|---|---|
| Ventana, eventos, ritmo, audio, entrada, límite de resolución | `runtime/frontend.cpp` |
| Contexto OpenGL, renderizador 3D, presentación de las pantallas | `runtime/video.cpp` |
| Menú F1 y mensajes en pantalla | `runtime/menu.cpp` |
| Ajustes (`spirit-tracks.ini`) | `runtime/config.cpp` |
| Escalado / sustitución de texturas | `runtime/texenhance.cpp` + `patches/melonDS-port.patch` |
| Pantalla de inicio: elegir la ROM y la partida | `runtime/setup.cpp` |
| Botones del mando convertidos en toques | `runtime/padtouch.cpp` |

- El 3D lo dibujan los renderizadores OpenGL de melonDS en el contexto del frontend; el
  compositor de melonDS deja las dos pantallas en una textura (256·S × 386·S) que
  `video.cpp` presenta con supermuestreo y el filtro elegido.
- Las texturas pasan por un gancho del caché de texturas del renderizador compute: al
  decodificarse se escalan con xBRZ (o se sustituyen por un PNG de `texturas/`, por su
  hash) y se suben ya grandes; los shaders no cambian.
- Capas 2D suaves (`CompositorSmooth2D`, en el parche; F1 > Gráficos). El motor 2D de
  melonDS entrega al compositor, por cada píxel de la DS, la capa de arriba, la de debajo
  y cómo se mezclan con el 3D. Una pasada a 256×384 decide con las reglas de xBRZ qué
  esquinas de cada píxel toman el color de un vecino y a lo largo de qué línea (solo la
  esquina, diagonal, poco inclinada, muy inclinada). Otra, a la resolución interna, dibuja
  cada píxel de salida como el píxel de la DS que tiene debajo, mezclado más allá de esa
  línea con el vecino. Los dos se componen como en melonDS, con el 3D tomado bajo el píxel
  de salida: el 3D no pierde resolución y el 2D que va encima (textos, marcador) queda con
  bordes suaves contra él. Para buscar bordes, todo el 3D cuenta como un solo "color".
  Con el renderizador software no hay compositor y la opción no se aplica.
- melonDS deja buffers de píxeles (PBO) enlazados: las lecturas y subidas del frontend
  los desenlazan antes (si no, las capturas salen negras).
- WSL: OpenGL va traducido a Direct3D 12 (Mesa). Ese driver a veces se bloquea en un mutex
  propio al subir texturas desde memoria del programa (`glTexSubImage3D` del caché de
  texturas; lo mostró la pila que imprime `ST_WATCHDOG`). Con D3D12 las texturas se suben
  a través de un PBO (`TexcacheUploadViaBuffer`, en el parche); además el parche quita una
  subida redundante del compositor y `main.cpp` pone `GALLIUM_THREAD=0` en WSL. Con el
  driver nativo de Windows se usa el camino original de melonDS.

## Controles de mando sin pantalla táctil

Spirit Tracks se juega con el lápiz. El port no toca el código del juego: cada fotograma,
`padtouch_frame` lee el estado del juego en memoria y convierte el stick y los botones en
toques sobre la pantalla de abajo. Direcciones de la versión europea:

| Dirección | Qué es |
|---|---|
| `0x027e0994` | Gestor del modo de juego; con la vtable `0x020d7c18`, modo aventura (a pie) |
| `0x027e0210` / `0x027e0254` | Matriz de proyección (MtxFx44) y de cámara (MtxFx43) |
| `0x027e05cc` | Posición de Link (VecFx32, en los pies; 4096 = 1 unidad) |
| `0x027e05fc` | Orientación de Link (s16: 0 = +z/abajo, 0x4000 = +x/derecha) |
| `0x027e057c` | 0 si el jugador controla a Link; 4 en diálogos, escenas, puertas y cuando Link camina solo hacia alguien tras tocarlo |
| `0x027e0ce4` | Puntero al gestor de actores: `{Actor **begin; ...; Actor **end}` (+0 y +8) |
| actor `+0x00` / `+0x04` / `+0x44` | vtable / posición (VecFx32) / tipo: `0x1f` personas, `0xff` animales y zonas invisibles, `0x0d` el actor auxiliar de Link |

- A pantalla: `cam = [x y z 1]·C`, `clip = cam·P`, `sx = (clip.x/clip.w + 1)·128`,
  `sy = (1 - clip.y/clip.w)·96`. En la casa de Niko, ~35 px por unidad en horizontal y ~23 en vertical.
- El juego ignora toques y levantamientos de menos de 3 fotogramas: un doble toque de
  2+2+2 no hace nada y uno de 3+3+3 da la voltereta. Todos los gestos usan fases de al menos 3.
- Andar: el lápiz se mantiene a 18-84 px de Link en la dirección del stick (más lejos,
  correr). Hablar: toque sobre la persona más cercana hacia la que mira Link, entre 0,25
  y 4 unidades (si no hay ninguna, delante de Link); tocar a alguien lejos hace que Link
  vaya y hable, y con Link bloqueado el mismo botón es A (pasar mensajes). Voltereta:
  doble toque delante de Link. Espada: tajo de 8 puntos de lado a lado de la mirada; al
  mantenerla 20 fotogramas, al soltar traza una elipse (ataque giratorio).
- Probado con la partida de prueba: andar, correr, hablar (también a alguien a la
  espalda tras pasarse de largo), pasar mensajes y la voltereta parado y corriendo. La
  espada no: en esa partida Link aún no la tiene.

### El tren

En el tren la pantalla de abajo es la cabina, toda de sprites (OBJ del motor A, sin
fondos 2D). El port la lee de la OAM cada fotograma y toca donde tocaría el jugador:

| Dirección / dato | Qué es |
|---|---|
| `*(0x027e09a4)` → id; `*(*(0x027e09a0))[id] + 0x10` → tipo; `0x020b21c4[tipo]` | Clase del tramo: `0x1e` tren, `0x1d` a pie |
| `0x0214194c` (u32, bss del overlay 26) | Marcha del tren: 3 = A (a toda máquina), 2 = B, 1 = C (parado), 0 = D (marcha atrás) |
| OAM, paletas 7/8, x 210-242, y 64-128 | Palanca de marchas (x < 40: modo zurdo) |
| OAM, paleta 9 | Cordón del silbato |
| OAM, paleta 10 (y >= 130) / 12 | Mango / base de la palanca del desvío (mango a la izquierda: x = 89) |
| OAM, paletas 14 y 15 | Ventana de mensaje (texto y marco): detecta "hay un mensaje" a pie y en el tren |

- Zonas táctiles de `Screen/Layout/TrainM.bin` (NARC con LZ10: `.bnbl` de 6 bytes por
  zona, centro con la marca 0x1000): marchas en x 233 y 84 / 99 / 119 / 136; desvío
  (107,166) y (149,166); silbato desde (219,1), 31x56. `TrainM_L` es la versión zurda.
- La palanca sigue un arrastre lento (2 px por fotograma) desde el pomo (x 221; y 134,
  119, 102, 89 según la marcha) y hay que soltarla en y 140 / 118 / 100 / 70; un toque no
  hace nada. El silbato: tocar (232,22), 6 fotogramas, y bajar a y 72 en 10. El desvío:
  coger el mango (su centro, y 152) y deslizarlo a x 107 o 149 en 10 fotogramas; desde el
  centro de la base no se mueve. Si el gesto no cambia nada (un mensaje que se cierra),
  se repite hasta 2 veces (marcha) o 3 (desvío).
- Mirar alrededor: el lápiz mantenido en un borde gira la vista hacia ese lado y la vista
  se queda donde está al soltar. El port lleva el lápiz por el borde libre hasta el punto
  del borde en la dirección del stick derecho (sin pasar por la palanca, el silbato, el
  botón de menú ni el desvío). Con un mensaje en pantalla el stick derecho vuelve a ser el
  puntero, porque las respuestas solo se eligen tocando (A pasa el texto, no elige).
- Probado en el primer viaje (partida de Niko): marchas, silbato (la vaca se aparta),
  mirar a los cuatro lados, desvíos a izquierda y derecha y el tutorial completo. Sin
  probar: el modo zurdo y el cañón contra enemigos (aún no hay cañón en esas partidas).

### La flauta

La pantalla de la flauta es el overlay 12 (`Screen/Bg/Flute.bin`, capas `FluteS2`,
`FluteS3`), cargado en el mismo hueco que el overlay 5 (el del modo aventura, a pie y en
el tren). `OverlayManager` lleva en `0x02043e50` una tabla de 18 huecos con el número
lógico de lo que hay cargado en cada uno, y `0x0203e0e8` traduce número lógico a overlay
(el 11 es el overlay 12; el 4, el 5). Se desliza arrastrando por la zona (0,0)-(255,154)
de `FluteS.bnbl` (seis tubos de ~37 px; el central en x 128) y se sale con el botón
(1,158) de 32x32. La Flauta terrenal es el objeto 23; la partida del castillo ya la tiene,
pero hasta la lección del Santuario del Bosque (`forest.bmg` 195-198) no se puede sacar,
así que no hay modo de mando propio: se usa el puntero (stick derecho con el gatillo
derecho) y "Soplar" (gatillo izquierdo).

Soplar: el juego no reconoce el ruido blanco como un soplido, y pedía las muestras según
el tiempo real. `Mic_ReadInput` (`runtime/platform.cpp`) entrega en bucle, en trozos de
256 muestras, la grabación de un soplido (`mic_blow[]`) mientras se mantiene el botón;
sin él y sin micrófono, ceros. Probado con el Remolino.

## Rendimiento

- Hilo principal (renderizador OpenGL, Linux, con PGO): ~0,9 ms de CPU por fotograma.
  Un 39 % es el driver y libc, un 27 % el ARM7, un 21 % el 3D, un 6 % el resto de melonDS,
  un 4 % el juego y un 2 % la SPU.
- PGO (`tools/pgo.sh`): unos 3 % menos de CPU. El código generado (`gen/`) no se
  instrumenta: se compila con -O1 y apenas pesa.
- Texturas: xBRZ en varios hilos y con caché de resultados. En la pantalla de título se
  crean texturas nuevas sin parar (paleta animada, unas 7 por fotograma), casi todas ya
  en la caché: ~0,6 ms por fotograma. El volcado a PNG va en un hilo aparte; en una
  carpeta dentro de WSL (`\\wsl.localhost\...`) cada archivo tarda mucho.
- Título y selección de archivo: el juego dibuja 3D en las dos pantallas con la captura
  de pantalla de la DS, así que melonDS lee el 3D de la GPU cada fotograma
  (`GetLine(0)`, `glMapBuffer`). Con VSync, la primera operación que espera a la GPU
  después de intercambiar los búferes (esa lectura o la subida de la textura del
  compositor) se queda esperando el refresco de la pantalla, y el driver de NVIDIA gira
  en vacío mientras tanto. Intercambiar los búferes justo después de la lectura solo
  movió la espera a la composición (la lectura bajó de 12 a 4 ms, la composición subió
  a 8-13 ms), así que se descartó. Por eso la resolución automática mide las esperas con
  el reloj y no con el tiempo de CPU del hilo.
- En la RTX 4070 de portátil: 60 FPS a 8x con VSync en la pantalla de título; sin límite
  de velocidad, 115-180 FPS a 8x y 180-250 a 2x.
- Capas 2D suaves a 8x en esa misma tarjeta: unos 0,1-0,2 ms por fotograma (selección de
  archivo sin límite: 258 FPS con ellas, 265 sin ellas). La primera versión de los
  shaders indexaba arrays con índices variables (bucles por esquina) y costaba 0,65 ms
  (en WSL, con Mesa D3D12, hasta 5 ms a 4x). Escritos de forma que cada índice es una
  constante, el compilador deja todo en registros.

## NVIDIA: DLSS Frame Generation y Reflex (Windows)

- Por qué solo generación de imágenes: el 3D ya se dibuja a la resolución interna (hasta
  8x), así que el escalado DLSS no aporta nada; el juego está fijo a 60 FPS, y Frame
  Generation x2 lo lleva a 120 en pantallas rápidas. La RTX 40 no pasa de x2 (la
  generación múltiple, x3 y x4, es de la serie 50).
- Presentación (`runtime/vkpresent.cpp`): OpenGL sigue dibujando todo, pero en texturas
  cuya memoria reserva Vulkan (`GL_EXT_memory_object_win32`). Vulkan las copia a la
  cadena de presentación, dándoles la vuelta, porque las filas de OpenGL van de abajo
  arriba. Para cambiar de manos se usan dos semáforos compartidos y transferencias de
  familia de cola `VK_QUEUE_FAMILY_EXTERNAL`. La ventana visible no tiene contexto
  OpenGL, que vive en una ventana oculta. Se usa la GPU de OpenGL, buscada por su LUID.
- Memoria compartida: el OpenGL de NVIDIA (621.47) rechaza los handles NT con
  `GL_OUT_OF_MEMORY`, se reserve la memoria aparte o no, y con Streamline o sin él. Los
  handles KMT funcionan, así que van primero, y NT queda de respaldo.
- Streamline (`runtime/win/slbridge.cpp`): se carga en tiempo de ejecución con
  `slGetFeatureFunction` hacia la DLL, después de comprobar la firma de NVIDIA
  (`sl_security.h`; MinGW no trae `WINTRUST_SIGNATURE_SETTINGS`, se define en
  `slverify.cpp`). Usa el `vkGetInstanceProcAddr` de Streamline, etiquetas por fotograma
  (profundidad y movimiento, `eOnlyValidNow`) y ningún seguimiento de estado de las
  listas de comandos. DLSS-G se carga o descarga con `slSetFeatureLoaded`, rehaciendo la
  cadena de presentación, porque así lo pide NVIDIA para que no cueste nada apagado. Al
  pausarlo (menú, avance rápido) se queda cargado en modo `eOff`.
- Reglas: sin VSync (en Vulkan no lo permite) usa `IMMEDIATE`, y si no lo hay, `MAILBOX`
  y luego FIFO; solo con pantalla de 99 Hz o más (`ST_FG_FORCE` para probar). Reflex va
  al menos en modo 1 mientras genera, con los marcadores PCL de simulación, render y
  presentación.
- Probado en la RTX 4070 de portátil (driver 621.47, Windows 11): DLSS-G 310.9.16 listo y
  generando x2 (60 FPS del juego, 120 en pantalla) con `ST_FG_FORCE`, en una pantalla de
  72 Hz. También: pausa en el menú, activar y desactivar en marcha, cadena FIFO_RELAXED
  sin Frame Generation y la ruta OpenGL de serie intacta. La imagen de la cadena se leyó
  de vuelta (`ST_VK_SHOT`) y sale derecha.
- Streamline avisa siempre de tres ganchos de Vulkan que su gestor de plugins no tiene
  (`CmdBindPipeline`, `CmdBindDescriptorSets`, `BeginCommandBuffer`). Solo sirven para
  el seguimiento de estado, que está apagado. La versión de producción además lanza
  `nvngx_update.exe` del driver una vez (`checkForOTA`), sin que haya una opción para
  quitarlo; lo que descargue no se carga (`eLoadDownloadedPlugins` sin poner).
- Pendiente (calidad): vectores de movimiento y profundidad reales del 3D. Habría que
  guardar las posiciones de cada vértice del fotograma anterior en el GPU3D de melonDS,
  emparejarlas por polígono y dibujarlas en `vkp_aux_framebuffer()` (al revés, porque
  Vulkan lee las filas de arriba abajo). Donde no hay pareja segura, o hay 2D encima, se
  quedaría en cero. Hoy todo está a cero (para el juego, nada se mueve) y el movimiento lo
  saca DLSS de su flujo óptico. `motionVectorsInvalidValue` no sirve para marcar huecos:
  solo cuenta cuando `cameraMotionIncluded` es falso. También queda pendiente pasar la
  interfaz (contador de FPS, avisos) como capa aparte (`kBufferTypeUIColorAndAlpha`).

## Velocidad del juego: el contador de VBlank (arreglado el 19-12-2026)

Hasta entonces el modo aventura iba a 20 actualizaciones por segundo en vez de 30: Link,
los enemigos y todo lo demás, a dos tercios de su velocidad.

- El bucle principal (`Game::Run`, 0x02013394) espera hasta que el contador de VBlank
  del NitroSDK (0x027ffc3c, en la zona de trabajo compartida) avance el periodo del modo
  (u16 en 0x0204a114: 2 en el modo aventura, es decir 30 Hz; 1 en otros modos). Después
  pide el intercambio de búferes del 3D (`SWAP_BUFFERS`, 0x04000540), espera un VBlank y
  apunta el contador.
- Ese contador lo incrementa el **ARM7** en su manejador de VBlank, no el ARM9. En el
  runtime, el código recompilado del ARM9 va por delante y el ARM7 se pone al día a
  trozos: el ARM9 recibía la interrupción, leía el contador ~300 ciclos después y el
  ARM7 no lo incrementaba hasta 700-2.200 ciclos más tarde. Con el valor viejo, el juego
  esperaba un VBlank de más: 3 por actualización (20 Hz).
- Arreglo (`runtime/machine.cpp`): las lecturas de la página compartida (0x027ff000) van
  por el camino lento, que primero pone al ARM7 al día con el ARM9; y si el juego lee el
  contador en el VBlank antes de que el ARM7 lo haya contado, espera a que lo cuente (16
  líneas como mucho). En la consola el ARM7 lo cuenta casi a la vez que el ARM9 recibe la
  interrupción.
- Cómo se encontró: con `ST_WATCH` sobre la posición de Link (0x027e05cc) cambiaba cada
  3 fotogramas; sobre 0x04000540, el intercambio también; y las lecturas del contador
  daban un valor que el ARM7 aún no había actualizado.
- Comprobado: la posición cambia cada 2 fotogramas (0,17 unidades por actualización a
  la carrera); la voltereta, hablar con Niko y la intro siguen bien; en Windows, igual.

## Cambios de jugabilidad: ganchos en el código recompilado

- `tools/recomp/hooks.py`: cada gancho nombra un módulo, la dirección de una instrucción
  y qué instrucción tiene que ser (hoy, un `bl` y su destino); si no coincide, el
  recompilador falla en vez de parchear el sitio equivocado, y también falla si un
  gancho no se llega a poner. Justo antes de esa instrucción el código generado ejecuta
  el C del gancho, que llama al runtime (`runtime/gameplay.cpp`). Con los valores por
  defecto del menú (F1 > Juego) los ganchos no cambian nada.
- **Velocidad de Link.** Cómo se mueve Link (todo en la DTCM):
  - `f_ov000_02094d5c` (Link bajo el control del jugador) calcula la velocidad del
    fotograma: la de carrera (0x2b8 = 0,17 unidades, en 0x020ace60) por la inclinación
    del stick o la distancia del lápiz (x 0,3 en algún estado, según un bit de
    `this->0x30->0x34`), y se la pasa a
    `f_ov000_0208fab0`.
  - `f_ov000_0208fab0` la convierte, con la dirección, en el movimiento deseado
    (0x027e05f0) y fija con ella el ritmo de la animación de andar o correr (velocidad
    x 25 andando, x 16 corriendo; 2,72 a la carrera).
  - La velocidad de Link (0x027e05e4) se reduce a la mitad cada fotograma y se le suma
    el movimiento deseado (`f_ov000_020849d0`, `VEC_MultAdd`); la posición (0x027e05cc)
    suma la velocidad (`f_ov000_02084c3c`, desde `f_ov017_020bc640`, que mueve con
    colisiones).
  - El gancho escala la velocidad en la llamada de `f_ov000_02094d5c` a
    `f_ov000_0208fab0` (0x020953e0). El caminar automático de las escenas
    (`f_ov000_0208fdd4`) lee la velocidad de carrera por su cuenta y no cambia.
  - Comprobado al 150 %: 0,255 unidades por actualización (0,17 al 100 %) y animación a
    4,08 (2,72 al 100 %). La voltereta recorre lo mismo que al 100 % (1,19 unidades en
    12 fotogramas) y al hablar con Niko el juego lleva a Link hasta él y sale el diálogo.

## Red local: partidas que avanzan juntas (`runtime/netsync.cpp`)

- Un datagrama UDP (puerto 47820; 2628 bytes y 48 por sala, versión 2) con lo que tiene cada copia: los objetos
  (las dos palabras de banderas del inventario), el carcaj y la bolsa de bombas (0-2), la
  vida máxima (en cuartos de corazón) y las 1024 marcas de la historia, que el juego mira
  con `Cutscene_IsAdventureFlagSet` (bit n de la palabra n/32 en `*(0x027e09b8) + 0x14`).
  Además: el grupo (hash FNV-1a de su nombre), un id por ejecución y una sesión que cambia
  cada vez que esa copia entra en la aventura.
- El mundo (`CheatWorld`, `runtime/cheats.cpp`): lo que se guarda de los cursos está en
  `*(0x020b62a8)`: +0x30, 96 entradas de 8 bytes (u32 marcas, u16, u8 llaves pequeñas) y
  +0x330, 256 salas de 8 bytes (dos u32 de marcas). Mientras un curso está cargado sus
  marcas viven en el "stage" (`*(*(0x027e0cd8) + 4)`): +0xb0 las del curso y, en el
  registro de cada sala (+0xa4, cuántas en +0), +0x4c y +0x1c; al cargarlo se copian de
  la tabla (`func_ov000_02081150`) y al salir vuelven (`func_ov000_02081ca0`). Por eso se
  leen y escriben las dos cosas. El curso de una escena: la lista de cursos
  (`*(*(0x027e09a0)) + escena*4` → +0x17), que también da las salas y su índice guardado
  (+0x14, +0x24): sirve para comprobar que el stage cargado es el de la escena (y no uno
  que se está dejando). Las marcas pasajeras (+0xac del stage; +0x20, +0x24..+0x4b de cada
  sala; `CourseManager::func_ov000_02081d7c` con tipo 0 o 1) empiezan a cero al cargar:
  se pasan solo entre copias en la misma escena y solo lo que una activa mientras tanto,
  y solo se añaden (si se copiaran también al quitarse, un interruptor que se suelta solo
  oscilaría entre los dos mundos). Las llaves pequeñas no se comparten.
- Cada copia lo envía una vez por segundo y al cambiar algo: a la difusión de cada red
  del PC (`GetAdaptersAddresses` / `getifaddrs`) y a 255.255.255.255, a las copias que ya
  ha oído y a la IP escrita en el menú.
- Al recibir: en la primera vez o en una sesión nueva, se añade lo que la otra tiene y
  esta no (nunca se quita). Dentro de la misma sesión, lo que la otra ha ganado desde su
  último mensaje, y los objetos que ha perdido (hasta 2 a la vez: cambiar una espada por
  otra). Carcaj, bolsa y corazones: el mayor. Las marcas de la historia solo se añaden:
  en todas las partidas y volcados que se han mirado el juego nunca borra una.
- Se aplica entre fotogramas, con las funciones de los trucos (que llaman al juego para
  el HUD), y solo 3 s después de cargar la partida, cuando ya está toda en memoria.
  Mientras el menú F1 está abierto o la ventana en pausa solo se habla: las llamadas al
  juego no se hacen hasta su siguiente fotograma.
- Probado con un compañero falso en Python (protocolo igual) y una copia de la partida
  del castillo: al unirse llegan objetos, carcaj, corazones y una marca de la historia;
  después un objeto ganado, un objeto perdido (se quita) y una sesión nueva sin nada (no
  se quita nada); lo que gana la partida (un truco) llega al compañero.

## Imágenes intermedias: FPS por encima de 60 (`runtime/interp.cpp`)

- Orden de melonDS en un fotograma k: en la línea 192 `GPU3D.VBlank` pasa la geometría
  nueva G(k) a `RenderPolygonRAM` y `Blit` compone el 2D con el 3D de G(k-1); en la 215
  se dibuja G(k); en la 263 se cambia el búfer frontal. La imagen del fotograma k enseña
  G(k-1). Spirit Tracks manda escena nueva cada dos fotogramas (30 Hz).
- Los ID de polígono cambian en cada escena: la firma de un polígono (`Attr` sin los bits
  24-29, textura, paleta, máscara de sombra, cara) no los lleva. Emparejar por desfase en
  el orden fallaba al aparecer baldosas del suelo: alineación de Myers. Los soldados (muchos
  triángulos pequeños parecidos) se emparejaban con vecinos equivocados: segunda
  alineación que exige el movimiento de su región (4x4, mediana ponderada por área).
- Los polígonos grandes recortados por el borde: los vértices del recorte se deslizan por
  el borde y sus coordenadas de textura y colores cambian; se interpolan, y los del borde
  se quedan en él. Las posiciones se limitan a la pantalla (el renderizador falla con
  negativas).
- Cortes al moverse Link (diciembre de 2026, visto con Vulkan a 240 FPS): grabando cada
  imagen intermedia salían pinchos y rendijas negras. Tres causas y sus arreglos:
  - Un modelo que entra por el borde (un pilar): sus caras iguales se alineaban una de
    más y su región recibía un movimiento falso (1,25 px frente al (0,-3) del resto). Una
    región que se aleja más de kAlong de la mediana de sus vecinas toma esa mediana.
  - Zoom (Link saca el mapa): el movimiento cambia dentro de una región. Cada polígono
    usa el movimiento de las regiones interpolado (bilineal entre sus centros) en su
    centro.
  - Vértices que comparten polígonos vecinos emparejados de formas distintas (uno
    alineado, otro movido por sus vecinos): cada uno iba por su lado y se abrían grietas.
    `weld` junta las esquinas con la misma posición y profundidad y les da un mismo
    movimiento (la mediana de las más fiables: emparejadas y sin recortar).
  - Comprobado con capturas de cada imagen en Linux y en Windows (configuración del
    usuario) y con un detector de esquinas cercanas que se separan: fuera de Link y del
    borde, de 296 a 91 en 400 escenas, y las 91 son vértices distintos a ~1 px en el zoom.
- Tiempo: CPU ~0,2-0,6 ms por escena (emparejar) y ~0,7 ms por imagen (construir la
  lista); GPU < 1 ms a 3x en la RTX 4070 de portátil.
- Ritmo: la emulación va en el mismo hilo que OpenGL y tarda 5-10 ms por fotograma. Al
  principio las imágenes de más solo cabían mientras se esperaba al siguiente fotograma:
  salían a destiempo (8 ms, luego 16) y en pantalla seguía habiendo saltos. Ahora el
  bucle de la emulación (`Machine::Sync`) llama a `frontend_midframe` cada 4 líneas, y
  cada imagen enseña el reloj menos un retraso fijo (el 95 % del tiempo de emular un
  fotograma + 1 ms, unos 9 ms): medido en Windows, una imagen cada 13,9 ms exactos en la
  pantalla de 72 Hz, con el contenido avanzando 0,83 fotogramas en cada una.

## Cooperativo: el Link del otro en tu mundo (`runtime/coop.cpp`)

Cada PC ejecuta su propia copia, con su mundo, sus enemigos y su Link; el juego no tiene
un segundo Link (el multijugador de la DS es otro modo, Batalla) y sincronizar cada actor
de dos mundos no es viable. Lo que se hace: cada copia ve al Link de la otra, y lo hecho
en cada sala se comparte (ver la red local, arriba).

- Dibujo: el recompilador envuelve una función (`WRAPS` en `tools/recomp/hooks.py`: la
  generada pasa a llamarse `..._orig`); `NNS_G3dDraw` (0x0200cb10, r0 = objeto de dibujo)
  llama a `rt_g3d_draw`. Si el objeto es uno de los dos modelos de Link (actor en
  `*(*(*(0x027e0ce0) + 0x40) + 0x32c)` (DTCM), +0x70 → +0x14 / +0x18 → ModelRender, objeto
  en +8), vacía el búfer de NNS (`NNS_G3dGeFlushBuffer`, 0x01ff8d38) y espera al DMA de
  geometría, escribe una marca (0xF0) en la FIFO de comandos de melonDS, llama al
  original, vacía y espera otra vez y escribe otra marca (0xF1). melonDS (`GPU3D::GhostRec`)
  graba lo que se dibuja entre las dos: primitivas (atributos, textura, paleta) y vértices
  en espacio de vista, colores tras la luz y coordenadas de textura finales. En el
  intercambio de búferes queda una imagen completa de Link.
- Envío: se pasa a espacio del mundo con la cámara de `NNS_G3dGlb` (0x027e0254, MtxFx43)
  apuntada en la marca, se cuantiza a s16 alrededor del centro de su caja con un
  desplazamiento, y va en un datagrama (magia "STgh"; 93 primitivas y 590 vértices, 8,6
  KB) a las copias conocidas, con la escena (`*(*(0x027e09a4))`) y la sala (la rejilla del
  stage).
- Dibujo en la otra copia, una vez por fotograma, justo después de su primer modelo de
  Link, si la imagen tiene menos de 1 s y la escena y la sala son las mismas: comandos GX
  a los puertos (MTX_MODE, PUSH, MTX_LOAD_4x3 con cámara local × escala × ancla, y por
  primitiva POLYGON_ATTR, TEXIMAGE_PARAM sin transformación de coordenadas, PLTT_BASE,
  BEGIN, COLOR, TEXCOORD, VTX_16; POP). ID de polígono con el bit alto cambiado, para
  que haya contorno entre los dos Links. Aspecto (`coop_look`): tal cual, más oscuro (el
  sombreado toon pasa a modulación con el color de la tabla toon, oscurecido) o
  semitransparente (alfa 16).
- Probado: una grabación de 326 imágenes reproducida sobre un Link quieto (se superpone
  exacto y luego camina con su animación y sus texturas) y dos copias en tiempo real por
  127.0.0.1 (cada una ve al otro moverse). Las marcas del mundo: una copia marca bits en
  su curso, en una sala cargada, en una sin cargar y en las pasajeras, y a la otra le
  llegan todos, en el stage y en la tabla.
- No se hace: el tren, enemigos u objetos compartidos, llaves pequeñas, ir hasta el otro.

## Riesgos conocidos

- C++ con muchas vtables: muchas llamadas indirectas que resolver en tiempo de ejecución.
- Código en ITCM y overlays que comparten direcciones.
- Cambios de hilo dentro del manejador de interrupciones.
- Esperas activas sobre registros de hardware, sensibles al tiempo.
- Si el juego pinta 3D en las dos pantallas, hará falta la captura de pantalla del motor 2D.
