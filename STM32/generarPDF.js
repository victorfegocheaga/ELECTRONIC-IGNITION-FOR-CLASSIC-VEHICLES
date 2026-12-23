const pdfMake = require('pdfmake');
const fs = require('fs');

// Define document content (markdown-like blocks)
const docDefinition = {
  title: 'Explicación del Firmware STM32F103C8 – Encendido',
  pageSize: 'A4',
  margin: [40, 60, 40, 60],
  content: [
    {
      text: 'Explicación del Firmware STM32F103C8 – Encendido',
      style: 'header',
      alignment: 'center',
      margin: [0, 0, 0, 10],
    },
    {
      text:
        'Documento generado a partir del firmware de control de encendido IGBT con sensor Hall único.',
      alignment: 'center',
      margin: [0, 0, 0, 10],
    },
    { text: ' ', margin: [0, 0, 0, 5] },
    // --- 1. Visión General Estructural ---
    {
      text: '1. Visión General Estructural',
      style: 'subheader',
    },
    {
      text:
        'El firmware está diseñado para controlar un sistema de encendido de bobina (IGBT) utilizando un sensor Hall único en una placa STM32F103C8 (Blue Pill).',
      margin: [0, 0, 0, 4],
    },
    {
      text: 'Hardware:',
      margin: [0, 0, 0, 2],
    },
    {
      text: '- PA9: Puerta IGBT',
      margin: [12, 0, 0, 2],
    },
    {
      text: '- PA10: Sensor Hall',
      margin: [12, 0, 0, 2],
    },
    {
      text: '- PC13: LED de estado',
      margin: [12, 0, 0, 2],
    },
    {
      text: '- PB10/PB11: USART3 para telemetría',
      margin: [12, 0, 0, 2],
    },
    {
      text: 'TIM2: Temporizador exclusivo en modo One-Pulse (OPM) para generar el pulso de dwell.',
      margin: [12, 0, 0, 4],
    },
    { text: ' ', margin: [0, 0, 0, 5] },
    // --- 2. Variables ---
    {
      text: '2. Variables Principales',
      style: 'subheader',
    },
    // table of variables
    {
      table: {
        headerRows: 1,
        widths: [50, 'auto'],
        body: [
          [
            { text: 'Variable', bold: true },
            { text: 'Descripción', bold: true },
          ],
          ['dwell_us', 'Dwell fijo 3 ms'],
          ['PULSO_LOW_MIN_US', 'Pulso LOW mínimo válido (200 µs)'],
          ['TIMEOUT_RPM_US', 'Timeout 0.5 s sin pulsos'],
          ['RPM_MAX_VALIDA', 'RPM máximo admisible (10 000)'],
          ['PULSOS_POR_VUELTA', '1 pulso por vuelta'],
          ['INTERVALO_MIN_VALIDO_US', 'Intervalo mínimo para RPM válida'],
          ['ANGULO_CKP_A_PMS_DEG', 'Ángulo entre pulso CKP y PMS (360°)'],
          ['estado_igbt', 'Estado del IGBT: 0 reposo, 1 esperando, 2 cargando'],
          ['rpm_sensor', 'RPM calculada desde el sensor'],
          ['avance_deg', 'Adelanto en grados (interpolado)'],
        ],
      },
      margin: [0, 4, 0, 5],
    },
    { text: ' ', margin: [0, 0, 0, 5] },
    // --- 3. Funciones Principales ---
    {
      text: '3. Funciones Principales',
      style: 'subheader',
    },
    {
      text: 'CriticalSection',
      margin: [0, 0, 0, 2],
    },
    {
      text:
        'Protege acceso compartido a variables entre loop e ISR. Deshabilita __disable_irq() y restaura PRIMASK al destruir.',
      margin: [0, 0, 0, 4],
    },
    {
      text: 'onHallSensor()',
      margin: [0, 0, 0, 2],
    },
    {
      text:
        'ISR del sensor Hall (flanco CHANGE). Mide pulso LOW, valida ancho, calcula intervalo, filtra ruido y activa bandera NUEVO_DATO_sensor.',
      margin: [0, 0, 0, 4],
    },
    {
      text: 'procesarSensorUnico()',
      margin: [0, 0, 0, 2],
    },
    {
      text:
        'Bucle principal: lee datos del sensor, calcula RPM, actualiza adelanto y llama a programarIGBT. Gestiona timeout de 0.5 s.',
      margin: [0, 0, 0, 4],
    },
    {
      text: 'obtenerAvance(float rpm)',
      margin: [0, 0, 0, 2],
    },
    {
      text:
        'Interpolación lineal sobre tabla de 12 valores RPM→grados. Devuelve valor límites si rpm fuera de rango.',
      margin: [0, 0, 0, 4],
    },
    {
      text: 'actualizarAvance()',
      margin: [0, 0, 0, 2],
    },
    {
      text:
        'Actualiza avance_deg solo si la RPM cambia ≥30 unidades, evitando cambios bruscos.',
      margin: [0, 0, 0, 4],
    },
    {
      text: 'programarIGBT(uint32_t instante_sensor)',
      margin: [0, 0, 0, 2],
    },
    {
      text:
        'Convierte el ángulo deseado en un retardo de tiempo. Valida que la bobina no esté cargando, calcula tiempo de inicio de carga, y arma timer TIM2 con el retardo restante. Si el loop llega tarde, cancela el disparo.',
      margin: [0, 0, 0, 4],
    },
    {
      text: 'onTimerIGBT()',
      margin: [0, 0, 0, 2],
    },
    {
      text:
        'ISR del timer TIM2 (modo OPM). Enciende gate al iniciar carga, después de dwell la apaga. Estados: 0 reposo, 1 esperando, 2 cargando.',
      margin: [0, 0, 0, 4],
    },
    {
      text: 'setup()',
      margin: [0, 0, 0, 2],
    },
    {
      text:
        'Inicializa pines, USART3, y configura TIM2 con modo OPM, prioridad de interrupción máxima y estado apagado inicial.',
      margin: [0, 0, 0, 4],
    },
    {
      text: 'loop()',
      margin: [0, 0, 0, 2],
    },
    {
      text:
        ' Llama a procesarSensorUnico() y cada 500 ms imprime telemetría por USART3 (RPM, ADVx100, LOW, WAIT, estado).',
      margin: [0, 0, 0, 4],
    },
    { text: ' ', margin: [0, 0, 0, 5] },
    // --- 4. Flujo Completo ---
    {
      text: '4. Flujo Completo de una Chispa',
      style: 'subheader',
    },
    {
      text:
        '1️⃣ Sensor Hall detecta flanco bajada → guarda fall_time_sensor. 2️⃣ Flanco subida mide pulso, valida y activa NUEVO_DATO_sensor. 3️⃣ loop() lee datos, calcula RPM, actualiza adelanto, llama a programarIGBT. 4️⃣ programarIGBT calcula retardo y arma timer TIM2. 5️⃣ ISR TIM2 enciende gate (carga bobina) y vuelve a armar timer de dwell 3 ms. 6️⃣ ISR TIM2 después de 3 ms apaga gate, estado = 0, timer se detiene por OPM. Si se pierde sensor (timeout 0.5 s), todo se reinicia a estado inactivo.',
      margin: [0, 0, 0, 4],
    },
    { text: ' ', margin: [0, 0, 0, 5] },
    // --- 5. Consideraciones ---
    {
      text: '5. Consideraciones de Programación',
      style: 'subheader',
    },
    {
      text: 'Secciones críticas: usa PRIMASK; robusto en contexto anidado.',
      margin: [0, 0, 0, 2],
    },
    {
      text: 'Modo One-Pulse (OPM): timer se detiene automáticamente tras cada alarma.',
      margin: [0, 0, 0, 2],
    },
    {
      text: 'Resolución y overflow: setOverflow adapta prescaler para esperas >65535 µs.',
      margin: [0, 0, 0, 2],
    },
    {
      text: 'Compatibilidad core Arduino: condicionales HardwareSerial vs Uart.',
      margin: [0, 0, 0, 2],
    },
    {
      text: 'Telemetría no bloqueante: cada 500 ms, snprintf + disponibleForWrite.',
      margin: [0, 0, 0, 2],
    },
    {
      text: 'Validación de pulsos: rechazo LOW<200 µs y intervalo<600000 µs.',
      margin: [0, 0, 0, 2],
    },
    {
      text: 'Timeout 0.5 s: detiene todo si no hay pulsos.',
      margin: [0, 0, 0, 2],
    },
    {
      text: 'No reprogramación mientras se carga: check estado_igbt==2.',
      margin: [0, 0, 0, 2],
    },
    {
      text: 'Adelanto máximo 360°: si llega, se ignora el disparo.',
      margin: [0, 0, 0, 2],
    },
    {
      text: 'Dwell fijo 3 ms: no varía con batería ni temperatura.',
      margin: [0, 0, 0, 2],
    },
    { text: ' ', margin: [0, 0, 0, 5] },
    // --- 6. Resumen ---
    {
      text: '6. Resumen',
      style: 'subheader',
    },
    {
      text:
        'El firmware sigue pipeline sensor → cálculo RPM → interpolación adelanto → programación timer → disparo IGBT → dwell 3 ms → apagar. Todo protegido por secciones críticas y usando modo One-Pulse para temporalización exacta. Telemetría cada 500 ms por USART3 permite monitoreo en tiempo real.',
      margin: [0, 0, 0, 4],
    },
    { text: ' ', margin: [0, 0, 0, 5] },
    // Footer
    {
      text: 'Generado a partir del firmware STM32F103C8 – Encendido',
      alignment: 'center',
      fontSize: 8,
      margin: [0, 10, 0, 0],
    },
  ],
  styles: {
    header: {
      fontSize: 18,
      bold: true,
      margin: [0, 0, 0, 8],
    },
    subheader: {
      fontSize: 13,
      bold: true,
      margin: [0, 6, 0, 4],
    },
  },
};

// Generar PDF
const pdfDoc = pdfMake.createPdf(docDefinition);

// Escribir archivo
pdfDoc.writeToFile('Explicacion_Firmware.pdf', (err) => {
  if (err) console.error('Error al generar PDF:', err);
  else console.log('PDF generado: Explicacion_Firmware.pdf');
});