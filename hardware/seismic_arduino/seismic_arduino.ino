/*
 * Detector sismico - firmware Arduino UNO + MPU-9255
 * Protocolo compatible con driver/seismic_usb.c
 *
 * UART: 115200 baudios, 8N1
 * Muestreo: 100 Hz
 * Acelerometro: +/-4 g (8192 cuentas/g)
 *
 * Arduino -> Linux (10 bytes):
 *   A5 5A SEQ AX_L AX_H AY_L AY_H AZ_L AZ_H CHECKSUM
 *   CHECKSUM = XOR de SEQ y los seis bytes de aceleracion.
 *
 * Linux -> Arduino (5 bytes):
 *   5A A5 CMD VALUE CHECKSUM
 *   CHECKSUM = CMD XOR VALUE
 *   'S': angulo del servo, 0..180 grados.
 *   'A': alarma, 0 apagada / 1 encendida.
 *   'H': heartbeat, VALUE debe ser 0.
 *
 * IMPORTANTE:
 * - Serial se reserva exclusivamente para el protocolo binario. No agregar
 *   Serial.print()/println(), porque contaminaria los paquetes.
 * - El Arduino transmite aceleraciones crudas. La conversion a g y el
 *   procesamiento (filtrado, RMS, STA/LTA, FFT, etc.) corresponden a Linux.
 * - El comando A del contrato actual es binario (encendido/apagado), por lo
 *   que se usa un unico patron de alarma: 2 kHz, 100 ms cada 500 ms.
 */

#include <Wire.h>
#include <Servo.h>
#include <stdint.h>
#include <string.h>

// -----------------------------------------------------------------------------
// Configuracion general
// -----------------------------------------------------------------------------

static const uint32_t SERIAL_BAUD = 115200UL;
static const uint32_t SAMPLE_PERIOD_US = 10000UL; // 100 Hz
static const uint8_t SAMPLE_PACKET_SIZE = 10;
static const uint8_t COMMAND_PACKET_SIZE = 5;

// -----------------------------------------------------------------------------
// MPU-9255
// -----------------------------------------------------------------------------

static const uint8_t MPU_ADDR_PRIMARY = 0x68;
static const uint8_t MPU_ADDR_SECONDARY = 0x69;

static const uint8_t REG_SMPLRT_DIV    = 0x19;
static const uint8_t REG_CONFIG        = 0x1A;
static const uint8_t REG_ACCEL_CONFIG  = 0x1C;
static const uint8_t REG_ACCEL_CONFIG2 = 0x1D;
static const uint8_t REG_ACCEL_XOUT_H  = 0x3B;
static const uint8_t REG_PWR_MGMT_1    = 0x6B;
static const uint8_t REG_PWR_MGMT_2    = 0x6C;
static const uint8_t REG_WHO_AM_I      = 0x75;

// 0x08 selecciona +/-4 g. Sensibilidad nominal: 8192 cuentas/g.
static const uint8_t ACCEL_CONFIG_VALUE = 0x08;
static const uint16_t ACCEL_LSB_PER_G = 8192;

static uint8_t mpuAddress = 0;

// -----------------------------------------------------------------------------
// Servo SG90
// -----------------------------------------------------------------------------

static const uint8_t SERVO_PIN = 9;
static const uint16_t SERVO_MIN_US = 544;
static const uint16_t SERVO_MAX_US = 2400;
static const uint8_t SERVO_INITIAL_DEG = 180;

static Servo indicatorServo;
static uint8_t currentServoAngle = SERVO_INITIAL_DEG;

// -----------------------------------------------------------------------------
// Buzzer MH-FMD
// -----------------------------------------------------------------------------

static const uint8_t BUZZER_PIN = 8;
static const uint16_t ALARM_FREQUENCY_HZ = 2000;
static const uint16_t ALARM_INTERVAL_MS = 500;
static const uint16_t ALARM_DURATION_MS = 100;

static bool alarmEnabled = false;
static bool buzzerSounding = false;
static uint32_t alarmCycleStartMs = 0;

// El modulo MH-FMD usado en el prototipo mantiene apagado el buzzer con HIGH.
static void stopBuzzer()
{
    noTone(BUZZER_PIN);
    digitalWrite(BUZZER_PIN, HIGH);
    buzzerSounding = false;
}

