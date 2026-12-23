// Adaptación del programa recibido: STM32F103C8 + STM32duino / PlatformIO.
// Validar tiempos con osciloscopio antes de conectar la etapa de potencia.
#include <Arduino.h>
#include <HardwareTimer.h>
#include <math.h>
#include <stdio.h>

#if !defined(STM32F103xB)
#error "Este proyecto se ha preparado para genericSTM32F103C8"
#endif

constexpr uint32_t IGBT_GATE = PA9;
constexpr uint32_t HALL_SENSOR = PA10;
constexpr uint32_t STATUS_LED = PC13;
// PA13/PA14 reservados para ST-LINK (SWDIO/SWCLK). No configurar LED allí.
// El core 3.x renombró la clase concreta HardwareSerial a Uart.
#if defined(STM32_CORE_VERSION_MAJOR) && STM32_CORE_VERSION_MAJOR >= 3
Uart Monitor(PB11, PB10); // RX, TX: USART3.
#else
HardwareSerial Monitor(PB11, PB10); // Compatibilidad con core 2.x.
#endif

// =====================================================
// VARIABLES GENERALES
// =====================================================
volatile uint32_t dwell_us = 3000;              // DWELL FIJO 3 ms
const uint32_t PULSO_LOW_MIN_US = 200;          // Pulso LOW mínimo válido
const uint32_t TIMEOUT_RPM_US = 500000UL;       // 0,5 s sin pulsos = motor parado

const uint32_t RPM_MAX_VALIDA = 10000;
const uint8_t PULSOS_POR_VUELTA = 1;

const uint32_t INTERVALO_MIN_VALIDO_US =
  60000000UL / (RPM_MAX_VALIDA * PULSOS_POR_VUELTA);

// Ángulo entre el pulso del sensor y el PMS objetivo.
// Si el pulso representa una vuelta antes del PMS, dejar 360.
// Si el sensor está físicamente a 60° antes del PMS, poner 60.
const float ANGULO_CKP_A_PMS_DEG = 360.0f;

// Conserva PRIMASK: funciona también dentro de una ISR o sección anidada.
class CriticalSection {
  uint32_t previo;
public:
  CriticalSection() : previo(__get_PRIMASK()) { __disable_irq(); __DMB(); }
  ~CriticalSection() { __DMB(); __set_PRIMASK(previo); }
  CriticalSection(const CriticalSection&) = delete;
  CriticalSection& operator=(const CriticalSection&) = delete;
};

// =====================================================
// SENSOR ÚNICO HALL
// =====================================================
volatile uint32_t fall_time_sensor = 0;
volatile uint32_t pulso_previo_sensor = 0;
volatile uint32_t intervalo_sensor = 0;
volatile uint32_t tiempo_pulso_sensor = 0;
volatile uint32_t pulso_valido_sensor_us = 0;

volatile bool NUEVO_DATO_sensor = false;

// =====================================================
// RPM
// =====================================================
float rpm_sensor = 0.0f;

// =====================================================
// TABLA AVANCE/RPM
// =====================================================
const float UMBRAL_ACTUALIZACION_AVANCE_RPM = 30.0f;

float rpm_usada_avance = -1.0f;
float avance_deg = 0.0f;

const uint8_t N_AVANCE = 12;

const uint16_t tablaRPM[N_AVANCE] = {
  200, 400, 800, 1000, 1500, 2000,
  2500, 3000, 4000, 6000, 7000, 8000
};

const float tablaAvance[N_AVANCE] = {
  6.0, 6.0, 7.0, 8.0, 13.0, 20.0,
  23.0, 26.0, 28.0, 28.0, 28.0, 28.0
};

// =====================================================
// TIMER IGBT
// =====================================================
HardwareTimer timerIGBT(TIM2); // Uso exclusivo: no compartir con PWM/Servo/Tone.

void detenerTimer() {
  timerIGBT.pause();
  __HAL_TIM_CLEAR_FLAG(timerIGBT.getHandle(), TIM_FLAG_UPDATE);
}

