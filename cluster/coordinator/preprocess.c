/*
 * preprocess.c — Calibración inicial y filtro pasabanda en el coordinador.
 *
 * Se replica el procedimiento del firmware Arduino detector_sismos.ino:
 *   1. Promedia 300 muestras quietas para obtener baseline X/Y/Z.
 *   2. Comprueba que el rango min-max no supere 600 cuentas por eje.
 *   3. Resta el baseline a cada muestra posterior.
 *   4. Aplica el mismo filtro IIR de primer orden pasa-altos (0.5 Hz) seguido
 *      del pasa-bajos (20 Hz), con frecuencia de muestreo de FS_HZ.
 *
 * IMPORTANTE:
 * sample_t ya contiene aceleración en g (la conversión raw/8192 se realiza en
 * lib/seismic.c). Por eso los offsets y el filtrado aquí también trabajan en g;
 * no se vuelve a dividir entre 8192.
 *
 * El antiguo sketch esperaba 1200 ms antes de calibrar porque allí el sensor y
 * el servo acababan de inicializarse. En esta arquitectura el firmware inicializa
 * el MPU antes de transmitir, y source_open() inicia una sesión nueva vaciando
 * la FIFO. No se añade una espera artificial que dejaría muestras antiguas
 * acumulándose mientras el coordinador duerme.
 */
#include "preprocess.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define CALIBRATION_SAMPLES       300U
#define ACCEL_LSB_PER_G           8192.0f
#define CALIBRATION_SPAN_COUNTS   600.0f

#define HP_CUTOFF_HZ              0.5f
#define LP_CUTOFF_HZ              20.0f
#define PI_F                      3.14159265f

/* Coeficientes idénticos a los del sketch Arduino anterior. */
#define HP_ALPHA (1.0f / (1.0f + (2.0f * PI_F * HP_CUTOFF_HZ / (float)FS_HZ)))
#define LP_RATIO (2.0f * PI_F * LP_CUTOFF_HZ / (float)FS_HZ)
#define LP_ALPHA (LP_RATIO / (1.0f + LP_RATIO))

typedef struct {
    float previous_input;
    float previous_high_pass;
    float previous_low_pass;
} axis_filter_t;

static double sums[3];
static float minimums[3];
static float maximums[3];
static float baseline[3];
static unsigned int calibration_count;
static int calibrated;
static axis_filter_t filters[3];

static void reset_filters(void)
{
    memset(filters, 0, sizeof filters);
}

static float band_pass(float input, axis_filter_t *filter)
{
    float high_pass = HP_ALPHA *
        (filter->previous_high_pass + input - filter->previous_input);

    filter->previous_input = input;
    filter->previous_high_pass = high_pass;

    float low_pass = LP_ALPHA * high_pass +
        (1.0f - LP_ALPHA) * filter->previous_low_pass;

    filter->previous_low_pass = low_pass;
    return low_pass;
}

static void report_calibration(void)
{
    const char *axis_names[3] = {"X", "Y", "Z"};
    float spans_counts[3];
    int unstable = 0;

    fprintf(stderr, "\n[preprocess] calibracion inicial completada (%u muestras)\n",
            CALIBRATION_SAMPLES);

    for (int i = 0; i < 3; ++i) {
        spans_counts[i] = (maximums[i] - minimums[i]) * ACCEL_LSB_PER_G;
        fprintf(stderr,
                "[preprocess] eje %s: offset=%+.6f g (%+.1f cuentas), rango=%.1f cuentas\n",
                axis_names[i], baseline[i], baseline[i] * ACCEL_LSB_PER_G,
                spans_counts[i]);

        if (spans_counts[i] > CALIBRATION_SPAN_COUNTS)
            unstable = 1;
    }

    if (unstable) {
        fprintf(stderr,
                "[preprocess] ADVERTENCIA: el rango de calibracion supero %.0f cuentas en al menos un eje; "
                "se conservaron los offsets calculados.\n",
                CALIBRATION_SPAN_COUNTS);
    }

    fprintf(stderr, "[preprocess] filtro IIR pasabanda: %.1f-%.1f Hz a %d Hz\n\n",
            HP_CUTOFF_HZ, LP_CUTOFF_HZ, FS_HZ);
}

void preprocess_init(void)
{
    memset(sums, 0, sizeof sums);
    memset(baseline, 0, sizeof baseline);
    memset(minimums, 0, sizeof minimums);
    memset(maximums, 0, sizeof maximums);
    calibration_count = 0;
    calibrated = 0;
    reset_filters();

    fprintf(stderr,
            "[preprocess] calibrando con %u muestras; mantenga el sensor fijo.\n",
            CALIBRATION_SAMPLES);
}

int preprocess_sample(const sample_t *in, sample_t *out)
{
    if (!in || !out)
        return -1;

    const float values[3] = {in->ax, in->ay, in->az};

    /* Las primeras 300 muestras se reservan exclusivamente para calibrar. */
    if (!calibrated) {
        if (calibration_count == 0) {
            for (int i = 0; i < 3; ++i) {
                minimums[i] = values[i];
                maximums[i] = values[i];
            }
        }

        for (int i = 0; i < 3; ++i) {
            sums[i] += values[i];
            if (values[i] < minimums[i]) minimums[i] = values[i];
            if (values[i] > maximums[i]) maximums[i] = values[i];
        }

        calibration_count++;

        if (calibration_count < CALIBRATION_SAMPLES)
            return 0;

        for (int i = 0; i < 3; ++i)
            baseline[i] = (float)(sums[i] / (double)CALIBRATION_SAMPLES);

        calibrated = 1;
        reset_filters();
        report_calibration();

        /* Igual que calibrateAtRest(): la muestra 300 no entra a la ventana. */
        return 0;
    }

    out->t_ms = in->t_ms;
    out->ax = band_pass(in->ax - baseline[0], &filters[0]);
    out->ay = band_pass(in->ay - baseline[1], &filters[1]);
    out->az = band_pass(in->az - baseline[2], &filters[2]);

    return 1;
}