static void setAlarm(bool enabled)
{
    if (enabled == alarmEnabled) {
        return;
    }

    alarmEnabled = enabled;

    if (alarmEnabled) {
        alarmCycleStartMs = millis();
    } else {
        stopBuzzer();
    }
}

static void updateBuzzer()
{
    if (!alarmEnabled) {
        if (buzzerSounding) {
            stopBuzzer();
        }
        return;
    }

    const uint32_t phase =
        (millis() - alarmCycleStartMs) % ALARM_INTERVAL_MS;
    const bool shouldSound = (phase < ALARM_DURATION_MS);

    if (shouldSound && !buzzerSounding) {
        tone(BUZZER_PIN, ALARM_FREQUENCY_HZ);
        buzzerSounding = true;
    } else if (!shouldSound && buzzerSounding) {
        stopBuzzer();
    }
}

// -----------------------------------------------------------------------------
// Comunicacion y watchdog
// -----------------------------------------------------------------------------

static uint8_t sampleSequence = 0;
static uint8_t commandBuffer[COMMAND_PACKET_SIZE];
static uint8_t commandPosition = 0;

static bool communicationSeen = false;
static uint32_t lastValidCommandMs = 0;
static const uint32_t COMMUNICATION_TIMEOUT_MS = 2000UL;

static void markCommunication()
{
    communicationSeen = true;
    lastValidCommandMs = millis();
}

static void updateCommunicationWatchdog()
{
    if (alarmEnabled && communicationSeen &&
        (uint32_t)(millis() - lastValidCommandMs) >= COMMUNICATION_TIMEOUT_MS) {
        // Estado seguro: si se pierde la comunicacion, apagar la alarma.
        setAlarm(false);
        communicationSeen = false;
    }
}

static void setServoAngle(uint8_t angle)
{
    if (angle > 180) {
        return;
    }

    currentServoAngle = angle;
    indicatorServo.write(currentServoAngle);
}

static void processCommandPacket(const uint8_t *packet)
{
    const uint8_t command = packet[2];
    const uint8_t value = packet[3];
    const uint8_t checksum = (uint8_t)(command ^ value);

    if (packet[0] != 0x5A || packet[1] != 0xA5 ||
        checksum != packet[4]) {
        return;
    }

    switch (command) {
        case 'S':
            if (value <= 180) {
                setServoAngle(value);
                markCommunication();
            }
            break;

        case 'A':
            if (value <= 1) {
                setAlarm(value != 0);
                markCommunication();
            }
            break;

        case 'H':
            if (value == 0) {
                markCommunication();
            }
            break;

        default:
            // Comando desconocido: ignorarlo sin alterar el estado.
            break;
    }
}

static void resyncCommandParser()
{
    // Si el paquete recibido era incorrecto, conservar cualquier posible
    // comienzo 5A A5 que haya quedado dentro de los cinco bytes analizados.
    int8_t start = -1;

    for (uint8_t i = 1; i < COMMAND_PACKET_SIZE; ++i) {
        if (commandBuffer[i] == 0x5A) {
            start = (int8_t)i;
            break;
        }
    }

    if (start < 0) {
        commandPosition = 0;
        return;
    }

    const uint8_t remaining = COMMAND_PACKET_SIZE - (uint8_t)start;
    memmove(commandBuffer, commandBuffer + start, remaining);
    commandPosition = remaining;
}

static void consumeCommandByte(uint8_t byteValue)
{
    if (commandPosition == 0) {
        if (byteValue == 0x5A) {
            commandBuffer[0] = byteValue;
            commandPosition = 1;
        }
        return;
    }

    if (commandPosition == 1) {
        if (byteValue == 0xA5) {
            commandBuffer[1] = byteValue;
            commandPosition = 2;
        } else if (byteValue == 0x5A) {
            // Nuevo posible primer byte de cabecera.
            commandBuffer[0] = byteValue;
            commandPosition = 1;
        } else {
            commandPosition = 0;
        }
        return;
    }

    commandBuffer[commandPosition++] = byteValue;

    if (commandPosition == COMMAND_PACKET_SIZE) {
        const uint8_t expected =
            (uint8_t)(commandBuffer[2] ^ commandBuffer[3]);

        if (expected == commandBuffer[4]) {
            processCommandPacket(commandBuffer);
            commandPosition = 0;
        } else {
            resyncCommandParser();
        }
    }
}

