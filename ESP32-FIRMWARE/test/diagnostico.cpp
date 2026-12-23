#include <Arduino.h>
#include "esp_system.h"

#define IGBT_GATE 33

// =====================================================
// VARIABLES AJUSTABLES
// =====================================================
volatile uint32_t rpm_test = 1000;
volatile uint32_t dwell_us = 4000; // 3 ms

// =====================================================
// CONTADOR DE RESETS (persistente en RAM RTC)
// =====================================================
RTC_DATA_ATTR uint32_t contador_resets = 0;

// =====================================================
// VARIABLES INTERNAS
// =====================================================
uint32_t periodo_us = 60000000UL / 1000;

bool estado_carga = false;
uint32_t t_inicio = 0;

// =====================================================
// MOSTRAR CAUSA RESET
// =====================================================
void mostrarResetReason() {

  esp_reset_reason_t reason = esp_reset_reason();

  Serial.println();
  Serial.println("=========== RESET REASON ===========");

  Serial.print("Contador resets: ");
  Serial.println(contador_resets);

  Serial.print("Codigo reset: ");
  Serial.println((int)reason);

  switch (reason) {

    case ESP_RST_POWERON:
      Serial.println("POWERON_RESET");
      break;

    case ESP_RST_EXT:
      Serial.println("EXT_RESET");
      break;

    case ESP_RST_SW:
      Serial.println("SW_RESET");
      break;

    case ESP_RST_PANIC:
      Serial.println("PANIC_RESET");
      break;

    case ESP_RST_INT_WDT:
      Serial.println("INT_WDT_RESET");
      break;

    case ESP_RST_TASK_WDT:
      Serial.println("TASK_WDT_RESET");
      break;

    case ESP_RST_WDT:
      Serial.println("WDT_RESET");
      break;

    case ESP_RST_BROWNOUT:
      Serial.println("BROWNOUT_RESET");
      break;

    case ESP_RST_SDIO:
      Serial.println("SDIO_RESET");
      break;

    default:
      Serial.println("RESET_DESCONOCIDO");
      break;
  }

  Serial.println("====================================");
  Serial.println();
}

// =====================================================
// ACTUALIZAR PERIODO
// =====================================================
void actualizarPeriodo() {

  if (rpm_test < 1) {
    rpm_test = 1;
  }

  periodo_us = 60000000UL / rpm_test;

  Serial.println();
  Serial.println("====== NUEVA CONFIGURACION ======");

  Serial.print("RPM: ");
  Serial.println(rpm_test);

  Serial.print("Frecuencia: ");
  Serial.print(rpm_test / 60.0f);
  Serial.println(" Hz");

  Serial.print("Periodo: ");
  Serial.print(periodo_us / 1000.0f);
  Serial.println(" ms");

  Serial.print("Dwell: ");
  Serial.print(dwell_us / 1000.0f);
  Serial.println(" ms");

  Serial.println("=================================");
  Serial.println();
}

// =====================================================
// SETUP
// =====================================================
void setup() {

  // Incrementar contador resets
  contador_resets++;

  Serial.begin(115200);

  delay(1000);

  mostrarResetReason();

  pinMode(IGBT_GATE, OUTPUT);

  // Estado seguro: IGBT OFF
  digitalWrite(IGBT_GATE, LOW);

  actualizarPeriodo();

  Serial.println("Escribe RPM por monitor serie y pulsa ENTER");
}

// =====================================================
// LOOP
// =====================================================
void loop() {

  // =====================================================
  // CAMBIO RPM DESDE MONITOR SERIE
  // =====================================================
  if (Serial.available()) {

    String entrada = Serial.readStringUntil('\n');

    entrada.trim();

    int nueva_rpm = entrada.toInt();

    if (nueva_rpm > 0) {

      rpm_test = nueva_rpm;

      actualizarPeriodo();
    }
  }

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
}