// Llamar con interrupciones protegidas. Periodo en us; el core calcula PSC.
// OPM hace que el contador se detenga por hardware al vencer cada alarma.
void armarTimer(uint32_t retardo_us) {
  detenerTimer();
  timerIGBT.setOverflow(retardo_us ? retardo_us : 1U, MICROSEC_FORMAT);
  timerIGBT.setCount(0);
  timerIGBT.refresh();
  __HAL_TIM_CLEAR_FLAG(timerIGBT.getHandle(), TIM_FLAG_UPDATE);
  timerIGBT.getHandle()->Instance->CR1 |= TIM_CR1_OPM;
  timerIGBT.resume();
}

volatile uint8_t estado_igbt = 0;
// 0: reposo
// 1: esperando iniciar carga
// 2: bobina cargando

volatile uint32_t ultimo_retardo_carga_us = 0;
volatile uint32_t ultimo_tiempo_avance_us = 0;
volatile uint32_t ultimo_tiempo_chispa_us = 0;
volatile uint32_t ultimo_periodo_vuelta_us = 0;

// =====================================================
// INTERRUPCIÓN TIMER IGBT
// =====================================================
void onTimerIGBT() {
  CriticalSection guard;
  detenerTimer();
  if (estado_igbt == 1) {
    // Iniciar carga de bobina
    digitalWrite(IGBT_GATE, HIGH);

    estado_igbt = 2;

    armarTimer(dwell_us);
  }

  else if (estado_igbt == 2) {
    // Cortar corriente -> chispa
    digitalWrite(IGBT_GATE, LOW);

    estado_igbt = 0;
    detenerTimer();
  }
}

// =====================================================
// INTERRUPCIÓN SENSOR ÚNICO
// =====================================================
void onHallSensor() {
  uint32_t now_sensor = micros();
  int estado = digitalRead(HALL_SENSOR);

  // -----------------------------------------------------
  // Flanco de bajada: HIGH -> LOW
  // El sensor empieza a detectar
  // -----------------------------------------------------
  if (estado == LOW) {
    fall_time_sensor = now_sensor;
    return;
  }

  // -----------------------------------------------------
  // Flanco de subida: LOW -> HIGH
  // El sensor deja de detectar
  // -----------------------------------------------------
  if (estado == HIGH) {
    if (fall_time_sensor == 0) {
      return;
    }

    uint32_t tiempo_pulso = now_sensor - fall_time_sensor;

    // Filtro de ancho mínimo del pulso LOW
    if (tiempo_pulso < PULSO_LOW_MIN_US) {
      fall_time_sensor = 0;
      return;
    }

    uint32_t pulso_valido = fall_time_sensor;

    // Primer pulso válido: solo se guarda como referencia
    if (pulso_previo_sensor == 0) {
      {
        CriticalSection guard;
        pulso_previo_sensor = pulso_valido;
        tiempo_pulso_sensor = tiempo_pulso;
      }

      fall_time_sensor = 0;
      return;
    }

    uint32_t intervalo = pulso_valido - pulso_previo_sensor;

    // Rechazo de pulsos que implicarían RPM físicamente imposibles
    if (intervalo < INTERVALO_MIN_VALIDO_US) {
      fall_time_sensor = 0;
      return;
    }

    {
      CriticalSection guard;
      intervalo_sensor = intervalo;
      tiempo_pulso_sensor = tiempo_pulso;
      pulso_valido_sensor_us = pulso_valido;
      pulso_previo_sensor = pulso_valido;
      NUEVO_DATO_sensor = true;
    }

    fall_time_sensor = 0;
  }
}