static void serviceSerialCommands()
{
    while (Serial.available() > 0) {
        const int incoming = Serial.read();
        if (incoming >= 0) {
            consumeCommandByte((uint8_t)incoming);
        }
    }
}

// -----------------------------------------------------------------------------
// Paquetes de muestras Arduino -> Linux
// -----------------------------------------------------------------------------

static void writeInt16LittleEndian(uint8_t *destination, int16_t value)
{
    const uint16_t bits = (uint16_t)value;
    destination[0] = (uint8_t)(bits & 0xFF);
    destination[1] = (uint8_t)((bits >> 8) & 0xFF);
}

static void sendSamplePacket(int16_t ax, int16_t ay, int16_t az)
{
    uint8_t packet[SAMPLE_PACKET_SIZE];

    packet[0] = 0xA5;
    packet[1] = 0x5A;
    packet[2] = sampleSequence;

    writeInt16LittleEndian(&packet[3], ax);
    writeInt16LittleEndian(&packet[5], ay);
    writeInt16LittleEndian(&packet[7], az);

    uint8_t checksum = packet[2];
    for (uint8_t i = 3; i <= 8; ++i) {
        checksum ^= packet[i];
    }
    packet[9] = checksum;

    const size_t written = Serial.write(packet, sizeof(packet));
    if (written == sizeof(packet)) {
        ++sampleSequence; // uint8_t: desbordamiento circular 255 -> 0.
    }
}

// -----------------------------------------------------------------------------
// I2C y MPU-9255
// -----------------------------------------------------------------------------

static bool writeRegister(uint8_t reg, uint8_t value)
{
    Wire.beginTransmission(mpuAddress);
    Wire.write(reg);
    Wire.write(value);
    return Wire.endTransmission() == 0;
}

static bool readRegisters(uint8_t firstReg, uint8_t *buffer, uint8_t count)
{
    Wire.beginTransmission(mpuAddress);
    Wire.write(firstReg);

    if (Wire.endTransmission(false) != 0) {
        return false;
    }

    const uint8_t received = Wire.requestFrom(mpuAddress, count);
    if (received != count) {
        while (Wire.available()) {
            (void)Wire.read();
        }
        return false;
    }

    for (uint8_t i = 0; i < count; ++i) {
        if (!Wire.available()) {
            return false;
        }
        buffer[i] = (uint8_t)Wire.read();
    }

    return true;
}

static bool readRegister(uint8_t reg, uint8_t &value)
{
    return readRegisters(reg, &value, 1);
}

static bool findMPU()
{
    const uint8_t addresses[] = {
        MPU_ADDR_PRIMARY,
        MPU_ADDR_SECONDARY
    };

    for (uint8_t i = 0; i < sizeof(addresses); ++i) {
        Wire.beginTransmission(addresses[i]);
        if (Wire.endTransmission() == 0) {
            mpuAddress = addresses[i];
            return true;
        }
    }

    return false;
}

static bool initializeMPU()
{
    if (!writeRegister(REG_PWR_MGMT_1, 0x01)) {
        return false;
    }
    delay(100);

    if (!writeRegister(REG_PWR_MGMT_2, 0x00) ||
        !writeRegister(REG_CONFIG, 0x03) ||
        !writeRegister(REG_SMPLRT_DIV, 0x09) ||
        !writeRegister(REG_ACCEL_CONFIG, ACCEL_CONFIG_VALUE) ||
        !writeRegister(REG_ACCEL_CONFIG2, 0x03)) {
        return false;
    }

    delay(50);

    uint8_t configReadback = 0xFF;
    if (!readRegister(REG_ACCEL_CONFIG, configReadback)) {
        return false;
    }

    return (configReadback & 0x18) == ACCEL_CONFIG_VALUE;
}

static int16_t combineBytes(uint8_t highByte, uint8_t lowByte)
{
    const uint16_t bits = ((uint16_t)highByte << 8) | lowByte;
    return (int16_t)bits;
}

