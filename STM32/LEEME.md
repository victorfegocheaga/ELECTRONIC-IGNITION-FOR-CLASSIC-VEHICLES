# Encendido: adaptación STM32F103C8 / Arduino

## Uso
1. Abre esta carpeta en VS Code con PlatformIO, o sustituye `src/main.cpp` de tu proyecto por el adjunto.
2. Usa el `platformio.ini` incluido (plataforma fijada a ststm32@20.0.0). Compila con PlatformIO: Build.
3. Programa con ST-LINK. Mantén PA13 (SWDIO) y PA14 (SWCLK) disponibles.
4. Comprueba primero PA9 con osciloscopio/analizador lógico, sin conectar la etapa de potencia.

## Conexiones
| Señal | Pin | Observación |
|---|---|---|
| Control del driver IGBT | PA9 | HIGH = cargar, LOW = cortar, igual que el original. No conectar la puerta de potencia directamente al MCU. |
| Hall | PA10 | INPUT_PULLUP, interrupción CHANGE; adaptar la señal a 3,3 V. |
| LED de estado | PC13 | Encendido continuamente; LOW activa el LED integrado habitual en placas Blue Pill. |
| Monitor TX USART3 | PB10 | Al RX de un adaptador USB-UART TTL de 3,3 V. |
| Monitor RX USART3 | PB11 | Al TX del adaptador si se necesita; este programa no recibe comandos. |
| Referencia UART | GND lógica | Compartida con el adaptador, respetando el aislamiento de tu ECU. |
| SWDIO / SWCLK | PA13 / PA14 | Reservados para ST-LINK. |

PA13/PA14 quedan reservados para SWDIO/SWCLK; el LED se controla por PC13. Un ST-LINK básico no proporciona necesariamente puerto serie. El micro-USB de la placa tampoco actúa como monitor USB CDC con esta configuración. USART3 se abre explícitamente para evitar que `Serial.begin()` ocupe PA9/PA10.

## Qué se conserva
- Tabla original de avance y su interpolación; actualización al variar al menos 30 RPM.
- Dwell fijo de 3000 us; no se calcula en función de la batería.
- Un pulso por vuelta, máximo admitido 10000 RPM.
- Validación de LOW >=200 us y medida entre flancos de bajada.
- Referencia angular de 360 grados y timeout de 500000 us.
- Si ya está cargando, no se reprograma el disparo. Si se procesa tarde, se cancela la espera.

## Cambios
- Temporizador exclusivo TIM2 mediante HardwareTimer + modo one-pulse OPM. Cada vencimiento detiene el contador; la ISR rearma la siguiente fase.
- `setOverflow(..., MICROSEC_FORMAT)` adapta el prescaler para admitir esperas superiores a 65535 us. La resolución depende del periodo; no se presupone un contador de 32 bits.
- Eliminadas las API ESP32. Las secciones críticas guardan/restauran PRIMASK, también en contextos anidados.
- Segunda comprobación del estado de carga dentro de la sección crítica, y timeout comprobado/resetado de forma atómica.
- Telemetría compacta cada 500 ms, omitida si no cabe en el buffer. `ADVx100=2600` equivale a 26 grados; LOW y WAIT están en us. WAIT es el último retardo programado, no una cuenta atrás.

## Prueba en banco
Genera pulsos Hall de nivel lógico 3,3 V, con LOW de 300 us y un pulso por vuelta. El primer pulso solo sincroniza; el segundo permite calcular RPM y programar.

| RPM | Periodo Hall | Avance | Bajada Hall → chispa ideal | Dwell nominal |
|---|---|---|---|---|
| 200 | 300000 us | 6° | 295000 us | 3000 us |
| 1000 | 60000 us | 8° | 58666,7 us | 3000 us |
| 3000 | 20000 us | 26° | 18555,6 us | 3000 us |
| 10000 | 6000 us | 28° | 5533,3 us | 3000 us |

Son valores teóricos, no mediciones. Las escrituras GPIO y el rearme se hacen en software: hay latencia y cuantización. Mide dwell y posición de chispa reales, también con monitor conectado y al variar RPM. One-pulse detiene el contador, no fuerza PA9 a LOW; el corte depende de que se ejecute la ISR. No es una protección independiente frente a un bloqueo del firmware.

Comprueba además: rechazo de LOW <200 us, rechazo de intervalos <6000 us, parada tras ausencia de pulsos, reinicio y estado inactivo al arrancar. La electrónica debe mantener el driver apagado durante reset/programación (polarización externa adecuada).

## Supuestos que requieren tu validación
- Ángulo CKP→PMS =360° y un pulso por vuelta se han conservado: confirmar geometría real.
- El pulso solo se valida al terminar el LOW; si acaba después del instante previsto de carga, se omite el disparo.
- El timeout de 0,5 s limita la sincronización a muy bajas RPM (por debajo de unas 120 RPM con un pulso/vuelta).
- No hay compensación de aceleración ni adaptación del dwell a tensión.
- La placa y su reloj deben coincidir con la variante genericSTM32F103C8. Una PCB propia con otro cristal/reloj requiere configuración acorde.
- No usar TIM2 simultáneamente para otra biblioteca o PWM.

## Fuentes
- STM32duino HardwareTimer: https://stm32duino.github.io/dev/HardwareTimer-library/
- STM32F103x8/xB datasheet: https://www.st.com/resource/en/datasheet/stm32f103c8.pdf

## Validación realizada
- Compilación ARM real y enlace correctos, PlatformIO ststm32 20.0.0, STM32duino 3.0.0, GCC ARM 12.3.1, genericSTM32F103C8.
- Flash: 20996/65536 bytes. RAM estática: 1780/20480 bytes (no incluye el máximo uso de pila en ejecución).
- Pruebas de lógica en host con GPIO/temporizador simulados: sincronización y 3000 RPM, interpolación, pulso corto, RPM imposible, secuencia espera→carga→corte, no reprogramar durante carga, espera larga a 200 RPM, cancelación tardía, timeout y rollover de micros; correctas.
- No se ha programado ni medido una placa real. Las pruebas host no verifican registros, latencia real, reloj, cableado ni inmunidad EMI.
- Se incluye selección de HardwareSerial para core 2.x y Uart para core 3.x; la compilación real se ha comprobado con 3.0.0.