// =====================================================
// FUNCIÓN DE INTERPOLACIÓN DE AVANCE
// =====================================================
float obtenerAvance(float rpm) {
  if (rpm <= tablaRPM[0]) {
    return tablaAvance[0];
  }

  if (rpm >= tablaRPM[N_AVANCE - 1]) {
    return tablaAvance[N_AVANCE - 1];
  }

  for (uint8_t i = 0; i < N_AVANCE - 1; i++) {
    if (rpm >= tablaRPM[i] && rpm <= tablaRPM[i + 1]) {
      float fraccion =
        (rpm - tablaRPM[i]) / (float)(tablaRPM[i + 1] - tablaRPM[i]);

      return tablaAvance[i] +
             fraccion * (tablaAvance[i + 1] - tablaAvance[i]);
    }
  }

  return tablaAvance[0];
}

// =====================================================
// ACTUALIZAR AVANCE
// =====================================================
void actualizarAvance() {
  if (rpm_sensor <= 0.0f) {
    avance_deg = 0.0f;
    rpm_usada_avance = -1.0f;
    return;
  }

  // Primera actualización
  if (rpm_usada_avance < 0.0f) {
    avance_deg = obtenerAvance(rpm_sensor);
    rpm_usada_avance = rpm_sensor;
    return;
  }

  // Solo se actualiza si la RPM cambia al menos 30 rpm
  if (fabsf(rpm_sensor - rpm_usada_avance) >= UMBRAL_ACTUALIZACION_AVANCE_RPM) {
    avance_deg = obtenerAvance(rpm_sensor);
    rpm_usada_avance = rpm_sensor;
  }
}

// =====================================================
// PROGRAMAR IGBT DESDE EL PULSO DEL SENSOR
// =====================================================
void programarIGBT(uint32_t instante_sensor) {
  // Evita cortar/reprogramar si la bobina ya está cargando
  if (estado_igbt == 2) {
    return;
  }

  if (rpm_sensor <= 0.0f) {
    return;
  }

  if (avance_deg >= ANGULO_CKP_A_PMS_DEG) {
    return;
  }

  // Tiempo estimado de una vuelta completa
  float periodo_vuelta = 60000000.0f / rpm_sensor;

  // Tiempo equivalente a un grado de cigüeñal
  float tiempo_por_grado_us = periodo_vuelta / 360.0f;

  // Tiempo de avance en microsegundos
  float tiempo_avance = avance_deg * tiempo_por_grado_us;

  // Tiempo desde el pulso del sensor hasta la chispa
  float tiempo_chispa_sensor =
    (ANGULO_CKP_A_PMS_DEG - avance_deg) * tiempo_por_grado_us;

  // Debe haber tiempo suficiente para aplicar el dwell
  if (tiempo_chispa_sensor <= dwell_us) {
    return;
  }

  // Instante de inicio de carga respecto al pulso del sensor
  float tiempo_inicio_carga_sensor =
    tiempo_chispa_sensor - dwell_us;

  uint32_t tiempo_chispa =
    (uint32_t)tiempo_chispa_sensor;

  uint32_t tiempo_inicio_carga =
    (uint32_t)tiempo_inicio_carga_sensor;

  CriticalSection guard;
  // La ISR puede haber iniciado la carga durante los cálculos anteriores.
  if (estado_igbt == 2) return;
  uint32_t ahora = micros();
  uint32_t tiempo_transcurrido = ahora - instante_sensor;

  // Si el loop llega tarde, se cancela el disparo
  if (tiempo_transcurrido >= tiempo_inicio_carga) {
    detenerTimer();
    digitalWrite(IGBT_GATE, LOW);
    estado_igbt = 0;
    return;
  }

  uint32_t retardo_hasta_inicio_carga =
    tiempo_inicio_carga - tiempo_transcurrido;

  // Cancelar cualquier disparo anterior
  detenerTimer();

  // Estado seguro
  digitalWrite(IGBT_GATE, LOW);

  estado_igbt = 1;

  // Variables de depuración
  ultimo_retardo_carga_us = retardo_hasta_inicio_carga;
  ultimo_tiempo_avance_us = (uint32_t)tiempo_avance;
  ultimo_tiempo_chispa_us = tiempo_chispa;
  ultimo_periodo_vuelta_us = (uint32_t)periodo_vuelta;

  // Programar inicio de dwell
  armarTimer(retardo_hasta_inicio_carga);
}

