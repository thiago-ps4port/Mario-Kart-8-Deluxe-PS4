// The quick menu's words, in UTF-8: menu_lang.h. The key is the English text as the menu's table has it (quickmenu.c); a text that
// is not here stays English. tests/test_menu_lang.py checks that every row is here and that the formats agree.
#include <stdint.h>
#include <string.h>

#include "menu_lang.h"
#include "settings.h"

typedef struct { const char *en, *pt, *es; } Words;
static const Words WORDS[] = {
    {"VIDEO", "VÍDEO", "VÍDEO"},
    {"PERFORMANCE", "DESEMPENHO", "RENDIMIENTO"},
    {"FRAME GEN", "QUADROS", "FOTOGRAMAS"},
    {"OVERLAY", "TELA", "PANTALLA"},
    {"DIAGNOSTICS", "DIAGNÓSTICO", "DIAGNÓSTICO"},
    {"ABOUT", "SOBRE", "INFO"},
    {"Off", "Desligado", "Desactivado"},
    {"On", "Ligado", "Activado"},
    {"ON", "SIM", "SÍ"},
    {"OFF", "NÃO", "NO"},
    {"Auto", "Automático", "Automático"},
    {"None", "Nenhum", "Ninguno"},
    {"Wait", "Esperar", "Esperar"},
    {"Mask", "Máscara", "Máscara"},
    {"Status", "Situação", "Estado"},
    {"Ready", "Pronto", "Listo"},
    {"Working…", "Trabalhando…", "Trabajando…"},
    {"Not in this build", "Não há nesta versão", "No está en esta versión"},
    {"Language · Idioma", "Idioma · Language", "Idioma · Language"},
    {"Mods", "Mods", "Mods"},
    {"Notifications", "Notificações", "Notificaciones"},
    {"The short notes in the corner, such as the one about the PS4 Pro's Boost Mode. Off hides them all but those that "
     "say that something went wrong.",
     "Os avisos curtos no canto, como o do Modo Boost do PS4 Pro. Desligado esconde todos, menos os que dizem que algo "
     "deu errado.",
     "Los avisos breves de la esquina, como el del modo Boost de PS4 Pro. Desactivado los oculta todos, menos los que "
     "dicen que algo salió mal."},
    {"Files of your own in place of the game's, from the folder mods beside the save data. If one does no good, turn "
     "this off or take it away.",
     "Arquivos seus no lugar dos do jogo, da pasta mods, ao lado dos dados salvos. Se um deles der problema, desligue "
     "aqui ou retire o arquivo.",
     "Archivos tuyos en lugar de los del juego, de la carpeta mods, junto a los datos guardados. Si alguno da "
     "problemas, desactívalo aquí o quita el archivo."},
    {"Game language", "Idioma do jogo", "Idioma del juego"},
    {"The language of the game itself, where it has it. Auto takes the console's.",
     "O idioma do próprio jogo, quando ele tem. Automático usa o do console.",
     "El idioma del propio juego, si lo tiene. Automático usa el de la consola."},
    {"The language of this menu. Auto takes the console's.",
     "O idioma deste menu. Automático usa o do console.",
     "El idioma de este menú. Automático usa el de la consola."},
    {"Render mode", "Modo de imagem", "Modo de imagen"},
    {"Handheld · 720p", "Portátil · 720p", "Portátil · 720p"},
    {"Docked · 1080p", "Na TV · 1080p", "En la TV · 1080p"},
    {"The size the game draws its frames at, as a Switch in handheld or docked mode. 720p is far lighter "
     "on the PS4's GPU; the upscaler brings it to the 1080p screen.",
     "O tamanho em que o jogo desenha, como um Switch portátil ou na TV. 720p pesa muito menos na GPU do "
     "PS4; o ampliador leva a imagem até os 1080p da tela.",
     "El tamaño al que dibuja el juego, como una Switch portátil o en la TV. 720p pesa mucho menos en la "
     "GPU de la PS4; el escalador lleva la imagen a los 1080p de la pantalla."},
    {"Dynamic resolution", "Resolução dinâmica", "Resolución dinámica"},
    {"The game's choice", "O jogo decide", "La decide el juego"},
    {"Always full", "Sempre total", "Siempre completa"},
    {"Some games draw fewer pixels while the GPU is late, to keep their frame rate. Always full tells such"
     " a game that the GPU is never late.",
     "Alguns jogos desenham menos pixels quando a GPU atrasa, para manter os quadros por segundo. Sempre "
     "total diz ao jogo que a GPU nunca atrasa.",
     "Algunos juegos dibujan menos píxeles cuando la GPU se retrasa, para mantener la fluidez. Siempre "
     "completa le dice al juego que la GPU nunca se retrasa."},
    {"Upscaler", "Ampliador de imagem", "Escalador de imagen"},
    {"Bilinear", "Bilinear", "Bilineal"},
    {"Nearest", "Mais próximo", "Más cercano"},
    {"How the game's frame is scaled to the screen. AMD FSR 1 upscales with edge reconstruction (EASU) and"
     " sharpens (RCAS); Nearest keeps hard pixels.",
     "Como a imagem do jogo é ampliada para a tela. AMD FSR 1 reconstrói as bordas (EASU) e dá nitidez "
     "(RCAS); Mais próximo mantém os pixels duros.",
     "Cómo se amplía la imagen del juego a la pantalla. AMD FSR 1 reconstruye los bordes (EASU) y da "
     "nitidez (RCAS); Más cercano deja los píxeles duros."},
    {"FSR 1 sharpening", "Nitidez do FSR 1", "Nitidez de FSR 1"},
    {"2.0 · soft", "2.0 · suave", "2.0 · suave"},
    {"0.0 · sharpest", "0.0 · máxima", "0.0 · máxima"},
    {"RCAS strength in stops: 0 is the strongest. Used with AMD FSR 1, also when the frame is already "
     "1080p.",
     "Força do RCAS: 0 é a maior. Vale com o AMD FSR 1, mesmo quando a imagem já é 1080p.",
     "Fuerza de RCAS: 0 es la mayor. Se usa con AMD FSR 1, incluso si la imagen ya es 1080p."},
    {"Output", "Saída", "Salida"},
    {"The PS4's video output: 1080p at 60 Hz. Smaller frames are scaled up to it.",
     "A saída de vídeo do PS4: 1080p a 60 Hz. Imagens menores são ampliadas até ela.",
     "La salida de vídeo de la PS4: 1080p a 60 Hz. Las imágenes más pequeñas se amplían."},
    {"Frame rate cap", "Limite de FPS", "Límite de FPS"},
    {"Unlocked", "Sem limite", "Sin límite"},
    {"Paces the frames shown. 30 gives even frame times when 60 is out of reach; the game may cap itself "
     "too.",
     "Controla o ritmo dos quadros. 30 deixa a imagem regular quando não dá para chegar a 60; o jogo "
     "também pode ter o próprio limite.",
     "Marca el ritmo de los fotogramas. 30 da una imagen regular cuando no se llega a 60; el juego también"
     " puede limitarse solo."},
    {"V-sync", "Sincronia vertical", "Sincronía vertical"},
    {"Waits for the screen's refresh before showing a frame. Off shows it at once: lower latency, with "
     "tearing.",
     "Espera a tela atualizar antes de mostrar um quadro. Desligado mostra na hora: responde mais rápido, "
     "mas a imagem pode \"rasgar\".",
     "Espera a que la pantalla se actualice antes de mostrar un fotograma. Desactivado lo muestra al "
     "momento: menos retraso, pero con cortes en la imagen."},
    {"Replay thread", "Gráficos em paralelo", "Gráficos en paralelo"},
    {"Turns the game's graphics commands into GPU work on a thread of its own while the game prepares the "
     "next frame. Off if a scene flickers with it.",
     "Prepara o trabalho da GPU em paralelo, enquanto o jogo monta o próximo quadro. Desligue se alguma "
     "cena piscar.",
     "Prepara el trabajo de la GPU en paralelo, mientras el juego monta el siguiente fotograma. "
     "Desactívalo si alguna escena parpadea."},
    {"Early GPU start", "Adiantar a GPU", "Adelantar la GPU"},
    {"Every 1 ms", "A cada 1 ms", "Cada 1 ms"},
    {"Every 1.5 ms", "A cada 1,5 ms", "Cada 1,5 ms"},
    {"Every 3 ms", "A cada 3 ms", "Cada 3 ms"},
    {"Hands finished parts of a frame to the GPU while the rest is still being prepared, instead of all at"
     " the end. Off if a scene flickers with it.",
     "Entrega à GPU as partes prontas do quadro enquanto o resto é preparado, e não tudo no fim. Desligue "
     "se alguma cena piscar.",
     "Entrega a la GPU las partes listas del fotograma mientras se prepara el resto, y no todo al final. "
     "Desactívalo si alguna escena parpadea."},
    {"New shaders", "Efeitos novos", "Efectos nuevos"},
    {"Effects late", "Efeitos depois", "Efectos después"},
    {"Objects late", "Objetos depois", "Objetos después"},
    {"While a new shader is not ready. Effects late: a new particle or glow appears a few frames later, "
     "all else waits. Wait: the frame is held (a short hitch). Objects late: new objects too; the sky and "
     "menus never.",
     "Enquanto um shader novo não está pronto. Efeitos depois: partículas e brilhos surgem alguns quadros "
     "depois. Esperar: a imagem para um instante. Objetos depois: objetos novos também; céu e menus nunca.",
     "Mientras un shader nuevo no está listo. Efectos después: partículas y brillos aparecen algo más "
     "tarde. Esperar: la imagen se detiene un instante. Objetos después: también los objetos nuevos; cielo"
     " y menús nunca."},
    {"Occlusion queries", "Testes de visibilidade", "Pruebas de visibilidad"},
    {"The GPU's visibility tests for the game. Off answers \"visible\" at once and draws everything; some "
     "games need them on.",
     "A GPU testa o que está visível para o jogo. Desligado responde \"visível\" na hora e desenha tudo; "
     "alguns jogos precisam dele ligado.",
     "La GPU comprueba qué es visible para el juego. Desactivado responde \"visible\" al momento y lo dibuja"
     " todo; algunos juegos lo necesitan activado."},
    {"GPU write flush", "Leitura de dados da GPU", "Lectura de datos de la GPU"},
    {"Lazy · fast", "Adiada · rápida", "Diferida · rápida"},
    {"Eager", "Imediata", "Inmediata"},
    {"Lazy reads data written by shaders back once per GPU run; Eager does it after every write: slower, "
     "for problems.",
     "Adiada lê os dados dos shaders uma vez por execução da GPU; Imediata lê depois de cada escrita: mais"
     " lenta, para resolver problemas.",
     "Diferida lee los datos de los shaders una vez por ejecución de la GPU; Inmediata lo hace tras cada "
     "escritura: más lenta, para resolver problemas."},
    {"Placed GPU memory", "Memória direta da GPU", "Memoria directa de la GPU"},
    {"Off · copies", "Desligada · copia", "Desactivada · copia"},
    {"Map · testing", "Mapear · em teste", "Mapear · en prueba"},
    {"Map lets the GPU use the game's memory pools in place, without copying them every frame. Off copies "
     "them. Map has not been tried on a console yet: if the game stops, set it back to Off.",
     "Mapear deixa a GPU usar a memória do jogo direto, sem copiar a cada quadro. Ainda não foi testado em"
     " um console: se o jogo parar, volte para Desligada.",
     "Mapear deja que la GPU use la memoria del juego directamente, sin copiarla en cada fotograma. Aún no"
     " se ha probado en una consola: si el juego se detiene, vuelve a Desactivada."},
    {"Native HLE code", "Funções nativas", "Funciones nativas"},
    {"Runs native x86-64 versions of the game's hottest library functions instead of their recompiled "
     "code.",
     "Usa versões nativas (x86-64) das funções mais usadas pelo jogo, em vez do código recompilado.",
     "Usa versiones nativas (x86-64) de las funciones más usadas por el juego, en lugar del código "
     "recompilado."},
    {"Direct library calls", "Chamadas diretas", "Llamadas directas"},
    {"Calls between the game's modules jump straight to their target instead of looking it up on every "
     "call.",
     "As chamadas entre as partes do jogo vão direto ao destino, em vez de procurá-lo toda vez.",
     "Las llamadas entre las partes del juego van directas a su destino, en vez de buscarlo cada vez."},
    {"Short branch lookup", "Busca rápida de saltos", "Búsqueda rápida de saltos"},
    {"Indirect jumps of the game code find the functions they went to lately in a small table. Not "
     "measured on a console yet: compare the frame time with it Off.",
     "Os saltos indiretos do código acham numa tabela pequena as funções usadas há pouco. Ainda não foi "
     "medido em um console: compare o tempo de quadro com ele desligado.",
     "Los saltos indirectos del código buscan en una tabla pequeña las funciones usadas hace poco. Aún no "
     "se ha medido en una consola: compara el tiempo de fotograma con él desactivado."},
    {"Game threads", "Tarefas do jogo", "Tareas del juego"},
    {"As on the console", "Como no console", "Como en la consola"},
    {"All cores \xc2\xb7 testing", "Todos os núcleos · teste", "Todos los núcleos · prueba"},
    {"As on the console: the threads of one Switch core take turns. All cores lets them run at once: more speed with "
     "several players, but a game that counts on the turns may crash.",
     "Como no console: as tarefas de um núcleo do Switch se revezam. Todos os núcleos roda tudo ao mesmo tempo: mais "
     "rápido com vários jogadores, mas o jogo pode fechar.",
     "Como en la consola: las tareas de un núcleo de la Switch se turnan. Todos los núcleos las ejecuta a la vez: más "
     "rápido con varios jugadores, pero puede cerrarse."},
    {"PS4 Pro: turn on Boost Mode for more FPS", "PS4 Pro: ligue o Modo Boost para mais FPS",
     "PS4 Pro: activa el modo Boost para más FPS"},
    {"CPU clock", "Velocidade da CPU", "Velocidad de la CPU"},
    {"The clock the cores run at, measured. A PS4 Pro in Boost Mode (Settings > System) runs them at 2.13 "
     "GHz instead of 1.6.",
     "A velocidade medida dos núcleos. Um PS4 Pro no Modo Boost (Configurações > Sistema) usa 2,13 GHz em "
     "vez de 1,6.",
     "La velocidad medida de los núcleos. Una PS4 Pro en modo Boost (Ajustes > Sistema) usa 2,13 GHz en "
     "lugar de 1,6."},
    {"Frame generation", "Geração de quadros", "Generar fotogramas"},
    {"Makes a frame between each two of the game's from its motion vectors and optical flow (after AMD FSR"
     " 3.1): smoother motion when the GPU has time to spare, about one frame more latency.",
     "Cria um quadro entre cada dois do jogo, pelo movimento da imagem (como o AMD FSR 3.1): mais fluidez "
     "quando a GPU tem folga, com cerca de um quadro a mais de atraso.",
     "Crea un fotograma entre cada dos del juego, a partir del movimiento (como AMD FSR 3.1): más fluidez "
     "si la GPU tiene margen, con cerca de un fotograma más de retraso."},
    {"Motion source", "Origem do movimento", "Origen del movimiento"},
    {"Game, checked", "Jogo, conferido", "Juego, verificado"},
    {"Game as is", "Jogo, sem conferir", "Juego, sin verificar"},
    {"Flow only", "Só pela imagem", "Solo por la imagen"},
    {"Game, checked uses the game's motion vectors where they explain the pictures (animated characters "
     "can have wrong ones) and optical flow elsewhere. Game as is trusts every vector. Flow only ignores "
     "them.",
     "Conferido usa o movimento informado pelo jogo onde ele bate com a imagem e, no resto, o fluxo "
     "óptico. Sem conferir confia em tudo. Só pela imagem ignora o jogo.",
     "Verificado usa el movimiento que da el juego donde coincide con la imagen y, en el resto, el flujo "
     "óptico. Sin verificar confía en todo. Solo por la imagen lo ignora."},
    {"Flow detail", "Detalhe do fluxo", "Detalle del flujo"},
    {"Half", "Metade", "Mitad"},
    {"Quarter · faster", "Um quarto · mais rápido", "Un cuarto · más rápido"},
    {"The optical flow's finest level: half the game's frame size, or a quarter: less GPU time, coarser "
     "motion.",
     "O nível mais fino do fluxo óptico: metade do tamanho da imagem, ou um quarto: menos GPU, movimento "
     "menos preciso.",
     "El nivel más fino del flujo óptico: la mitad del tamaño de la imagen, o un cuarto: menos GPU, "
     "movimiento menos preciso."},
    {"Interface handling", "Textos e menus", "Textos y menús"},
    {"How generated frames keep menus and text sharp. Auto uses the frame from before the game drew its "
     "interface when it can, else Mask: they come from the real frame. None interpolates everything.",
     "Como manter menus e textos nítidos nos quadros criados. Automático usa a imagem de antes da "
     "interface, se puder; senão, Máscara: eles vêm do quadro real. Nenhum interpola tudo.",
     "Cómo mantener nítidos los menús y textos en los fotogramas creados. Automático usa la imagen previa "
     "a la interfaz si puede; si no, Máscara: vienen del fotograma real. Ninguno interpola todo."},
    {"Debug view", "Visão de análise", "Vista de análisis"},
    {"Motion vectors", "Vetores de movimento", "Vectores de movimiento"},
    {"Interface mask", "Máscara da interface", "Máscara de la interfaz"},
    {"Optical flow", "Fluxo óptico", "Flujo óptico"},
    {"Rules", "Regras", "Reglas"},
    {"Generated only", "Só os criados", "Solo los creados"},
    {"Shows what frame generation works from, to send with a report. Generated only shows nothing but the "
     "made frames.",
     "Mostra em que a geração de quadros se baseia, para enviar em um relato. Só os criados mostra apenas "
     "os quadros gerados.",
     "Muestra en qué se basa la generación de fotogramas, para enviar en un informe. Solo los creados "
     "muestra únicamente los generados."},
    {"Frame counter", "Contador de FPS", "Contador de FPS"},
    {"Detailed", "Detalhado", "Detallado"},
    {"Frames a second in a corner. Detailed adds the frame times, a graph of the last 120 frames and the "
     "GPU's work.",
     "Os quadros por segundo em um canto. Detalhado soma os tempos, um gráfico dos últimos 120 quadros e o"
     " trabalho da GPU.",
     "Los fotogramas por segundo en una esquina. Detallado añade los tiempos, un gráfico de los últimos "
     "120 fotogramas y el trabajo de la GPU."},
    {"Position", "Posição", "Posición"},
    {"Top left", "Acima, à esquerda", "Arriba, izquierda"},
    {"Top right", "Acima, à direita", "Arriba, derecha"},
    {"Bottom left", "Abaixo, à esquerda", "Abajo, izquierda"},
    {"Bottom right", "Abaixo, à direita", "Abajo, derecha"},
    {"The counter's corner. While this menu covers the left side, a counter there moves to the right.",
     "O canto do contador. Enquanto este menu cobre o lado esquerdo, um contador ali passa para a direita.",
     "La esquina del contador. Mientras este menú cubre el lado izquierdo, un contador ahí pasa a la "
     "derecha."},
    {"Button icons", "Ícones dos botões", "Iconos de los botones"},
    {"The buttons the game shows in its menus and hints. PlayStation: as they are on this controller.",
     "Os botões que o jogo mostra nos menus e dicas. PlayStation: como neste controle.",
     "Los botones que muestra el juego en sus menús y ayudas. PlayStation: como en este mando."},
    {"Motion controls", "Sensor de movimento", "Sensor de movimiento"},
    {"The controller's motion sensors, for games that react to a shake or a turn. Off keeps the controller"
     " still for the game.",
     "Os sensores do controle, para jogos que reagem a balançar ou girar. Desligado faz o jogo ver o "
     "controle parado.",
     "Los sensores del mando, para juegos que reaccionan al agitarlo o girarlo. Desactivado hace que el "
     "juego vea el mando quieto."},
    {"Capture a frame", "Capturar a imagem", "Capturar la imagen"},
    {"Capture", "Capturar", "Capturar"},
    {"Closes the menu and saves the next frame completely: its passes, draws, shaders and what it takes to"
     " replay it, in diag/. What to send when something looks wrong on screen.",
     "Fecha o menu e salva o próximo quadro por completo na pasta diag/, com tudo o que foi usado para "
     "desenhá-lo. É o que enviar quando algo aparece errado na tela.",
     "Cierra el menú y guarda el siguiente fotograma completo en la carpeta diag/, con todo lo usado para "
     "dibujarlo. Es lo que hay que enviar si algo se ve mal en la pantalla."},
    {"Capture shortcut", "Atalho de captura", "Atajo de captura"},
    {"Press together to capture the next frame. The game does not see them then; one alone reaches it a "
     "little later. For the touchpad, click its left half.",
     "Aperte juntos para capturar o próximo quadro. O jogo não os recebe nessa hora; um sozinho chega a "
     "ele um pouco depois. No touchpad, clique no lado esquerdo.",
     "Púlsalos juntos para capturar el siguiente fotograma. El juego no los recibe en ese momento; uno "
     "solo le llega algo después. En el panel táctil, pulsa el lado izquierdo."},
    {"Record a CPU profile", "Gravar perfil da CPU", "Grabar perfil de la CPU"},
    {"Record", "Gravar", "Grabar"},
    {"Closes the menu, then samples every game thread for the profile length: where the CPU's time goes "
     "when the game is slow. Saved in profiles/.",
     "Fecha o menu e registra o que cada parte do jogo faz: mostra onde o tempo da CPU é gasto quando o "
     "jogo está lento. Salvo em profiles/.",
     "Cierra el menú y registra qué hace cada parte del juego: muestra en qué se va el tiempo de la CPU "
     "cuando el juego va lento. Se guarda en profiles/."},
    {"Profile length", "Duração do perfil", "Duración del perfil"},
    {"How long a CPU profile records.", "Por quanto tempo o perfil da CPU grava.", "Cuánto tiempo graba el perfil de la CPU."},
    {"Thread report", "Relatório de threads", "Informe de hilos"},
    {"Write", "Escrever", "Escribir"},
    {"Writes every game thread's state now (what it waits on, its last system call, its calls) to "
     "hang.log.",
     "Escreve em hang.log o estado de cada thread do jogo agora: o que ela espera, a última chamada ao "
     "sistema e as funções em uso.",
     "Escribe en hang.log el estado de cada hilo del juego ahora: qué espera, su última llamada al sistema"
     " y sus funciones."},
    {"Freeze report", "Relatório de travamento", "Informe de bloqueo"},
    {"When no frame is shown for the time below, writes the thread report to hang.log, and again at three "
     "times it: what to send after a freeze.",
     "Quando nenhum quadro aparece pelo tempo abaixo, escreve o relatório de threads em hang.log, e de "
     "novo no triplo do tempo. É o que enviar depois de um travamento.",
     "Cuando no se muestra ningún fotograma durante el tiempo de abajo, escribe el informe de hilos en "
     "hang.log, y otra vez al triple. Es lo que hay que enviar tras un bloqueo."},
    {"Freeze after", "Travou depois de", "Bloqueado tras"},
    {"How long without a new frame counts as a freeze.",
     "Quanto tempo sem um quadro novo conta como travamento.",
     "Cuánto tiempo sin un fotograma nuevo cuenta como bloqueo."},
    {"Long-wait log", "Registro de esperas", "Registro de esperas"},
    {"Logs a game thread that waited this long for a lock, a condition or another thread, with what it "
     "waited on and its caller.",
     "Registra a thread do jogo que esperou esse tempo por outra ou por um recurso, com o que ela esperava"
     " e quem a chamou.",
     "Registra el hilo del juego que esperó ese tiempo a otro o a un recurso, con lo que esperaba y quién "
     "lo llamó."},
    {"GPU timings", "Tempos da GPU", "Tiempos de la GPU"},
    {"Times every GPU submission with timestamps, for the detailed counter and the log.",
     "Mede cada envio à GPU, para o contador detalhado e o registro.",
     "Mide cada envío a la GPU, para el contador detallado y el registro."},
    {"GPU pass timing", "Tempo das etapas da GPU", "Tiempo de las etapas de la GPU"},
    {"Times every render pass on the GPU: the slowest in the detailed frame counter, the top ten in the "
     "log every 10 s.",
     "Mede cada etapa do desenho na GPU: a mais lenta no contador detalhado e as dez maiores no registro, "
     "a cada 10 s.",
     "Mide cada etapa del dibujo en la GPU: la más lenta en el contador detallado y las diez mayores en el"
     " registro, cada 10 s."},
    {"Hide a pass", "Ocultar uma etapa", "Ocultar una etapa"},
    {"Hides every draw of one render pass of the frame (counted from 1), to find what draws a glitch. Left"
     " / Right step, A turns it off.",
     "Esconde tudo o que uma etapa do quadro desenha (a partir de 1), para achar de onde vem um defeito. "
     "Esquerda / Direita mudam, Confirmar desliga.",
     "Oculta todo lo que dibuja una etapa del fotograma (desde 1), para hallar de dónde viene un fallo. "
     "Izquierda / Derecha cambian, Confirmar lo desactiva."},
    {"Hide a fragment shader", "Ocultar um shader", "Ocultar un shader"},
    {"Hides the draws of the frame's Nth fragment shader. Left / Right step, A turns it off.",
     "Esconde o que é desenhado com o shader de número N do quadro. Esquerda / Direita mudam, Confirmar "
     "desliga.",
     "Oculta lo dibujado con el shader número N del fotograma. Izquierda / Derecha cambian, Confirmar lo "
     "desactiva."},
    {"Show skipped draws", "Mostrar o que faltou", "Mostrar lo omitido"},
    {"Draws what the translation had to skip with debug shaders, so missing geometry shows where it should"
     " be.",
     "Desenha com cores de teste o que a tradução precisou pular, para o que falta aparecer no lugar "
     "certo.",
     "Dibuja con colores de prueba lo que la traducción tuvo que omitir, para que lo que falta aparezca en"
     " su sitio."},
    {"Shader NaN guard", "Proteção contra NaN", "Protección contra NaN"},
    {"Stores 0 where a shader writes NaN to a colour target, as the Switch's GPU does, so no black blocks "
     "stay in the anti-aliasing history. Off for a comparison.",
     "Grava 0 onde um shader escreve um valor inválido (NaN), como a GPU do Switch, para não ficarem "
     "blocos pretos na imagem. Desligue para comparar.",
     "Guarda 0 donde un shader escribe un valor inválido (NaN), como la GPU de la Switch, para que no "
     "queden bloques negros en la imagen. Desactívalo para comparar."},
    {"ASTC textures", "Texturas ASTC", "Texturas ASTC"},
    {"CPU decode", "Pela CPU", "Por la CPU"},
    {"Auto lets the GPU read ASTC textures where it can; CPU decode decodes them on the CPU (slower); Off "
     "leaves them undecoded. Applies to textures loaded after the change.",
     "Automático deixa a GPU ler as texturas ASTC quando pode; Pela CPU as converte no processador (mais "
     "lento); Desligado não converte. Vale para texturas carregadas depois.",
     "Automático deja que la GPU lea las texturas ASTC si puede; Por la CPU las convierte en el procesador"
     " (más lento); Desactivado no las convierte. Vale para las que se carguen después."},
    {"Capture pass images", "Imagens das etapas", "Imágenes de las etapas"},
    {"A frame capture also saves a small picture of every render pass, to see where a glitch first "
     "appears.",
     "A captura também salva uma imagem pequena de cada etapa do desenho, para ver onde o defeito começa.",
     "La captura también guarda una imagen pequeña de cada etapa del dibujo, para ver dónde empieza el "
     "fallo."},
    {"Capture replay data", "Dados para reproduzir", "Datos para reproducir"},
    {"A frame capture also saves the GPU commands and memory, so the frame can be replayed exactly on the "
     "PC (50-200 MB). Off saves only the pictures and lists.",
     "A captura também salva os comandos e a memória da GPU, para reproduzir o quadro igual no PC (50-200 "
     "MB). Desligado salva só as imagens e listas.",
     "La captura también guarda los comandos y la memoria de la GPU, para reproducir el fotograma igual en"
     " el PC (50-200 MB). Desactivado guarda solo las imágenes y listas."},
    {"Last pictures", "Últimas imagens", "Últimas imágenes"},
    {"Every one", "Todas", "Todas"},
    {"Every 2nd", "Uma a cada 2", "Una de cada 2"},
    {"Every 4th", "Uma a cada 4", "Una de cada 4"},
    {"A frame capture also saves the last 80 pictures shown, small: a fault of a few pictures is still in "
     "them when you press the shortcut.",
     "A captura também salva, em tamanho pequeno, as últimas 80 imagens mostradas: um defeito rápido ainda"
     " estará nelas quando você apertar o atalho.",
     "La captura también guarda, en pequeño, las últimas 80 imágenes mostradas: un fallo breve seguirá en "
     "ellas cuando pulses el atajo."},
    {"Performance log", "Registro de desempenho", "Registro de rendimiento"},
    {"Every 10 s", "A cada 10 s", "Cada 10 s"},
    {"Every second", "A cada segundo", "Cada segundo"},
    {"Frame rate, CPU and GPU times and draw counts in the log.",
     "Quadros por segundo, tempos de CPU e GPU e número de desenhos no registro.",
     "Fotogramas por segundo, tiempos de CPU y GPU y número de dibujos en el registro."},
    {"Build", "Versão", "Versión"},
    {"Game", "Jogo", "Juego"},
    {"Player 1", "Jogador 1", "Jugador 1"},
    {"Player 2", "Jogador 2", "Jugador 2"},
    {"Shaders", "Shaders", "Shaders"},
    {"Settings", "Configurações", "Ajustes"},
    {"Restore defaults", "Restaurar padrões", "Restaurar valores"},
    {"Restore", "Restaurar", "Restaurar"},
    {"Every setting in this menu back to its default, saved when the menu closes.",
     "Volta todas as opções deste menu ao padrão. Salva quando o menu fecha.",
     "Devuelve todas las opciones de este menú a su valor inicial. Se guarda al cerrar el menú."},
    {"Settings saved", "Configurações salvas", "Ajustes guardados"},
    {"Could not save the settings", "Não foi possível salvar", "No se pudo guardar"},
    {"Frame capture is not in this build", "A captura não existe nesta versão", "La captura no está en esta versión"},
    {"The CPU profiler is not in this build", "O perfil da CPU não existe nesta versão", "El perfil de la CPU no está en esta versión"},
    {"Thread reports are not in this build", "O relatório não existe nesta versão", "El informe no está en esta versión"},
    {"Defaults restored: saved when the menu closes",
     "Padrões restaurados: salva ao fechar o menu",
     "Valores restaurados: se guardan al cerrar el menú"},
    {"Recording a CPU profile · %d s", "Gravando perfil da CPU · %d s", "Grabando perfil de la CPU · %d s"},
    {"Thread report written to hang.log", "Relatório salvo em hang.log", "Informe guardado en hang.log"},
    {"not measured", "não medida", "sin medir"},
    {"Waiting for frames", "Esperando quadros", "Esperando fotogramas"},
    {"No · a base PS4", "Não · PS4 comum", "No · PS4 normal"},
    {"Boost Mode off", "Modo Boost desligado", "Modo Boost desactivado"},
    {"Base mode · no Boost", "Modo normal · sem Boost", "Modo normal · sin Boost"},
    {"No graphics in this run", "Sem gráficos nesta execução", "Sin gráficos en esta ejecución"},
    {"Translated as needed", "Traduzidos quando preciso", "Traducidos cuando hace falta"},
    {" (next start)", " (ao reiniciar)", " (al reiniciar)"},
    {"QUICK MENU", "MENU RÁPIDO", "MENÚ RÁPIDO"},
    {"%d–%d of %d", "%d–%d de %d", "%d–%d de %d"},
    {"NEXT START", "AO REINICIAR", "AL REINICIAR"},
    {"changed: applies when the game is started again",
     "alterado: vale quando o jogo for aberto de novo",
     "cambiado: se aplica al abrir el juego de nuevo"},
    {"applies when the game is started again", "vale quando o jogo for aberto de novo", "se aplica al abrir el juego de nuevo"},
    {"Move", "Mover", "Mover"},
    {"Change", "Mudar", "Cambiar"},
    {"Switch", "Alternar", "Alternar"},
    {"Select", "Escolher", "Elegir"},
    {"Close", "Fechar", "Cerrar"},
    {"Tab", "Aba", "Pestaña"},
    {"%.1f–%.1f ms over the last second", "%.1f–%.1f ms no último segundo", "%.1f–%.1f ms en el último segundo"},
    {"All controllers are connected", "Todos os controles conectados", "Todos los mandos conectados"},
    {"Connect %d controllers", "Conecte %d controles", "Conecta %d mandos"},
    {"Connect a second controller", "Conecte um segundo controle", "Conecta un segundo mando"},
    {"Connect the controller of player %d", "Conecte o controle do jogador %d", "Conecta el mando del jugador %d"},
    {"Press its PS button and choose a user. The game then goes on by itself.",
     "Aperte o botão PS dele e escolha um usuário. O jogo continua sozinho.",
     "Pulsa su botón PS y elige un usuario. El juego sigue solo."},
    {"The game goes on.", "O jogo vai continuar.", "El juego continúa."},
    {"Player %d", "Jogador %d", "Jugador %d"},
    {"Connected", "Conectado", "Conectado"},
    {"Not connected", "Não conectado", "No conectado"},
    {"Cancel", "Cancelar", "Cancelar"},
    {" · waits for a game of two", " · espera um jogo para dois", " · espera un juego de dos"},
    {"None · press a second controller's PS button",
     "Nenhum · aperte PS em outro controle",
     "Ninguno · pulsa PS en otro mando"},
    {"No controller", "Sem controle", "Sin mando"},
    {"%s's controller%s", "Controle de %s%s", "Mando de %s%s"},
    {"Controller %d%s", "Controle %d%s", "Mando %d%s"},
    {"Capture %d…", "Captura %d…", "Captura %d…"},
    {"No capture: no graphics layer", "Sem captura: não há gráficos", "Sin captura: no hay gráficos"},
    {"nearly done", "quase pronto", "casi listo"},
    {"%.0f MiB left", "faltam %.0f MiB", "faltan %.0f MiB"},
    {"Saving capture %d · %s", "Salvando captura %d · %s", "Guardando captura %d · %s"},
    {"Capture %d failed", "A captura %d falhou", "La captura %d falló"},
    {"Capture %d saved · %.0f MiB", "Captura %d salva · %.0f MiB", "Captura %d guardada · %.0f MiB"},
};
enum { N = sizeof WORDS / sizeof *WORDS };

static int language(void) {
    static uint32_t seen;
    static int lang = -1;
    const uint32_t g = settings_generation();
    if (__atomic_load_n(&lang, __ATOMIC_ACQUIRE) < 0 || __atomic_load_n(&seen, __ATOMIC_RELAXED) != g) {
        const char *v = settings_get("menu_language", "auto");
        const int l = !strcmp(v, "en") ? 0 : !strcmp(v, "pt") ? 1 : !strcmp(v, "es") ? 2 : host_language();
        __atomic_store_n(&seen, g, __ATOMIC_RELAXED);
        __atomic_store_n(&lang, l, __ATOMIC_RELEASE);
        return l;
    }
    return lang;
}

const char *menu_tr(const char *en) {
    const int l = language();
    if (l <= 0 || !en) return en;
    for (int i = 0; i < N; i++)
        if (!strcmp(WORDS[i].en, en)) return l == 1 ? WORDS[i].pt : WORDS[i].es;
    return en;
}
