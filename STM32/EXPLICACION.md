# Explicación del Firmware STM32F103C8 – Encendido

## 1. Visión General Estructural

El firmware está diseñado para controlar un sistema de encendido de bobina (IGBT) utilizando un sensor Hall único en una placa **STM32F103C8** (Blue Pill). La arquitectura general se divide en los siguientes módulos principales:

| Módulo | Descripción |
|---|---|
| **Hardware** | Uso de TIM2 como temporizador exclusivo en modo One-Pulse (OPM) para generar el pulso de dwell al bobina. Pines: PA9 (puerta IGBT), PA10 (sensor Hall), PC13 (LED), PB10/PB11 (USART3 para telemetría). |
| **Sensor Hall** | Interrupción CHANGE en el pin PA10 que mide el tiempo entre flancos de bajada (pulso LOW). Proporciona la referencia angular para calcular RPM y adelanto de chispa. |
| **Cálculo de RPM** | A partir del intervalo entre pulsos del sensor se deriva la RPM del motor. Se incluye un timeout de 0.5 s para detectar parada. |
| **Interpolación de Adelanto** | Tabla lookup de 12 entradas que relaciona RPM con ángulo de adelanto (grados). Se realiza interpolación lineal cuando la RPM está entre dos valores de la tabla. |
| **Control IGBT** | Estados: 0 = reposo, 1 = esperando iniciar carga, 2 = bobina cargando. El temporizador TIM2 en modo OPM dispara el dwell y luego apaga el gate. |
| **Telemetría** | Cada 500 ms se envía por USART3: RPM, adelanto (×100), duración del pulso LOW, retardo hasta inicio de carga y estado actual. |
| **Secciones Críticas** | Todas las lecturas/escrituras compartidas entre `loop()` e ISR(s) están protegidas mediante una clase `CriticalSection` que guarda/restaura `PRIMASK`. |

---

## 2. Variables Globales y Estructuras

```cpp
volatile uint32_t dwell_us = 3000;                // DWELL FIJO 3 ms
const uint32_t PULSO_LOW_MIN_US = 200;            // Pulso LOW mínimo válido
const uint32_t TIMEOUT_RPM_US = 500000UL;         // 0,5 s sin pulsos = motor parado
const uint32_t RPM_MAX_VALIDA = 10000;
const uint8_t PULSOS_POR_VUELTA = 1;
const uint32_t INTERVALO_MIN_VALIDO_US = 60000000UL / (RPM_MAX_VALIDA * PULSOS_POR_VUELTA);

const float ANGULO_CKP_A_PMS_DEG = 360.0f;         // Ángulo entre pulso CKP y PMS objetivo

// Clase de sección crítica (usa PRIMASK, funciona también anidado)
class CriticalSection {
  uint32_t previo;
public:
  CriticalSection() : previo(__get_PRIMASK()) { __disable_irq(); __DMB(); }
  ~CriticalSection() { __DMB(); __set_PRIMASK(previo); }
  CriticalSection(const CriticalSection&) = delete;
  CriticalSection& operator=(const CriticalSection&) = delete;
};

// Variables de estado del IGBT
volatile uint8_t estado_igbt = 0; // 0: reposo, 1: esperando iniciar carga, 2: bobina cargando

volatile uint32_t ultimo_retardo_carga_us = 0;
volatile uint32_t ultimo_tiempo_avance_us = 0;
volatile uint32_t ultimo_tiempo_chispa_us = 0;
volatile uint32_t ultimo_periodo_vuelta_us = 0;

// Datos del sensor
volatile uint32_t fall_time_sensor = 0;
volatile uint32_t pulso_previo_sensor = 0;
volatile uint32_t intervalo_sensor = 0;
volatile uint32_t tiempo_pulso_sensor = 0;
volatile uint32_t pulso_valido_sensor_us = 0;
volatile bool NUEVO_DATO_sensor = false;

// RPM y adelanto
float rpm_sensor = 0.0f;
float rpm_usada_avance = -1.0f;
float avance_deg = 0.0f;

// Tabla de avance (RPM → grados)
const uint8_t N_AVANCE = 12;
const uint16_t tablaRPM[N_AVANCE] = {200,400,800,1000,1500,2000,2500,3000,4000,6000,7000,8000};
const float tablaAvance[N_AVANCE] = {6.0,6.0,7.0,8.0,13.0,20.0,23.0,26.0,28.0,28.0,28.0,28.0};
```

---

## 3. Funciones Principales y su Profundidad

