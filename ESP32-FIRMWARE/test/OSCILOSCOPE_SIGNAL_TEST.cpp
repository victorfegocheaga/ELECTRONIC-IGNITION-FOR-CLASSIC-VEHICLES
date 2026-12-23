#include <Arduino.h>
#include <math.h>

// =====================================================
// PINES
// =====================================================
#define S_CKP 26
#define S_CKP_2 25
#define S_CKP_3 27
#define IGBT_GATE 33

// =====================================================
// LÓGICA NORMAL DEL IGBT
// HIGH -> IGBT ON  -> carga bobina
// LOW  -> IGBT OFF -> corta corriente / chispa
// =====================================================
const uint8_t IGBT_ON  = HIGH;
const uint8_t IGBT_OFF = LOW;

// =====================================================
// RPM
// =====================================================
const uint8_t PULSOS_POR_VUELTA = 1;

// Cualquier pulso que implique más RPM que este valor será rechazado
const uint32_t RPM_MAX_VALIDA = 10000;

const uint32_t INTERVALO_MIN_VALIDO_US =
  60000000UL / (RPM_MAX_VALIDA * PULSOS_POR_VUELTA);

// Si no llegan pulsos durante este tiempo, consideramos motor parado
const uint32_t TIMEOUT_RPM_US = 1500000UL; // 1,5 s

// Filtro exponencial de RPM
const float ALPHA_RPM = 0.2f;

// La RPM solo se actualiza si cambia más de 20 rpm
const float UMBRAL_CAMBIO_RPM = 20.0f;

// Rechazo relativo: si un pulso llega antes del 60% del intervalo anterior, se ignora
const uint8_t MIN_INTERVALO_RELATIVO_PCT = 60;

// =====================================================
// VARIABLES COMPARTIDAS
// =====================================================
volatile uint32_t last_pulse_time = 0;
volatile uint32_t pulse_interval_us = 0;
volatile bool new_rpm_data = false;

volatile uint32_t pulsos_rechazados = 0;
volatile uint32_t pulsos_anticipados = 0;
volatile uint32_t pulsos_durante_carga = 0;

portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

static float rpm = 0.0f;
static float rpm_instantanea = 0.0f;
static float avance_deg = 0.0f;

// =====================================================
// DWELL FIJO
// =====================================================
volatile uint32_t tiempo_dwell_us = 3000;

// =====================================================
// CONTROL IGBT
// =====================================================
volatile uint32_t tiempo_avance_us = 0;
volatile uint32_t tiempo_ONsignal_us = 0;

hw_timer_t *timerIGBT = NULL;

volatile uint8_t estado_igbt = 0;
// 0 = reposo
// 1 = esperando iniciar carga
// 2 = bobina cargando

// =====================================================
// TABLA AVANCE/RPM
// =====================================================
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
// FUNCIÓN DE INTERPOLACIÓN DE AVANCE
// =====================================================
float obtenerAvance(float rpm_actual) {
  if (rpm_actual <= tablaRPM[0]) {
    return tablaAvance[0];
  }

  if (rpm_actual >= tablaRPM[N_AVANCE - 1]) {
    return tablaAvance[N_AVANCE - 1];
  }

  for (uint8_t i = 0; i < N_AVANCE - 1; i++) {
    if (rpm_actual >= tablaRPM[i] && rpm_actual <= tablaRPM[i + 1]) {
      float fraccion =
        (rpm_actual - tablaRPM[i]) / (float)(tablaRPM[i + 1] - tablaRPM[i]);

      return tablaAvance[i] +
             fraccion * (tablaAvance[i + 1] - tablaAvance[i]);
    }
  }

  return tablaAvance[0];
}

