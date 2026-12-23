#include <Arduino.h>
#include "esp_system.h"

#define IGBT_GATE 33
#define HALL_RPM 25

// =====================================================
// VARIABLES AJUSTABLES
// =====================================================
volatile uint32_t rpm_test = 1000;
volatile uint32_t dwell_us = 4000; // 4 ms

// =====================================================
// SENSOR HALL RPM
// =====================================================
const uint8_t PULSOS_POR_VUELTA = 1;
const uint32_t RPM_MAX_VALIDA = 10000;

const uint32_t INTERVALO_MIN_VALIDO_US =
  60000000UL / (RPM_MAX_VALIDA * PULSOS_POR_VUELTA);

const uint32_t TIMEOUT_RPM_US = 1500000UL; // 1,5 s sin pulsos = motor parado

// El pulso LOW debe durar al menos 1 ms para ser válido
const uint32_t PULSO_LOW_MIN_US = 100;

volatile uint32_t hall_falling_time = 0;
volatile uint32_t hall_last_valid_pulse_time = 0;
volatile uint32_t hall_interval_us = 0;
volatile uint32_t hall_low_duration_us = 0;

volatile bool hall_new_data = false;

volatile uint32_t hall_pulsos_rechazados = 0;
volatile uint32_t hall_pulsos_cortos_rechazados = 0;

float rpm_hall = 0.0f;

portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

// =====================================================
// CONTADOR DE RESETS
// =====================================================
RTC_DATA_ATTR uint32_t contador_resets = 0;

// =====================================================
// VARIABLES INTERNAS IGBT
// =====================================================
uint32_t periodo_us = 60000000UL / 1000;

bool estado_carga = false;
uint32_t t_inicio = 0;

// =====================================================
// INTERRUPCIÓN SENSOR HALL RPM
// =====================================================
void IRAM_ATTR onHallChange() {
  uint32_t now = micros();
  int estado = digitalRead(HALL_RPM);

  // -----------------------------------------------------
  // Flanco de bajada: HIGH -> LOW
  // El sensor empieza a detectar
  // -----------------------------------------------------
  if (estado == LOW) {
    hall_falling_time = now;
    return;
  }

  // -----------------------------------------------------
  // Flanco de subida: LOW -> HIGH
  // El sensor deja de detectar
  // -----------------------------------------------------
  if (estado == HIGH) {
    if (hall_falling_time == 0) {
      return;
    }

    uint32_t duracion_low = now - hall_falling_time;

    // El pulso LOW debe durar al menos 1 ms
    if (duracion_low < PULSO_LOW_MIN_US) {
      hall_pulsos_rechazados++;
      hall_pulsos_cortos_rechazados++;
      hall_falling_time = 0;
      return;
    }

    // Usamos el instante del flanco de bajada como referencia real del pulso
    uint32_t instante_pulso_valido = hall_falling_time;

    // Primer pulso válido: solo guarda referencia
    if (hall_last_valid_pulse_time == 0) {
      hall_last_valid_pulse_time = instante_pulso_valido;
      hall_low_duration_us = duracion_low;
      hall_falling_time = 0;
      return;
    }

    uint32_t dt = instante_pulso_valido - hall_last_valid_pulse_time;

    // Rechaza pulsos que implicarían RPM físicamente imposibles
    if (dt < INTERVALO_MIN_VALIDO_US) {
      hall_pulsos_rechazados++;
      hall_falling_time = 0;
      return;
    }

    portENTER_CRITICAL_ISR(&mux);

    hall_interval_us = dt;
    hall_low_duration_us = duracion_low;
    hall_new_data = true;

    portEXIT_CRITICAL_ISR(&mux);

    hall_last_valid_pulse_time = instante_pulso_valido;
    hall_falling_time = 0;
  }
}

// =====================================================
// ACTUALIZAR PERIODO IGBT
// =====================================================
void actualizarPeriodo() {
  if (rpm_test < 1) {
    rpm_test = 1;
  }

  periodo_us = 60000000UL / rpm_test;

  Serial.println();
  Serial.println("====== NUEVA CONFIGURACION IGBT ======");

  Serial.print("RPM test IGBT: ");
  Serial.println(rpm_test);

  Serial.print("Frecuencia IGBT: ");
  Serial.print(rpm_test / 60.0f);
  Serial.println(" Hz");

  Serial.print("Periodo IGBT: ");
  Serial.print(periodo_us / 1000.0f);
  Serial.println(" ms");

  Serial.print("Dwell: ");
  Serial.print(dwell_us / 1000.0f);
  Serial.println(" ms");

  Serial.println("======================================");
  Serial.println();
}