### 3.1 `CriticalSection`
- **Propósito**: Proteger cualquier acceso a variables compartidas entre `loop()` e ISRs.
- **Mecanismo**: Deshabilita las interrupciones globales (`__disable_irq()`) y ejecúa una barrera de datos (`__DMB()`). Al destruir, restaura el estado previo.
- **Importancia**: Garantiza atomicidad en lecturas/escrituras de `estado_igbt`, `rpm_sensor`, etc., evitando corrupción de datos en contexto anidado (por eso está prohibido copiar/asignar).

### 3.2 `onHallSensor()` – ISR del sensor Hall
- **Disparo**: `attachInterrupt(HALL_SENSOR, CHANGE)`.
- **Flujo**:
  1. Lee el estado actual del pin.
  2. **Flanco de bajada** (HIGH → LOW): guarda `fall_time_sensor = micros()`.
  3. **Flanco de subida** (LOW → HIGH):
     - Si `fall_time_sensor == 0` (ruido) → retorna.
     - Mide la duración del pulso `tiempo_pulso = ahora - fall_time_sensor`.
     - **Filtro mínimo**: si `tiempo_pulso < 200 us` → ignora.
     - **Primer pulso**: solo almacena como referencia (`pulso_previo_sensor`).
     - **Subsecuentes**: calcula `intervalo = pulso_valido - pulso_previo_sensor`.
     - **Rechazo RPM**: si `intervalo < INTERVALO_MIN_VALIDO_US` (mínimo para 10 000 RPM) → ignora.
     - Almacena `intervalo_sensor`, `tiempo_pulso_sensor`, `pulso_valido_sensor_us` y activa bandera `NUEVO_DATO_sensor`.
- **Depth**: Esta ISR es la puerta de entrada a todo el flujo de cálculo. Todo filtro, validación y actualización de RPM acontecen aquí.

### 3.3 `procesarSensorUnico()`
- **Llamada**: Desde `loop()` cada iteración.
- **Pasos**:
  1. Si `NUEVO_DATO_sensor`:
     - Entra en sección crítica para leer `intervalo_sensor` y `pulso_valido_sensor_us`, y borra la bandera.
     - **Cálculo RPM**: `rpm = 60 000 000 / (intervalo * pulsos_vuelta)`. La constante 60 000 000 deriva de `60 s * 1 000 000 µs/s`.
     - **Actualización de avance**: Llama a `actualizarAvance()` (ver abajo).
     - **Programación IGBT**: Llama a `programarIGBT(instante_sensor)`.
  2. **Timeout**: Si hubo pulsos anteriores y han transcurrido > 500 ms desde el último pulso, se reinicia todo (RPM = 0, estado = 0, timer detenido, limpieza de variables).
- **Depth**: Esta función es el “cerebro” de bucle principal; decide qué hacer con los datos frescos del sensor y gestiona la pérdida de señal.

### 3.4 `obtenerAvance(float rpm)`
- **Interpolación lineal** sobre la tabla `tablaRPM`/`tablaAvance`.
- **Bordes**: Si `rpm <= 200` → devuelve 6.0°; si `rpm >= 8000` → devuelve 28.0°.
- **Bucle**: Recorre los pares de tabla hasta encontrar el intervalo donde `tablaRPM[i] <= rpm <= tablaRPM[i+1]` y fracciona.
- **Depth**: Proporciona el ángulo de adelanto grados según la velocidad actual, permitiendo adelanto mayor a altas RPM.

### 3.5 `actualizarAvance()`
- **Umbral de actualización**: Sólo vuelve a calcular el ángulo si la RPM cambia en ≥ 30 unidades (`UMBRAL_ACTUALIZACION_AVANCE_RPM = 30.0f`).
- **Primera actualización**: Si `rpm_usada_avance < 0` (inicial), siempre calcula.
- **Depth**: Evita cambios bruscos de adelanto cuando la RPM varía levemente, estabilizando la chispa.

### 3.6 `programarIGBT(uint32_t instante_sensor)`
- **Precondiciones**:
  - Si `estado_igbt == 2` (carga en curso) → retorna inmediatamente (no reprogramar).
  - Si `rpm_sensor <= 0` → retorna.
  - Si `avance_deg >= 360°` → retorna (sin adelanto).
