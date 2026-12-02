#define _POSIX_C_SOURCE 200809L
#include "seismic.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static int probar_dispositivo(void)
{
    seismic_status_t estado;
    if (seismic_get_status(&estado) < 0) {
        perror("seismic_get_status");
        return EXIT_FAILURE;
    }
    printf("Fuente %s, %u Hz, %" PRIu64 " muestras tomadas, %" PRIu64
           " descartadas\n", estado.simulated ? "simulada" : "hardware",
           estado.rate_hz, estado.samples_total, estado.samples_dropped);

    for (int i = 0; i < 5; ++i) {
        seismic_reading_t muestra;
        if (seismic_read_sample(&muestra) < 0) {
            perror("seismic_read_sample");
            return EXIT_FAILURE;
        }
        printf("%" PRIu64 " ms  ax=% .4f g  ay=% .4f g  az=% .4f g  overrun=%d\n",
               muestra.t_ms, muestra.ax, muestra.ay, muestra.az, muestra.overrun);
    }

    puts("Prueba de actuadores: servo a 45 grados y alarma durante medio segundo.");
    if (seismic_set_servo(45) < 0) {
        perror("seismic_set_servo(45)");
        return EXIT_FAILURE;
    }
    if (seismic_set_alarm(1) < 0) {
        perror("seismic_set_alarm(1)");
        return EXIT_FAILURE;
    }
    const struct timespec pausa = { .tv_sec = 0, .tv_nsec = 500000000L };
    if (nanosleep(&pausa, NULL) < 0) {
        perror("nanosleep");
        return EXIT_FAILURE;
    }
    if (seismic_set_alarm(0) < 0) {
        perror("seismic_set_alarm(0)");
        return EXIT_FAILURE;
    }
    if (seismic_set_servo(180) < 0) {
        perror("seismic_set_servo(180)");
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

int main(int argc, char **argv)
{
    if (argc > 2) {
        fprintf(stderr, "Uso: %s [dispositivo]\n", argv[0]);
        return EXIT_FAILURE;
    }
    if (seismic_open(argc == 2 ? argv[1] : NULL) < 0) {
        perror("seismic_open");
        return EXIT_FAILURE;
    }
    int resultado = probar_dispositivo();
    seismic_close();
    return resultado;
}