// =====================================================
// PROCESAR SENSOR ÚNICO
// =====================================================
void procesarSensorUnico() {
  if (NUEVO_DATO_sensor) {
    uint32_t intervalo_local;
    uint32_t instante_sensor_local;

    {
      CriticalSection guard;
      intervalo_local = intervalo_sensor;
      instante_sensor_local = pulso_valido_sensor_us;
      NUEVO_DATO_sensor = false;
    }

    if (intervalo_local > 0) {
      rpm_sensor =
        60000000.0f / (intervalo_local * PULSOS_POR_VUELTA);
    }

    actualizarAvance();

    programarIGBT(instante_sensor_local);
  }

  // -----------------------------------------------------
  // Timeout: si no hay pulsos, motor parado
  // -----------------------------------------------------
  {
    CriticalSection guard;
    uint32_t now = micros();
    if (pulso_previo_sensor > 0 &&
        (uint32_t)(now - pulso_previo_sensor) > TIMEOUT_RPM_US) {
      rpm_sensor = 0.0f;
      avance_deg = 0.0f;
      rpm_usada_avance = -1.0f;
      detenerTimer();
      digitalWrite(IGBT_GATE, LOW);
      estado_igbt = 0;
      pulso_previo_sensor = 0;
      intervalo_sensor = 0;
      fall_time_sensor = 0;
      NUEVO_DATO_sensor = false;
    }
  }
}

// =====================================================
// SETUP
// =====================================================
void setup() {
  // El LED integrado habitual en PC13 es activo en LOW.
  digitalWrite(STATUS_LED, LOW);
  pinMode(STATUS_LED, OUTPUT);

  // LOW es el estado inactivo supuesto del driver: comprobar en banco.
  digitalWrite(IGBT_GATE, LOW);
  pinMode(IGBT_GATE, OUTPUT);
  digitalWrite(IGBT_GATE, LOW);
  pinMode(HALL_SENSOR, INPUT_PULLUP);

  // USART3 evita ocupar PA9/PA10. Niveles TTL de 3,3 V.
  Monitor.begin(115200);

  {
    CriticalSection guard;
    timerIGBT.pause();
    timerIGBT.setOverflow(10000, MICROSEC_FORMAT);
    timerIGBT.setInterruptPriority(1, 0);
    timerIGBT.attachInterrupt(onTimerIGBT);
    timerIGBT.refresh();
    __HAL_TIM_CLEAR_FLAG(timerIGBT.getHandle(), TIM_FLAG_UPDATE);
    timerIGBT.getHandle()->Instance->CR1 |= TIM_CR1_OPM;
    // Primera activación inicializa el mecanismo de IRQ del core.
    timerIGBT.resume();
    detenerTimer();
  }
  attachInterrupt(digitalPinToInterrupt(HALL_SENSOR), onHallSensor, CHANGE);
}

void loop() {
  procesarSensorUnico();

  // Una línea corta; se omite si no cabe en el buffer TX, sin bloquear loop.
  static uint32_t last_print_ms = 0;
  if ((uint32_t)(millis() - last_print_ms) >= 500U) {
    last_print_ms = millis();
    uint32_t pulso, retardo;
    uint8_t estado;
    {
      CriticalSection guard;
      pulso = tiempo_pulso_sensor;
      retardo = ultimo_retardo_carga_us;
      estado = estado_igbt;
    }
    char linea[64];
    int n = snprintf(linea, sizeof(linea),
                     "RPM=%lu ADVx100=%lu LOW=%lu WAIT=%lu S=%u\r\n",
                     (unsigned long)rpm_sensor,
                     (unsigned long)(avance_deg * 100.0f + 0.5f),
                     (unsigned long)pulso, (unsigned long)retardo,
                     (unsigned int)estado);
    if (n > 0 && n < (int)sizeof(linea) && Monitor.availableForWrite() >= n) {
      Monitor.write((const uint8_t*)linea, (size_t)n);
    }
  }
}