// =====================================================
// INTERRUPCIÓN SENSOR CIGÜEÑAL
// =====================================================
void IRAM_ATTR onPulse() {
  uint32_t current_time = micros();

  // Primer pulso: solo se guarda la referencia
  if (last_pulse_time == 0) {
    last_pulse_time = current_time;
    return;
  }

  uint32_t dt = current_time - last_pulse_time;

  // -----------------------------------------------------
  // 1) Rechazo absoluto: pulso físicamente imposible
  // -----------------------------------------------------
  if (dt < INTERVALO_MIN_VALIDO_US) {
    pulsos_rechazados++;
    return;
  }

  // -----------------------------------------------------
  // 2) Rechazo relativo: pulso demasiado adelantado
  // -----------------------------------------------------
  if (pulse_interval_us > 0) {
    uint32_t intervalo_min_relativo =
      (pulse_interval_us * MIN_INTERVALO_RELATIVO_PCT) / 100UL;

    if (dt < intervalo_min_relativo) {
      pulsos_rechazados++;
      pulsos_anticipados++;
      return;
    }
  }

  // -----------------------------------------------------
  // 3) Protección: si llega un pulso durante la carga,
  // se ignora para no cortar y reanudar la bobina.
  // -----------------------------------------------------
  if (estado_igbt == 2) {
    pulsos_rechazados++;
    pulsos_durante_carga++;
    return;
  }

  portENTER_CRITICAL_ISR(&mux);

  pulse_interval_us = dt;

  uint32_t suma_dwell_avance_us = tiempo_dwell_us + tiempo_avance_us;

  if (dt > suma_dwell_avance_us) {
    tiempo_ONsignal_us = dt - suma_dwell_avance_us;

    // Estado seguro antes de programar nuevo ciclo
    digitalWrite(IGBT_GATE, IGBT_OFF);

    timerAlarmDisable(timerIGBT);
    timerWrite(timerIGBT, 0);

    estado_igbt = 1;

    // Espera hasta el momento en el que debe empezar la carga
    timerAlarmWrite(timerIGBT, tiempo_ONsignal_us, false);
    timerAlarmEnable(timerIGBT);
  } else {
    // No hay tiempo suficiente para dwell + avance
    tiempo_ONsignal_us = 0;
    estado_igbt = 0;

    digitalWrite(IGBT_GATE, IGBT_OFF);
    timerAlarmDisable(timerIGBT);
  }

  new_rpm_data = true;

  portEXIT_CRITICAL_ISR(&mux);

  // Solo se actualiza si el pulso ha sido aceptado como válido
  last_pulse_time = current_time;
}

// =====================================================
// TIMER IGBT
// =====================================================
void IRAM_ATTR onTimerIGBT() {
  if (estado_igbt == 1) {
    // Iniciar carga de bobina
    digitalWrite(IGBT_GATE, IGBT_ON);

    estado_igbt = 2;

    timerWrite(timerIGBT, 0);
    timerAlarmWrite(timerIGBT, tiempo_dwell_us, false);
    timerAlarmEnable(timerIGBT);
  }

  else if (estado_igbt == 2) {
    // Cortar corriente: chispa
    digitalWrite(IGBT_GATE, IGBT_OFF);

    estado_igbt = 0;
    timerAlarmDisable(timerIGBT);
  }
}

// =====================================================
// SETUP
// =====================================================
void setup() {
  Serial.begin(115200);

  // El sensor está normalmente HIGH y al detectar pasa a LOW
  pinMode(S_CKP, INPUT_PULLUP);

  pinMode(IGBT_GATE, OUTPUT);

  // Estado seguro: IGBT apagado
  digitalWrite(IGBT_GATE, IGBT_OFF);

  // Timer hardware: 1 tick = 1 us
  timerIGBT = timerBegin(0, 80, true);
  timerAttachInterrupt(timerIGBT, &onTimerIGBT, true);
  timerAlarmDisable(timerIGBT);

  attachInterrupt(digitalPinToInterrupt(S_CKP), onPulse, FALLING);
}

