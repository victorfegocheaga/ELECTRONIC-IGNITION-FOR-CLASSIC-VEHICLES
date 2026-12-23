/* #include <Arduino.h>
#include <math.h>
#include "driver/gpio.h"

#define IGBT_GATE 33
#define HALL_RPM 25
#define HALL_CKP 26

//variables generales
volatile uint32_t dwell_us = 3000; // DWELL FIJO 3 ms
const uint32_t PULSO_LOW_MIN_US = 200; // El pulso LOW debe durar al menos 200 us para ser válido
const float ANGULO_CKP_A_PMS_DEG = 360.0f; //Ángulo entre el pulso CKP y el PMS objetivo.
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

//interrupción CKP
volatile uint32_t fall_time_ckp = 0;
volatile uint32_t pulso_previo_ckp = 0;
volatile uint32_t intervalo_sensor_ckp = 0;
volatile uint32_t tiempo_pulso_sensor_ckp = 0;
volatile uint32_t pulso_ckp_valido_us = 0;
volatile bool NUEVO_DATO_sensor_ckp = false;

//RPM
const uint32_t RPM_MAX_VALIDA = 10000;
const uint32_t INTERVALO_MIN_VALIDO_US =
  60000000UL / RPM_MAX_VALIDA;

//interrupción RPM
volatile uint32_t fall_time_rpm = 0;
volatile uint32_t pulso_previo_rpm = 0;
volatile uint32_t intervalo_sensor_rpm = 0;
volatile uint32_t tiempo_pulso_sensor_rpm = 0;
volatile bool NUEVO_DATO_sensor_rpm = false;
const uint32_t TIMEOUT_RPM_US = 500000UL; // 0,5 s sin pulsos = motor parado
float rpm_sensor = 0.0f;

// TABLA AVANCE/RPM
const float UMBRAL_ACTUALIZACION_AVANCE_RPM = 30.0f;
float rpm_usada_avance = -1.0f; // Última RPM usada para calcular avance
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

//TIMER IGBT
hw_timer_t *timerIGBT = NULL;
volatile uint8_t estado_igbt = 0; //0:reposo 1:esperando cargar 2:cargando
volatile uint32_t ultimo_retardo_carga_us = 0;
volatile uint32_t ultimo_tiempo_avance_us = 0;
volatile uint32_t ultimo_tiempo_chispa_us = 0;
volatile uint32_t ultimo_periodo_vuelta_us = 0;

void IRAM_ATTR onTimerIGBT() {
    if (estado_igbt == 1) {  // Iniciar carga de bobina
        gpio_set_level((gpio_num_t)IGBT_GATE, 1);
        estado_igbt = 2;
        timerWrite(timerIGBT, 0);
        timerAlarmWrite(timerIGBT, dwell_us, false); //valor a contar antes de generar interrupción
        timerAlarmEnable(timerIGBT); //habilitar timer
    } else if (estado_igbt == 2) {
        gpio_set_level((gpio_num_t)IGBT_GATE, 0);// Cortar corriente: chispa
        estado_igbt = 0;
        timerAlarmDisable(timerIGBT);
    }
}

void IRAM_ATTR onHallCKP() {
    uint32_t now_ckp = micros();
    int estado = gpio_get_level((gpio_num_t)HALL_CKP);

    if (estado == LOW) { // El sensor empieza a detectar
        fall_time_ckp = now_ckp;
        return;
    }

    if (estado == HIGH) { // El sensor deja de detectar
        if (fall_time_ckp == 0) {
            return;
        }

        uint32_t tiempo_pulso_ckp = now_ckp - fall_time_ckp;
        if (tiempo_pulso_ckp < PULSO_LOW_MIN_US) {// El pulso LOW debe durar al menos 200 uS
            fall_time_ckp = 0;
            return;
        }
        uint32_t pulso_valido_ckp = fall_time_ckp;

        if (pulso_previo_ckp > 0) {
        uint32_t intervalo_ckp = pulso_valido_ckp - pulso_previo_ckp;

            if (intervalo_ckp < INTERVALO_MIN_VALIDO_US) {
                fall_time_ckp = 0;
                return;
            }

        intervalo_sensor_ckp = intervalo_ckp;
        }

        portENTER_CRITICAL_ISR(&mux);
        tiempo_pulso_sensor_ckp = tiempo_pulso_ckp;
        pulso_ckp_valido_us = pulso_valido_ckp;
        NUEVO_DATO_sensor_ckp = true;
        if (pulso_previo_ckp > 0) {
            intervalo_sensor_ckp = pulso_valido_ckp - pulso_previo_ckp;
        }
        pulso_previo_ckp = pulso_valido_ckp;
        portEXIT_CRITICAL_ISR(&mux);
        fall_time_ckp = 0;
    }
}

void IRAM_ATTR onHallRPM() {
    uint32_t now_rpm = micros();
    int estado = gpio_get_level((gpio_num_t)HALL_RPM);
  
  // El sensor empieza a detectar
    if (estado == LOW) {
        fall_time_rpm = now_rpm;
        return;
    }

    // El sensor deja de detectar
    if (estado == HIGH) {
        if (fall_time_rpm == 0) { // no hay flanco de bajada previo
            return;
        }
        uint32_t tiempo_pulso_rpm = now_rpm - fall_time_rpm;
        if (tiempo_pulso_rpm < PULSO_LOW_MIN_US) {// El pulso LOW debe durar al menos 200 uS
            fall_time_rpm = 0;
            return;
        }
        uint32_t pulso_valido_rpm = fall_time_rpm; //instante del flanco como referencia del pulso
        if (pulso_previo_rpm == 0) { // Primer pulso válido
            pulso_previo_rpm = pulso_valido_rpm;
            tiempo_pulso_sensor_rpm = tiempo_pulso_rpm;
            fall_time_rpm = 0;
            return;
        }
        uint32_t intervalo = pulso_valido_rpm - pulso_previo_rpm;
        uint32_t intervalo = pulso_valido_rpm - pulso_previo_rpm;

        if (intervalo < INTERVALO_MIN_VALIDO_US) {
            fall_time_rpm = 0;
            return;
        }

        portENTER_CRITICAL_ISR(&mux);
        intervalo_sensor_rpm = intervalo;
        tiempo_pulso_sensor_rpm = tiempo_pulso_rpm;
        NUEVO_DATO_sensor_rpm = true;
        portEXIT_CRITICAL_ISR(&mux);
        pulso_previo_rpm = pulso_valido_rpm;
        fall_time_rpm = 0;
  }
}

// PROCESAR RPM MEDIDA POR HALL
void procesarRPMHall() {
    if (NUEVO_DATO_sensor_rpm) {
        uint32_t intervalo;
        portENTER_CRITICAL(&mux);
        intervalo = intervalo_sensor_rpm;
        NUEVO_DATO_sensor_rpm = false;
        portEXIT_CRITICAL(&mux);
        if (intervalo > 0) {
            rpm_sensor = 60000000.0f / intervalo;
        }
    }

    uint32_t now = micros(); //poner RPM a 0 si no hay pulsos
    uint32_t last_pulse_local;
    portENTER_CRITICAL(&mux);
    last_pulse_local = pulso_previo_rpm;
    portEXIT_CRITICAL(&mux);
    if (last_pulse_local > 0 && (uint32_t)(now - last_pulse_local) > TIMEOUT_RPM_US) {
        rpm_sensor = 0.0f;
        avance_deg = 0.0f;
        rpm_usada_avance = -1.0f;
        timerAlarmDisable(timerIGBT);
        gpio_set_level((gpio_num_t)IGBT_GATE, 0);
        estado_igbt = 0;

        portENTER_CRITICAL(&mux);
        pulso_previo_rpm = 0;
        intervalo_sensor_rpm = 0;
        fall_time_rpm = 0;
        portEXIT_CRITICAL(&mux);
    }
}

// FUNCIÓN DE INTERPOLACIÓN DE AVANCE
float obtenerAvance(float rpm) {
    if (rpm <= tablaRPM[0]) {
        return tablaAvance[0];
    }

    if (rpm >= tablaRPM[N_AVANCE - 1]) {
        return tablaAvance[N_AVANCE - 1];
    }

    for (uint8_t i = 0; i < N_AVANCE - 1; i++) {
        if (rpm >= tablaRPM[i] && rpm <= tablaRPM[i + 1]) {
            float fraccion = (rpm - tablaRPM[i]) / (float)(tablaRPM[i + 1] - tablaRPM[i]);
            return tablaAvance[i] + fraccion * (tablaAvance[i + 1] - tablaAvance[i]);
        }
    }
    return tablaAvance[0];
}

void actualizarAvance() { //actualizar avance si la diferencia RPM supera el umbral
    if (rpm_sensor <= 0.0f) {
        avance_deg = 0.0f;
        rpm_usada_avance = -1.0f;
        return;
    }

    if (rpm_usada_avance < 0.0f) {
        avance_deg = obtenerAvance(rpm_sensor);
        rpm_usada_avance = rpm_sensor;
        return;
    }

    if (fabsf(rpm_sensor - rpm_usada_avance) >= UMBRAL_ACTUALIZACION_AVANCE_RPM) {
        avance_deg = obtenerAvance(rpm_sensor);
        rpm_usada_avance = rpm_sensor;
    }
}

void programarIGBT(uint32_t instante_ckp){
    if (estado_igbt == 2) {
    return;
    }
    
    if (rpm_sensor <= 0.0f) {
        return;
    }

    if (avance_deg >= ANGULO_CKP_A_PMS_DEG) {
        return;
    }

    float periodo_vuelta = 60000000.0f / rpm_sensor; //estimación tiempo de vuelta
    float tiempo_por_grado_us = periodo_vuelta / 360.0f;
    float tiempo_avance = avance_deg * tiempo_por_grado_us;
    float tiempo_chispa_ckp = (ANGULO_CKP_A_PMS_DEG - avance_deg) * tiempo_por_grado_us; //tiempo hasta desactivar IGBT desde pulso CKP
    
    if (tiempo_chispa_ckp <= dwell_us) {
        return;
    }
    
    float tiempo_inicio_carga_ckp = tiempo_chispa_ckp - dwell_us; // Momento de inicio de carga de bobina respecto al pulso CKP
    
    uint32_t tiempo_chispa = (uint32_t)tiempo_chispa_ckp; //convertir a enteros para programar timer
    uint32_t tiempo_inicio_carga = (uint32_t)tiempo_inicio_carga_ckp;
    uint32_t ahora = micros();
    uint32_t tiempo_transcurrido = ahora - instante_ckp;

    // Si el loop llega tarde y ya ha pasado el momento de iniciar carga, se cancela
    if (tiempo_transcurrido >= tiempo_inicio_carga) {
        return;
    }
    uint32_t retardo_hasta_inicio_carga = tiempo_inicio_carga - tiempo_transcurrido;

    timerAlarmDisable(timerIGBT); // Cancelar cualquier disparo anterior
    timerWrite(timerIGBT, 0);
    gpio_set_level((gpio_num_t)IGBT_GATE, 0);
    estado_igbt = 1;

    //depuración: guardar valores para monitor serie
    ultimo_retardo_carga_us = retardo_hasta_inicio_carga;
    ultimo_tiempo_avance_us = (uint32_t)tiempo_avance;
    ultimo_tiempo_chispa_us = tiempo_chispa;
    ultimo_periodo_vuelta_us = (uint32_t)periodo_vuelta;

    timerAlarmWrite(timerIGBT, retardo_hasta_inicio_carga, false); // Programar inicio de dwell
    timerAlarmEnable(timerIGBT);
}

void procesarPulsoCKP() {
    if (NUEVO_DATO_sensor_ckp) {
        uint32_t instante_ckp_local;

        portENTER_CRITICAL(&mux);
        instante_ckp_local = pulso_ckp_valido_us;
        NUEVO_DATO_sensor_ckp = false;
        portEXIT_CRITICAL(&mux);

        programarIGBT(instante_ckp_local);
  }
}

// SETUP
void setup() {
  Serial.begin(115200);
  pinMode(IGBT_GATE, OUTPUT);
  gpio_set_level((gpio_num_t)IGBT_GATE, 0);
  pinMode(HALL_RPM, INPUT_PULLUP);
  pinMode(HALL_CKP, INPUT_PULLUP);

  // Se usa CHANGE para medir duración completa del pulso LOW
  attachInterrupt(digitalPinToInterrupt(HALL_RPM), onHallRPM, CHANGE);
  attachInterrupt(digitalPinToInterrupt(HALL_CKP), onHallCKP, CHANGE);

  timerIGBT = timerBegin(0, 80, true);
  timerAttachInterrupt(timerIGBT, &onTimerIGBT, true);
  timerAlarmDisable(timerIGBT);

}

// LOOP
void loop() {
    procesarRPMHall(); //cálculo de RPM constantemente
    actualizarAvance(); //actualización de avance si la diferencia RPM supera el umbral
    procesarPulsoCKP();

    // MONITOR SERIE
    static uint32_t last_print_ms = 0;
    const uint32_t periodo_print_ms = 500;
    if (millis() - last_print_ms >= periodo_print_ms) {
        last_print_ms = millis();
        uint32_t intervalo_print;
        portENTER_CRITICAL(&mux);
        intervalo_print = intervalo_sensor_rpm;
        portEXIT_CRITICAL(&mux);
        Serial.print(" | RPM Sensor medida: ");
        Serial.print(rpm_sensor, 1);
        Serial.print(" | Intervalo Sensor: ");
        Serial.print(intervalo_print / 1000.0f, 3);
        Serial.print(" ms");
    }
} */