static bool readAccelerationRaw(int16_t &ax, int16_t &ay, int16_t &az)
{
    uint8_t data[6];

    if (!readRegisters(REG_ACCEL_XOUT_H, data, sizeof(data))) {
        return false;
    }

    ax = combineBytes(data[0], data[1]);
    ay = combineBytes(data[2], data[3]);
    az = combineBytes(data[4], data[5]);
    return true;
}

// -----------------------------------------------------------------------------
// Indicacion de error: LED_BUILTIN parpadea N veces por ciclo.
// No se envia texto por Serial porque el canal transporta paquetes binarios.
// -----------------------------------------------------------------------------

static void fatalBlink(uint8_t count)
{
    pinMode(LED_BUILTIN, OUTPUT);

    while (true) {
        for (uint8_t i = 0; i < count; ++i) {
            digitalWrite(LED_BUILTIN, HIGH);
            delay(180);
            digitalWrite(LED_BUILTIN, LOW);
            delay(180);
        }
        delay(900);
    }
}

// -----------------------------------------------------------------------------
// Inicializacion y ciclo principal
// -----------------------------------------------------------------------------

static uint32_t nextSampleUs = 0;

void setup()
{
    // Dar tiempo a que el MPU-9255 termine de arrancar cuando todo se
    // energiza a la vez (al conectar el USB). Sin esto, findMPU() podía fallar
    // y el firmware quedaba en fatalBlink() sin enviar nada.
    delay(300);

    pinMode(LED_BUILTIN, OUTPUT);
    digitalWrite(LED_BUILTIN, LOW);

    pinMode(BUZZER_PIN, OUTPUT);
    digitalWrite(BUZZER_PIN, HIGH);
    stopBuzzer();

    indicatorServo.attach(SERVO_PIN, SERVO_MIN_US, SERVO_MAX_US);
    indicatorServo.write(SERVO_INITIAL_DEG);
    currentServoAngle = SERVO_INITIAL_DEG;

    Serial.begin(SERIAL_BAUD);

    Wire.begin();
    // El modulo MPU del prototipo utiliza pull-ups externos a 3.3 V.
    digitalWrite(SDA, LOW);
    digitalWrite(SCL, LOW);
    Wire.setClock(100000UL);
#if defined(WIRE_HAS_TIMEOUT)
    // Evita que un bus I2C trabado congele el firmware para siempre.
    Wire.setWireTimeout(25000UL, true);
#endif

    // Reintentar durante ~2 s antes de rendirse.
    uint8_t attempts = 0;
    while (!findMPU()) {
        if (++attempts >= 20) {
            fatalBlink(1); // No se encontro el sensor I2C.
        }
        delay(100);
    }

    uint8_t whoAmI = 0;
    if (!readRegister(REG_WHO_AM_I, whoAmI)) {
        fatalBlink(2); // No se pudo leer WHO_AM_I.
    }

    if (whoAmI != 0x70 && whoAmI != 0x71 && whoAmI != 0x73) {
        fatalBlink(3); // Identificador no compatible.
    }

    attempts = 0;
    while (!initializeMPU()) {
        if (++attempts >= 5) {
            fatalBlink(4); // Fallo al configurar el acelerometro.
        }
        delay(100);
    }

    nextSampleUs = micros() + SAMPLE_PERIOD_US;
}

void loop()
{
    // Atender comandos y actuadores continuamente; no bloquear el muestreo.
    serviceSerialCommands();
    updateCommunicationWatchdog();
    updateBuzzer();

    const uint32_t now = micros();
    if ((int32_t)(now - nextSampleUs) >= 0) {
        // Mantener la cadencia sin intentar enviar una rafaga si el ciclo se
        // retraso demasiado.
        if ((uint32_t)(now - nextSampleUs) > 5UL * SAMPLE_PERIOD_US) {
            nextSampleUs = now;
        }
        nextSampleUs += SAMPLE_PERIOD_US;

        int16_t ax, ay, az;
        if (readAccelerationRaw(ax, ay, az)) {
            sendSamplePacket(ax, ay, az);
        }
    }
}
