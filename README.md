# AutoLayout IA

Mod de Geode para Geometry Dash 2.2091 (Windows y Android) que genera layouts en el editor.

## Descargar
1. Abre la pestaña **Actions** de este repositorio.
2. Entra a la ejecucion mas reciente con palomita verde.
3. Abajo, en **Artifacts**, descarga **AutoLayout** (necesitas iniciar sesion en GitHub).
4. Descomprime y copia el archivo `.geode` a la carpeta `geode/mods` de tu juego. Reinicia el juego.

Necesitas [Geode](https://geode-sdk.org/install) 6.1.0 o mas nuevo.

## Usar
1. Pon la cancion en los ajustes del nivel. El primer pulso debe sonar al empezar (ajusta el **offset** de la cancion).
2. Usa un nivel vacio: el ritmo se calcula desde el inicio.
3. Pausa y toca **Layout IA**. Escribe el BPM o toca **Toca al ritmo** varias veces mientras escuchas.
4. Elige cancion calmada, normal o alocada, y la dificultad.
5. **Aleatorio** funciona sin clave. **Con IA** necesita una API key gratis de https://aistudio.google.com (boton **Clave**).

No compartas tu API key ni la subas al repositorio.

## Limitaciones
- El mod no escucha la musica: usa el BPM que le das.
- Las medidas de salto son aproximadas: verifica el layout jugandolo.
- **Borrar ultimo** quita el layout recien creado.
