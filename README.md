# Retro Indie Vocal Studio

VST3 y aplicación independiente para Windows (C++ / JUCE 8).

## Compilar en GitHub
1. Sube el contenido de esta carpeta (incluida `.github`) a un repositorio.
2. Abre **Actions > Build Windows** y espera a que termine.
3. Descarga el artefacto. Copia la carpeta `.vst3` a `C:\Program Files\Common Files\VST3`.

En la app independiente, abre **Options > Audio/MIDI Settings** para elegir dispositivos y desmarca
el silencio de entrada. Usa auriculares para evitar acoples. Con micrófono Bluetooth, Windows suele bajar
la calidad del audio y añadir latencia.

## Estado
Implementado (pendiente de compilar y probar): ganancia, low cut, presencia, compresor, onda original y
procesada, niveles, detección de nota, grabación WAV (señal con ganancia de entrada, sin EQ ni compresión).

Pendiente: corrección de afinación, reproducción y transporte, análisis y AUTO MIX, resto de efectos,
presets, avisos Bluetooth y diseño gráfico final (carretes, agujas VU, madera).
