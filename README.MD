# 🎵 Vibe-Visualizer

Un visualizador de audio minimalista y ligero para la terminal de Windows con la estética limpia. `Vibe-Visualizer` captura el audio del sistema en tiempo real, procesa las frecuencias mediante la Transformada Rápida de Fourier (FFT) y muestra las barras animadas junto con los metadatos de la canción que está sonando.

## Características

* **Espectro de Frecuencias:** Animación fluida generada con bloques Unicode de forma eficiente.
* **Carátula en Arte ASCII / Bloques ANSI:** Captura nativa de la carátula en reproducción (WinRT GSMTC) y renderizado en tiempo real con bloques Unicode (`▀`) y colores ANSI TrueColor de 24 bits.
* **Detección Automática:** Muestra el título de la canción y el artista centrado abajo en tiempo real.
* **Alto Rendimiento:** Renderizado directo en la terminal mediante códigos de escape ANSI, evitando parpadeos y uso excesivo de CPU.
* **Compatibilidad Nativa:** Diseñado para correr directamente en Windows Terminal sin necesidad de WSL ni dependencias externas pesadas.

## Inspiración

Vibe-Visualizer fue inspirado al proyecto [CAVA](https://github.com/karlstav/cava) desarrollado por Karl Stavestrand.

[CAVA](https://github.com/karlstav/cava) sirvió como referencia para ciertos conceptos relacionados con el análisis del espectro de frecuencias, la sensibilidad, el suavizado dinámico y la visualización de audio.

[Vibe-Visualizer](https://github.com/4rcher13/Vibe-Visualizer) es una implementación independiente centrada en
Windows Terminal, la captura de audio mediante WASAPI loopback
y la integración de metadatos multimedia.

## Requisitos, Compilación y Ejecución

1. Asegúrate de tener **MSVC (Visual Studio Build Tools)** y **MSYS2 UCRT64 (`gcc`)** instalados.

2. Para compilar el visualizador (`visualizador.exe`) y el módulo nativo de metadatos (`media_helper.dll`), ejecuta:
```bash
.\build.bat
```

3. Ejecuta el visualizador:
```bash
.\visualizador.exe
```

<div align="center">

```text
© DEIDALIUS
```

</div>