// =====================================================
// LOOP
// =====================================================
void loop() {
  static uint32_t last_print_ms = 0;
  const uint32_t periodo_print_ms = 100;

  // -----------------------------------------------------
  // Procesar nuevo dato de RPM
  // -----------------------------------------------------
  if (new_rpm_data) {
    uint32_t intervalo;

    portENTER_CRITICAL(&mux);
    intervalo = pulse_interval_us;
    new_rpm_data = false;
    portEXIT_CRITICAL(&mux);

    if (intervalo > 0) {
      rpm_instantanea =
        60000000.0f / (intervalo * PULSOS_POR_VUELTA);

      bool rpm_actualizada = false;

      // Primera lectura válida
      if (rpm == 0.0f) {
        rpm = rpm_instantanea;
        rpm_actualizada = true;
      }

      // Solo actualizar si la diferencia supera 20 rpm
      else if (fabsf(rpm_instantanea - rpm) >= UMBRAL_CAMBIO_RPM) {
        rpm = rpm + ALPHA_RPM * (rpm_instantanea - rpm);
        rpm_actualizada = true;
      }

      // Solo recalcular avance si la RPM aceptada se ha actualizado
      if (rpm_actualizada && rpm > 0.0f) {
        avance_deg = obtenerAvance(rpm);

        float intervalo_filtrado_us =
          60000000.0f / (rpm * PULSOS_POR_VUELTA);

        float tiempo_por_grado_us = intervalo_filtrado_us / 360.0f;

        uint32_t tiempo_avance_calculado_us =
          (uint32_t)(avance_deg * tiempo_por_grado_us);

        portENTER_CRITICAL(&mux);
        tiempo_avance_us = tiempo_avance_calculado_us;
        portEXIT_CRITICAL(&mux);
      }
    }
  }

  // -----------------------------------------------------
  // Timeout si el motor se para
  // -----------------------------------------------------
  uint32_t ahora_us = micros();

  uint32_t last_pulse_local;

  portENTER_CRITICAL(&mux);
  last_pulse_local = last_pulse_time;
  portEXIT_CRITICAL(&mux);

  if (last_pulse_local > 0 &&
      (uint32_t)(ahora_us - last_pulse_local) > TIMEOUT_RPM_US) {

    rpm = 0.0f;
    rpm_instantanea = 0.0f;
    avance_deg = 0.0f;

    portENTER_CRITICAL(&mux);
    tiempo_avance_us = 0;
    tiempo_ONsignal_us = 0;
    estado_igbt = 0;
    last_pulse_time = 0;
    portEXIT_CRITICAL(&mux);

    digitalWrite(IGBT_GATE, IGBT_OFF);
    timerAlarmDisable(timerIGBT);
  }

  // -----------------------------------------------------
  // SERIAL STUDIO JSON
  // -----------------------------------------------------
  if (millis() - last_print_ms >= periodo_print_ms) {
    last_print_ms = millis();

    uint32_t intervalo_print_us;
    uint32_t dwell_print_us;
    uint32_t avance_print_us;
    uint32_t retardo_print_us;
    uint32_t rechazados_print;
    uint32_t anticipados_print;
    uint32_t durante_carga_print;
    uint8_t estado_print;

    portENTER_CRITICAL(&mux);
    intervalo_print_us = pulse_interval_us;
    dwell_print_us = tiempo_dwell_us;
    avance_print_us = tiempo_avance_us;
    retardo_print_us = tiempo_ONsignal_us;
    rechazados_print = pulsos_rechazados;
    anticipados_print = pulsos_anticipados;
    durante_carga_print = pulsos_durante_carga;
    estado_print = estado_igbt;
    portEXIT_CRITICAL(&mux);

    Serial.print("{\"rpm\":");
    Serial.print(rpm, 1);

    Serial.print(",\"dwell_ms\":");
    Serial.print(dwell_print_us / 1000.0f, 3);

    Serial.print(",\"avance_deg\":");
    Serial.print(avance_deg, 4);

    Serial.println("}");
  }
}