// =====================================================
// LEER COMANDO SERIE SIN BLOQUEAR
// =====================================================
void leerRPMDesdeSerial() {
  static String entrada = "";

  while (Serial.available()) {
    char c = Serial.read();

    if (c == '\n' || c == '\r') {
      entrada.trim();

      if (entrada.length() > 0) {
        int nueva_rpm = entrada.toInt();

        if (nueva_rpm > 0) {
          rpm_test = nueva_rpm;
          actualizarPeriodo();
        }

        entrada = "";
      }
    } else {
      entrada += c;
    }
  }
}

// =====================================================
// PROCESAR RPM MEDIDA POR HALL
// =====================================================
void procesarRPMHall() {
  if (hall_new_data) {
    uint32_t intervalo;

    portENTER_CRITICAL(&mux);
    intervalo = hall_interval_us;
    hall_new_data = false;
    portEXIT_CRITICAL(&mux);

    if (intervalo > 0) {
      rpm_hall = 60000000.0f / (intervalo * PULSOS_POR_VUELTA);
    }
  }

  uint32_t now = micros();
  uint32_t last_pulse_local;

  portENTER_CRITICAL(&mux);
  last_pulse_local = hall_last_valid_pulse_time;
  portEXIT_CRITICAL(&mux);

  if (last_pulse_local > 0 &&
      (uint32_t)(now - last_pulse_local) > TIMEOUT_RPM_US) {

    rpm_hall = 0.0f;

    portENTER_CRITICAL(&mux);
    hall_last_valid_pulse_time = 0;
    hall_interval_us = 0;
    hall_falling_time = 0;
    portEXIT_CRITICAL(&mux);
  }
}

// =====================================================
// SETUP
// =====================================================
void setup() {
  contador_resets++;

  Serial.begin(115200);
  delay(1000);

  pinMode(IGBT_GATE, OUTPUT);

  // Estado seguro: IGBT OFF
  digitalWrite(IGBT_GATE, LOW);

  pinMode(HALL_RPM, INPUT_PULLUP);

  // Se usa CHANGE para medir duración completa del pulso LOW
  attachInterrupt(digitalPinToInterrupt(HALL_RPM), onHallChange, CHANGE);

  actualizarPeriodo();

  Serial.println("Escribe RPM por monitor serie y pulsa ENTER");
}

// =====================================================
// LOOP
// =====================================================
void loop() {
  leerRPMDesdeSerial();
  procesarRPMHall();

  // =====================================================
  // GENERACION PULSOS IGBT
  // =====================================================
  uint32_t ahora = micros();

  if (!estado_carga) {
    // Esperando siguiente ciclo
    if (ahora - t_inicio >= periodo_us) {
      t_inicio = ahora;

      // Iniciar carga bobina
      digitalWrite(IGBT_GATE, HIGH);

      estado_carga = true;
    }
  } else {
    // Mantener dwell
    if (ahora - t_inicio >= dwell_us) {
      // Cortar corriente -> chispa
      digitalWrite(IGBT_GATE, LOW);

      estado_carga = false;
    }
  }

  // =====================================================
  // MONITOR SERIE
  // =====================================================
  static uint32_t last_print_ms = 0;
  const uint32_t periodo_print_ms = 500;

  if (millis() - last_print_ms >= periodo_print_ms) {
    last_print_ms = millis();

    uint32_t intervalo_print;
    uint32_t duracion_low_print;
    uint32_t rechazados_print;
    uint32_t cortos_print;

    portENTER_CRITICAL(&mux);
    intervalo_print = hall_interval_us;
    duracion_low_print = hall_low_duration_us;
    rechazados_print = hall_pulsos_rechazados;
    cortos_print = hall_pulsos_cortos_rechazados;
    portEXIT_CRITICAL(&mux);

    Serial.print("RPM test IGBT: ");
    Serial.print(rpm_test);

    Serial.print(" | RPM Hall medida: ");
    Serial.print(rpm_hall, 1);

    Serial.print(" | Intervalo Hall: ");
    Serial.print(intervalo_print / 1000.0f, 3);
    Serial.print(" ms");

    Serial.print(" | Pulso LOW: ");
    Serial.print(duracion_low_print / 1000.0f, 3);
    Serial.print(" ms");

    Serial.print(" | Rechazados: ");
    Serial.print(rechazados_print);

    Serial.print(" | Cortos rechazados: ");
    Serial.println(cortos_print);
  }
}