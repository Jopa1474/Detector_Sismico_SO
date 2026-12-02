# Hardware del detector sísmico

## Firmware

El firmware del Arduino UNO está en `seismic_arduino.ino`. Se comunica con el driver Linux personalizado mediante el conversor USB-serial CH340G.

### Configuración de comunicación

- UART: 115200 baudios, 8N1.
- Frecuencia de muestreo: 100 muestras/s.
- MPU: acelerómetro en ±4 g, sensibilidad nominal de 8192 cuentas/g.
- Las muestras se transmiten como aceleraciones crudas; el procesamiento y la conversión a g se realizan en Linux.
- El canal Serial transporta exclusivamente paquetes binarios. No agregar mensajes de depuración con `Serial.print()` o `Serial.println()`.

### Protocolo Arduino → Linux

Paquete de 10 bytes:

`A5 5A SEQ AX_L AX_H AY_L AY_H AZ_L AZ_H CHECKSUM`

- `SEQ`: secuencia de 8 bits, con desbordamiento natural de 255 a 0.
- Cada eje es un entero de 16 bits con signo, little-endian.
- `CHECKSUM`: XOR de `SEQ` y los seis bytes de aceleración.

### Protocolo Linux → Arduino

Paquete de 5 bytes:

`5A A5 CMD VALUE CHECKSUM`

- `S`: posición del servo, de 0 a 180 grados.
- `A`: alarma, 0 apagada y 1 encendida.
- `H`: heartbeat; `VALUE` debe ser 0.
- `CHECKSUM`: `CMD XOR VALUE`.

Si se pierde la comunicación durante 2 segundos mientras la alarma está activa, el firmware apaga el buzzer.

**Limitación del contrato actual:** el comando `A` solo transmite encendido/apagado. Por ello este firmware utiliza un único patrón de alarma (2 kHz, 100 ms cada 500 ms). Para tener patrones distintos para los niveles 3 y 4 se debe ampliar el contrato, el `ioctl`, la biblioteca y el driver.

## Conexiones del prototipo

| Componente | Conexión |
|---|---|
| MPU-9255 SDA | Arduino A4 |
| MPU-9255 SCL | Arduino A5 |
| MPU-9255 AD0 | GND (dirección I2C 0x68) |
| MPU-9255 NCS | 3.3 V (modo I2C) |
| MPU-9255 FSYNC | GND |
| MPU-9255 VCC | 3.3 V, según el módulo utilizado |
| SG90 señal | Arduino D9 |
| Buzzer MH-FMD señal | Arduino D8 |
| Buzzer VCC | 5 V |
| Tierras | GND común entre Arduino y las fuentes externas |

El SG90 debe alimentarse desde una fuente regulada adecuada para sus picos de corriente, con GND común con el Arduino. Verificar la tensión admitida por el módulo MPU concreto antes de conectar VCC; no aplicar 5 V a sus líneas I2C si el módulo no incluye adaptación de nivel.

## Cargar y probar

1. Abrir `seismic_arduino.ino` en Arduino IDE.
2. Seleccionar la placa Arduino UNO y el puerto correspondiente.
3. Compilar y cargar el firmware.
4. Cerrar el Monitor Serial antes de que Linux intente asociar su driver USB personalizado.
5. No utilizar el monitor serie para depurar este firmware: los bytes del puerto son el protocolo binario.

El LED integrado parpadea en grupos si el firmware falla durante la detección o configuración del MPU:

- 1 parpadeo: no se encuentra el sensor I2C.
- 2 parpadeos: falla la lectura de `WHO_AM_I`.
- 3 parpadeos: identificador de sensor no compatible.
- 4 parpadeos: falla la configuración del acelerómetro.
