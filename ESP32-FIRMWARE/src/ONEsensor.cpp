#include <Arduino.h>
#include <math.h>
#include "driver/gpio.h"

#define IGBT_GATE 33
#define HALL_SENSOR 26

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

portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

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
hw_timer_t *timerIGBT = NULL;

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
void IRAM_ATTR onTimerIGBT() {
  if (estado_igbt == 1) {
    // Iniciar carga de bobina
    gpio_set_level((gpio_num_t)IGBT_GATE, 1);

    estado_igbt = 2;

    timerWrite(timerIGBT, 0);
    timerAlarmWrite(timerIGBT, dwell_us, false);
    timerAlarmEnable(timerIGBT);
  }

  else if (estado_igbt == 2) {
    // Cortar corriente -> chispa
    gpio_set_level((gpio_num_t)IGBT_GATE, 0);

    estado_igbt = 0;
    timerAlarmDisable(timerIGBT);
  }
}

// =====================================================
// INTERRUPCIÓN SENSOR ÚNICO
// =====================================================
void IRAM_ATTR onHallSensor() {
  uint32_t now_sensor = micros();
  int estado = gpio_get_level((gpio_num_t)HALL_SENSOR);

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
      portENTER_CRITICAL_ISR(&mux);
      pulso_previo_sensor = pulso_valido;
      tiempo_pulso_sensor = tiempo_pulso;
      portEXIT_CRITICAL_ISR(&mux);

      fall_time_sensor = 0;
      return;
    }

    uint32_t intervalo = pulso_valido - pulso_previo_sensor;

    // Rechazo de pulsos que implicarían RPM físicamente imposibles
    if (intervalo < INTERVALO_MIN_VALIDO_US) {
      fall_time_sensor = 0;
      return;
    }

    portENTER_CRITICAL_ISR(&mux);

    intervalo_sensor = intervalo;
    tiempo_pulso_sensor = tiempo_pulso;
    pulso_valido_sensor_us = pulso_valido;
    pulso_previo_sensor = pulso_valido;
    NUEVO_DATO_sensor = true;

    portEXIT_CRITICAL_ISR(&mux);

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

  uint32_t ahora = micros();
  uint32_t tiempo_transcurrido = ahora - instante_sensor;

  // Si el loop llega tarde, se cancela el disparo
  if (tiempo_transcurrido >= tiempo_inicio_carga) {
    return;
  }

  uint32_t retardo_hasta_inicio_carga =
    tiempo_inicio_carga - tiempo_transcurrido;

  // Cancelar cualquier disparo anterior
  timerAlarmDisable(timerIGBT);
  timerWrite(timerIGBT, 0);

  // Estado seguro
  gpio_set_level((gpio_num_t)IGBT_GATE, 0);

  estado_igbt = 1;

  // Variables de depuración
  ultimo_retardo_carga_us = retardo_hasta_inicio_carga;
  ultimo_tiempo_avance_us = (uint32_t)tiempo_avance;
  ultimo_tiempo_chispa_us = tiempo_chispa;
  ultimo_periodo_vuelta_us = (uint32_t)periodo_vuelta;

  // Programar inicio de dwell
  timerAlarmWrite(timerIGBT, retardo_hasta_inicio_carga, false);
  timerAlarmEnable(timerIGBT);
}

// =====================================================
// PROCESAR SENSOR ÚNICO
// =====================================================
void procesarSensorUnico() {
  if (NUEVO_DATO_sensor) {
    uint32_t intervalo_local;
    uint32_t instante_sensor_local;

    portENTER_CRITICAL(&mux);
    intervalo_local = intervalo_sensor;
    instante_sensor_local = pulso_valido_sensor_us;
    NUEVO_DATO_sensor = false;
    portEXIT_CRITICAL(&mux);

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
  uint32_t now = micros();
  uint32_t ultimo_pulso_local;

  portENTER_CRITICAL(&mux);
  ultimo_pulso_local = pulso_previo_sensor;
  portEXIT_CRITICAL(&mux);

  if (ultimo_pulso_local > 0 &&
      (uint32_t)(now - ultimo_pulso_local) > TIMEOUT_RPM_US) {

    rpm_sensor = 0.0f;
    avance_deg = 0.0f;
    rpm_usada_avance = -1.0f;

    timerAlarmDisable(timerIGBT);
    gpio_set_level((gpio_num_t)IGBT_GATE, 0);
    estado_igbt = 0;

    portENTER_CRITICAL(&mux);
    pulso_previo_sensor = 0;
    intervalo_sensor = 0;
    fall_time_sensor = 0;
    NUEVO_DATO_sensor = false;
    portEXIT_CRITICAL(&mux);
  }
}

// =====================================================
// SETUP
// =====================================================
void setup() {
  Serial.begin(115200);

  pinMode(IGBT_GATE, OUTPUT);
  gpio_set_level((gpio_num_t)IGBT_GATE, 0);

  pinMode(HALL_SENSOR, INPUT_PULLUP);

  // Se usa CHANGE para medir duración completa del pulso LOW
  attachInterrupt(digitalPinToInterrupt(HALL_SENSOR), onHallSensor, CHANGE);

  // Timer ESP32: prescaler 80 -> 1 tick = 1 us
  timerIGBT = timerBegin(0, 80, true);
  timerAttachInterrupt(timerIGBT, &onTimerIGBT, true);
  timerAlarmDisable(timerIGBT);
}

// =====================================================
// LOOP
// =====================================================
void loop() {
  procesarSensorUnico();

  // MONITOR SERIE
  static uint32_t last_print_ms = 0;
  const uint32_t periodo_print_ms = 500;

  if (millis() - last_print_ms >= periodo_print_ms) {
    last_print_ms = millis();

    uint32_t intervalo_print;
    uint32_t pulso_low_print;
    uint32_t retardo_print;
    uint32_t chispa_print;
    uint32_t periodo_print;

    portENTER_CRITICAL(&mux);
    intervalo_print = intervalo_sensor;
    pulso_low_print = tiempo_pulso_sensor;
    retardo_print = ultimo_retardo_carga_us;
    chispa_print = ultimo_tiempo_chispa_us;
    periodo_print = ultimo_periodo_vuelta_us;
    portEXIT_CRITICAL(&mux);

    Serial.print("RPM: ");
    Serial.print(rpm_sensor, 1);

    Serial.print(" | Avance: ");
    Serial.print(avance_deg, 2);
    Serial.print(" deg");

    Serial.print(" | Intervalo: ");
    Serial.print(intervalo_print / 1000.0f, 3);
    Serial.print(" ms");

    Serial.print(" | Pulso LOW: ");
    Serial.print(pulso_low_print);
    Serial.print(" us");

    Serial.print(" | Periodo vuelta: ");
    Serial.print(periodo_print / 1000.0f, 3);
    Serial.print(" ms");

    Serial.print(" | Chispa desde sensor: ");
    Serial.print(chispa_print / 1000.0f, 3);
    Serial.print(" ms");

    Serial.print(" | Inicio carga en: ");
    Serial.print(retardo_print / 1000.0f, 3);
    Serial.println(" ms");
  }
}