# Biblioteca del detector sísmico

`libseismic.a` conecta al coordinador con el dispositivo Linux `/dev/seismic0`.
La aplicación incluye [seismic.h](../include/seismic.h) y enlaza con la biblioteca.
Los registros binarios de lectura y los comandos del driver se definen en
[seismic_ioctl.h](../include/seismic_ioctl.h).

## Contratos
## Compilar y probar

- **Lo que la biblioteca ofrece:** [`include/seismic.h`](../include/seismic.h)
  (`seismic_open`, `seismic_read_sample`, `seismic_set_servo`, `seismic_set_alarm`,
  `seismic_get_status`, `seismic_close`).
- **Cómo habla con el driver:** [`include/seismic_ioctl.h`](../include/seismic_ioctl.h)
  (formato de `read()` y comandos `ioctl`).

```sh
make -C lib             # genera lib/libseismic.a
make -C lib check       # prueba automática sin dispositivo
```

La prueba automática usa un archivo temporal con muestras binarias y simula
los comandos `ioctl` para comprobar los valores que intercambian biblioteca y driver.

Con el driver de C cargado, permisos de acceso y el dispositivo libre, se puede
ejecutar la misma prueba de dispositivo en modo simulado del driver (`simulate=1`)
o con el Arduino conectado.

```sh
make -C lib test-device
```

Este programa muestra el estado y cinco muestras, mueve el servo a 45 grados,
enciende la alarma durante medio segundo y devuelve ambos a reposo. Para otra
ruta, usá `make -C lib test-device DEVICE=/dev/otro_dispositivo`.

## Uso desde el coordinador

1. Abrí una sesión con `seismic_open(NULL)`. También podés pasar una ruta.
2. Consultá la frecuencia, la fuente y los contadores con `seismic_get_status`.
3. Llamá a `seismic_read_sample` por cada muestra. La biblioteca lee por lotes y
   entrega cada registro en orden. Los ejes están en g, el tiempo en milisegundos
   desde la primera muestra de la sesión y `overrun` indica pérdida de muestras.
4. Enviá la posición con `seismic_set_servo` y el estado del buzzer con
   `seismic_set_alarm`. La biblioteca limita el ángulo a 0–180 grados.
5. Cerrá con `seismic_close()`. Al liberar el dispositivo, el driver apaga la
   alarma y lleva el servo a cero.

La API mantiene una sesión por proceso. Si la aplicación usa varios hilos,
debe serializar las llamadas. Las operaciones que devuelven `int` indican
éxito con 0 o error con −1 y `errno`. Si una señal interrumpe la lectura,
`seismic_read_sample` devuelve −1 y deja `errno` en `EINTR`.

Al integrar la biblioteca con `feature/integracion-sensor`, el Makefile del
coordinador la selecciona con `make SEISMIC_LIB=real`.