- **Cálculos**:
  1. **Período de vuelta**: `60 000 000 / rpm_sensor` µs.
  2. **Tiempo por grado**: `periodo / 360`.
  3. **Tiempo de adelanto**: `avance_deg * tiempo_por_grado`.
  4. **Tiempo de chispa desde sensor**: `(360 - avance_deg) * tiempo_por_grado`.
  5. **Validación de dwell**: Si `tiempo_chispa <= dwell_us` → retorna (no hay tiempo suficiente para el dwell de 3 ms).
  6. **Instante de inicio de carga**: `tiempo_chispa - dwell_us`.
- **Validación de tiempo transcurrido**:
  - Lee `micros()` desde el instante del sensor.
  - Si `tiempo_transcurrido >= tiempo_inicio_carga` → el loop llegó tarde; cancela el timer, apaga gate, estado = 0.
  - Calcula `retardo_hasta_inicio_carga = tiempo_inicio_carga - tiempo_transcurrido`.
- **Sección crítica**: Vuelve a comprobar `estado_igbt == 2` (puede que la ISR haya iniciado carga mientras calculaba).
- **Acciones**:
  - Asegura gate LOW.
  - Pone `estado_igbt = 1` (esperando iniciar carga).
  - Guarda variables de depuración (`ultimo_retardo_carga_us`, etc.).
  - **Arma timer**: `armarTimer(retardo_hasta_inicio_carga)`.
- **Depth**: Esta función es el núcleo de la planificación de disparo: convierte el ángulo deseado en un retardo de tiempo concreto y programa el timer hardware para que, después de ese retardo, la ISR encienda el IGBT y empiece el dwell de 3 ms.

### 3.7 `onTimerIGBT()`
- **Contexto**: ISR del timer TIM2 (modo OPM).
- **Estados**:
  - `estado_igbt == 1` → pone `IGBT_GATE HIGH`, cambia a estado = 2 (cargando), y arma nuevo timer con `dwell_us` (3 ms).
  - `estado_igbt == 2` → pone `IGBT_GATE LOW`, cambia a estado = 0 (reposo), para timer.
- **Depth**: Es la “bomba de tiempo”: después de que `programarIGBT` armées el timer con el retardo hasta el inicio de carga, esta ISR se ejecuta después del dwell y apaga la puerta, completando el ciclo de chispa.

### 3.8 `setup()`
- Inicializa LED, pin IGBT como OUTPUT con valor LOW.
- Configura pin Hall como `INPUT_PULLUP`.
- Inicia USART3 a 115200 baud.
- **Configuración TIM2**:
  - Pausa timer.
  - Establece overflow de 10 000 µs (10 ms) con formato `MICROSEC_FORMAT`.
  - Setea prioridad de interrupción al máximo (0).
  -Adjunta ISR `onTimerIGBT`.
  - Pone modo OPM (`CR1_OPM`).
  - Resume timer, luego `detenerTimer()` para asegurar estado apagado al inicio.
- **Interrupción Hall**: `attachInterrupt(CHANGE)`.
- **Depth**: Configuración única al arranque; el modo OPM garantiza que el timer se detenga automáticamente después de cada alarma, lo que simplifica el control de dwell.

### 3.9 `loop()`
- Llama a `procesarSensorUnico()`.
- Cada 500 ms (basado en `millis()`), imprime por USART3 un línea de telemetría con RPM, adelanto (`ADVx100`), duración del pulso LOW, retardo último y estado actual.
- **Depth**: Bucle principal mínimamente invasivo; no bloquea aunque la impresión por USART3 pueda esperar si el buffer está lleno, pero el código verifica `Monitor.availableForWrite()`.

---

## 4. Flujo Completo de Ejecución (Ciclo de una Chispa)

1. **Sensor Hall detecta flanco de bajada** → guarda `fall_time_sensor`.
2. **Flanco de subida** → mide pulso LOW, valida ancho, actualiza `intervalo_sensor` y activa `NUEVO_DATO_sensor`.
3. **`loop()`** detecta `NUEVO_DATO_sensor`:
   - Calcula RPM a partir del intervalo.
   - Actualiza el ángulo de adelanto (con throttling de 30 RPM).
   - Llama a `programarIGBT(instante_sensor)`.
4. **`programarIGBT`** realiza cálculos para determinar cuándo debe iniciarse la carga y cuánto tiempo falta hasta la chispa:
   - Si la bobina ya está cargando → aborta.
   - Calcula `retardo_hasta_inicio_carga` = tiempo necesario antes de la chispa menos el tiempo ya transcurrido desde el pulso del sensor.
   - Asegura que el gate esté LOW.
   - Pone `estado_igbt = 1` (esperando).
   - Llama a `armarTimer(retardo_hasta_inicio_carga)`.
