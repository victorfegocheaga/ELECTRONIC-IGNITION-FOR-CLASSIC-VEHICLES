/* #include <Arduino.h>
#include <math.h>

// =====================================================
// PINES
#define S_CKP 26
#define S_CKP_2 25
#define S_CKP_3 27
#define IGBT_GATE 33

// =====================================================
//RPM
const uint8_t PULSOS_POR_VUELTA = 1;
const uint32_t RPM_MAX_VALIDA = 10000;
const uint32_t INTERVALO_MIN_VALIDO_US =
  60000000UL / (RPM_MAX_VALIDA * PULSOS_POR_VUELTA);

// =====================================================
// VARIABLES GLOBALES
volatile uint32_t last_pulse_time = 0;
volatile uint32_t pulse_interval_us = 0;
volatile bool new_rpm_data = false;
static float rpm = 0.0f;
static float avance_deg = 0.0f;
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

// =====================================================
// DWELL
volatile uint32_t dwell_us = 3000;

// =====================================================
// CONTROL IGBT
volatile uint32_t tiempo_avance_us = 0;
volatile uint32_t tiempo_ONsignal_us = 0;

// =====================================================
// CURVAS DE AVANCE
const uint8_t N_TABLAS = 12;
const uint16_t tablaRPM[N_TABLAS] = {
  200, 400, 800, 1000, 1500, 2000,
  2500, 3000, 4000, 6000, 7000, 8000
};
const float tablaAvance[N_TABLAS] = {
  6.0, 6.0, 7.0, 8.0, 13.0, 20.0,
  23.0, 26.0, 28.0, 28.0, 28.0, 28.0
};

// =====================================================
// FUNCION DE INTERPOLACION DE AVANCE
float obtenerAvance(float rpm_actual) {
  if (rpm_actual <= tablaRPM[0]) {
    return tablaAvance[0];
  }

  if (rpm_actual >= tablaRPM[N_TABLAS - 1]) {
    return tablaAvance[N_TABLAS - 1];
  }

  for (uint8_t i = 0; i < N_TABLAS - 1; i++) {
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
// INTERRUPCIÓN CKP
void IRAM_ATTR onCKP() {
    uint32_t current_time = micros();
    
    // Primer pulso: solo se guarda la referencia
    if (last_pulse_time == 0) {
        last_pulse_time = current_time;
        return;
    }
    
    uint32_t dt = current_time - last_pulse_time;
    
    // Rechazo absoluto: pulso físicamente imposible
    if (dt < INTERVALO_MIN_VALIDO_US) {
        return;
    }
    
    portENTER_CRITICAL_ISR(&mux);
    pulse_interval_us = dt;
    new_rpm_data = true;
    last_pulse_time = current_time;
    portEXIT_CRITICAL_ISR(&mux);
}

// =====================================================
// SETUP
void setup() {
    Serial.begin(115200);
    pinMode(S_CKP, INPUT);
    pinMode(S_CKP_2, INPUT);
    pinMode(S_CKP_3, INPUT);
    pinMode(IGBT_GATE, OUTPUT);

    digitalWrite(IGBT_GATE, LOW);
    attachInterrupt(digitalPinToInterrupt(S_CKP), onCKP, FALLING);
}

// =====================================================
// LOOP
void loop() {
    if (new_rpm_data) {
        portENTER_CRITICAL(&mux);
        float rpm_instantanea = 60000000.0f / (pulse_interval_us * PULSOS_POR_VUELTA);
        rpm = 0.8f * rpm + 0.2f * rpm_instantanea; // Filtro exponencial
        avance_deg = obtenerAvance(rpm);
        new_rpm_data = false;
        portEXIT_CRITICAL(&mux);
    }

    // Aquí se podrían usar las variables rpm y avance_deg para controlar el IGBT
} */