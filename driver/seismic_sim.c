
#include <linux/hrtimer.h>
#include <linux/ktime.h>

#include "seismic_internal.h"

static struct hrtimer timer;
static unsigned int sample_number;
static unsigned int seed = 12345;

/* Genera un poco de ruido para simular el sensor. */
static int noise(void)
{
    seed = seed * 1103515245u + 12345u;

    return (int)((seed >> 16) % 65) - 32;
}

/* Onda triangular sin utilizar punto flotante. */
static int wave(int n, int freq, int amplitude)
{
    int phase = (n * freq) % SEISMIC_RATE_HZ;

    if (phase < 50)
        return -amplitude + (4 * amplitude * phase) / 100;

    return 3 * amplitude - (4 * amplitude * phase) / 100;
}

/* Genera una muestra cada 10 ms. */
static enum hrtimer_restart generate_sample(struct hrtimer *t)
{
    struct seismic_sample sample = {0};

    int n = sample_number;
    int amplitude;

    sample.t_ns = ktime_get_ns();

    /* Reposo con ruido y gravedad en el eje Z. */
    sample.ax = noise();
    sample.ay = noise();
    sample.az = SEISMIC_ACCEL_LSB_PER_G + noise();

    sample.flags = SEISMIC_SF_SIMULATED;

    /* Vibracion leve entre los segundos 20 y 30. */
    if (n >= 2000 && n < 3000) {

        sample.ax += wave(n, 8, 130);
        sample.az += wave(n, 8, 80);
    }

    /* Sismo simulado entre los segundos 35 y 50. */
    if (n >= 3500 && n < 5000) {

        /* Aumentar y disminuir la intensidad. */
        if (n < 4250)
            amplitude = (n - 3500) * 1000 / 750;
        else
            amplitude = (5000 - n) * 1000 / 750;

        sample.ax += wave(n, 2, amplitude);
        sample.ay += wave(n, 3, amplitude / 2);
        sample.az += wave(n, 4, amplitude / 3);
    }

    seismic_push_sample(&sample);

    sample_number++;

    /* Repetir el escenario cada 60 segundos. */
    if (sample_number >= 6000)
        sample_number = 0;

    hrtimer_forward_now(
        t,
        ns_to_ktime(1000000000L / SEISMIC_RATE_HZ)
    );

    return HRTIMER_RESTART;
}

void seismic_sim_start(void)
{
    sample_number = 0;
    seed = 12345;

    hrtimer_setup(
        &timer,
        generate_sample,
        CLOCK_MONOTONIC,
        HRTIMER_MODE_REL
    );

    hrtimer_start(
        &timer,
        ns_to_ktime(1000000000L / SEISMIC_RATE_HZ),
        HRTIMER_MODE_REL
    );
}

void seismic_sim_stop(void)
{
    hrtimer_cancel(&timer);
}