5. **ISR TIM2** se dispara después del retardo:
   - Enciende `IGBT_GATE` (carga la bobina).
   - Pone `estado_igbt = 2`.
   - Arma un nuevo timer de `dwell_us` (3 ms).
6. **ISR TIM2** se dispara nuevamente después de 3 ms:
   - Apaga `IGBT_GATE`.
   - Pone `estado_igbt = 0` (reposo).
   - El timer se detiene por modo OPM, quedando listo para el siguiente ciclo.

Si en cualquier momento se pierde el sensor (timeout 0.5 s), se reinician todas las variables y el sistema queda en estado inactivo con gate LOW.

---

## 5. Consideraciones de Programación y “Ciertos Puntos”

| Tema | Detalle |
|---|---|
| **Secciones críticas** | Todas las lecturas/escrituras de variables compartidas (`estado_igbt`, `rpm_sensor`, `intervalo_sensor`, etc.) están envueltas en `CriticalSection`. La clase usa `PRIMASK` (más robusto que `disable_IRQ` simple porque también protege dentro de ISRs anidados). |
| **Modo One-Pulse (OPM)** | El timer TIM2 se configura con `CR1_OPM`. Esto hace que el contador se detenga automáticamente después de alcanzar el valor de overflow, por lo que no es necesario desactivar el timer manualmente en todo caso; el código lo hace igualmente para mayor claridad y para reiniciar el contador. |
| **Resolución y overflow** | `setOverflow(..., MICROSEC_FORMAT)` del `HardwareTimer` adapta el prescaler para esperas > 65 535 µs. La resolución depende del periodo cargado; no se asume un contador de 32 bits puro. |
| **Compatibilidad core Arduino** | Se usan macros condicionales para `HardwareSerial` (core 2.x) vs `Uart` (core 3.x). El objeto `Monitor` se declara como `Uart` o `HardwareSerial` según la versión. |
| **Telemetría no bloqueante** | La impresión cada 500 ms usa `snprintf` y comprueba `Monitor.availableForWrite()` antes de escribir; si el buffer TX está lleno, se omite la línea, asegurando que el loop no se congele. |
| **Validación de pulsos** | Se rechaza cualquier pulso LOW < 200 µs y cualquier intervalo entre pulsos < 600 000 µs (mínimo para 10 000 RPM). Esto evita que ruidos o condiciones de arranque generen RPM inválidas. |
| **Timeout y parada** | Si no hay pulsos durante 0.5 s, el firmware asume motor detenido, cancela cualquier timer en curso, apaga el gate y restaura todo a estado inactivo. |
| **No reprogramación mientras se carga** | Si `estado_igbt == 2` cuando `programarIGBT` es llamada, la función retorna inmediatamente, evitando competir con la ISR de dwell. |
| **Adelanto máximo 360°** | Si el ángulo calculado llega a 360°, el disparo se ignora (evita chispa fuera de fase). |
| **Dwell fijo 3 ms** | El tiempo de carga de la bobina no varía con el voltaje de la batería ni con la temperatura; es un valor constante. |

---

## 6. Resumen del Funcionamiento

1. **Cada vuelta** del sensor Hall genera una interrupción que mide el tiempo entre flancos.
2. **RPM** se deriva de ese intervalo; si desaparecen los pulsos, sistema se reinicia.
3. A partir de la RPM, se **interpola** el ángulo de adelanto deseado (grados).
4. **`programarIGBT`** convierte ese ángulo en un instante exacto (µs) dentro de la vuelta donde debe ocurrir la chispa, restando el dwell de 3 ms.
5. **Se programa un timer TIM2** con el retardo hasta ese instante. Cuando el timer vence, la ISR enciende el IGBT (bobina comienza a cargarse) y, inmediatamente después, vuelve a armar un timer de 3 ms.
6. **Después de 3 ms**, la ISR apaga el IGBT, completando el ciclo de chispa. El timer se detiene por modo OPM, quedando listo para la próxima vuelta.
7. **Telemetría** se envía cada medio segundo por USART3 para monitoreo.

Este firmware es un ejemplo elegante de cómo aprovechar un timer hardware en modo One-Pulse, secciones críticas basadas en `PRIMASK`, y una pipeline clara de “sensor → cálculo → programación → disparo” en un sistema embebido con recursos limitados.

--- 

*Fin de la explicación.*