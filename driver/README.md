
# Driver del detector sismico

Modulo de kernel de Linux escrito en C.

El driver crea /dev/seismic0 y permite recibir muestras
del acelerometro y controlar el servo y el buzzer.

## Archivos

- seismic_driver.c: operaciones principales del driver.
- seismic_internal.h: declaraciones internas.
- seismic_sim.c: fuente de datos simulados.
- seismic_usb.c: comunicacion directa con el CH340G.
- Makefile: compilacion del modulo.

## Compilacion

    make

## Modo simulado

    sudo insmod seismic.ko simulate=1
    sudo chown "$USER" /dev/seismic0

## Modo hardware

El dispositivo esperado es un Arduino con CH340G,
identificador USB 1a86:7523.

Se debe liberar la interfaz USB del driver ch341
antes de asociarla con seismic_usb.

    sudo insmod seismic.ko
    sudo chown "$USER" /dev/seismic0

## Protocolo serial

115200 baudios, 8N1, 100 muestras por segundo.

Paquete Arduino -> driver:

    A5 5A SEQ AX_L AX_H AY_L AY_H AZ_L AZ_H CHECKSUM

El checksum es el XOR de SEQ y los seis bytes
de aceleracion.

Los valores son enteros de 16 bits little-endian.
El acelerometro utiliza una escala de 8192 cuentas/g (±4 g).

Paquete driver -> Arduino:

    5A A5 CMD VALUE CHECKSUM

El checksum es CMD XOR VALUE.

Comandos:

- S: posicion del servo (0 a 180 grados).
- A: alarma (0 apagada, 1 encendida).
- H: heartbeat (valor 0), aproximadamente cada 500 ms
  mientras el dispositivo esta abierto.

El firmware debe apagar la alarma si pierde
comunicacion durante 2 segundos.

## Operaciones

- open: apertura exclusiva del dispositivo.
- read: lectura de muestras completas de 16 bytes.
- ioctl: control del servo, alarma, informacion y FIFO.
- release: apagar alarma y colocar servo en 0 grados.

## Buffer

El driver utiliza un buffer circular de 256 muestras.
Cuando se llena, descarta la muestra mas antigua.

## Verificacion

    lsmod | grep seismic
    ls -l /dev/seismic0
    sudo dmesg | grep seismic

## Descargar

Cerrar primero cualquier programa que utilice el driver.

    sudo rmmod seismic

## Estado de validacion

El nucleo simulado original fue compilado, cargado y
probado mediante lectura binaria.

La version USB requiere validacion con el Arduino,
su firmware compatible y la biblioteca real.
