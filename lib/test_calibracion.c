
#define _POSIX_C_SOURCE 200809L

#include "seismic.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define TEST_DURATION_SECONDS 10.0

static uint64_t monotonic_ns(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0) {
        perror("clock_gettime");
        exit(EXIT_FAILURE);
    }

    return (uint64_t)ts.tv_sec * 1000000000ULL +
           (uint64_t)ts.tv_nsec;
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

    puts("Calibracion estatica: mantenga el sensor quieto.");
    puts("Duracion: 10 segundos.");
    puts("No mueva el dispositivo durante la medicion.\n");

    double sum[3] = {0};
    double sum_sq[3] = {0};

    uint64_t samples = 0;
    uint64_t overruns = 0;

    uint64_t start = monotonic_ns();
    uint64_t duration = (uint64_t)(TEST_DURATION_SECONDS * 1e9);

    while (monotonic_ns() - start < duration) {

        seismic_reading_t sample;

        if (seismic_read_sample(&sample) < 0) {
            perror("seismic_read_sample");
            seismic_close();
            return EXIT_FAILURE;
        }

        double values[3] = {
            sample.ax,
            sample.ay,
            sample.az
        };

        for (int i = 0; i < 3; ++i) {
            sum[i] += values[i];
            sum_sq[i] += values[i] * values[i];
        }

        if (sample.overrun)
            overruns++;

        samples++;
    }

    uint64_t elapsed = monotonic_ns() - start;

    seismic_status_t status;

    if (seismic_get_status(&status) < 0) {
        perror("seismic_get_status");
        seismic_close();
        return EXIT_FAILURE;
    }

    printf("\n===== RESULTADOS =====\n");

    printf("Muestras leidas: %llu\n",
           (unsigned long long)samples);

    printf("Tiempo: %.3f segundos\n", elapsed / 1e9);

    printf("Frecuencia efectiva: %.2f Hz\n",
           samples / (elapsed / 1e9));

    printf("Overruns detectados: %llu\n",
           (unsigned long long)overruns);

    printf("Muestras recibidas en la sesion: %llu\n",
           (unsigned long long)status.samples_total);

    printf("Muestras descartadas en la sesion: %llu\n",
           (unsigned long long)status.samples_dropped);

    const char *axis[] = {"X", "Y", "Z"};

    for (int i = 0; i < 3; ++i) {

        double mean = sum[i] / samples;
        double variance = (sum_sq[i] / samples) - (mean * mean);

        if (variance < 0)
            variance = 0;

        double deviation = sqrt(variance);

        printf("\nEje %s:\n", axis[i]);
        printf("  Offset promedio: %+.6f g\n", mean);
        printf("  Desviacion:       %.6f g\n", deviation);
    }

    seismic_close();

    return EXIT_SUCCESS;
}
