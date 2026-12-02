#define _POSIX_C_SOURCE 200809L
#include "seismic.h"
#include "seismic_ioctl.h"

#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static __u32 servo, alarm_on;
static struct seismic_info info = {
    .rate_hz = SEISMIC_RATE_HZ,
    .source = SEISMIC_SRC_SIMULATED,
    .samples_total = (1ULL << 40) + 21,
    .samples_dropped = (1ULL << 33) + 3,
};

/* Un archivo temporal entrega los bytes. Solo se simulan los ioctl del driver. */
int __wrap_ioctl(int fd, unsigned long cmd, ...)
{
    assert(fd >= 0);
    va_list args;
    va_start(args, cmd);
    switch (cmd) {
    case SEISMIC_IOC_GET_INFO:
        *va_arg(args, struct seismic_info *) = info;
        break;
    case SEISMIC_IOC_SET_SERVO:
        servo = *va_arg(args, __u32 *);
        break;
    case SEISMIC_IOC_SET_ALARM:
        alarm_on = *va_arg(args, __u32 *);
        break;
    default:
        va_end(args);
        errno = ENOTTY;
        return -1;
    }
    va_end(args);
    return 0;
}

static void comprobar_controles(void)
{
    seismic_status_t status;
    assert(seismic_get_status(&status) == 0);
    assert(status.simulated == 1 && status.rate_hz == info.rate_hz);
    assert(status.samples_total == info.samples_total);
    assert(status.samples_dropped == info.samples_dropped);
    info.source = SEISMIC_SRC_HARDWARE;
    assert(seismic_get_status(&status) == 0 && status.simulated == 0);
    assert(seismic_set_servo(42) == 0 && servo == 42);
    assert(seismic_set_servo(-1) == 0 && servo == 0);
    assert(seismic_set_servo(200) == 0 && servo == 180);
    assert(seismic_set_alarm(-1) == 0 && alarm_on == 1);
    assert(seismic_set_alarm(0) == 0 && alarm_on == 0);
}

int main(void)
{
    char path[] = "/tmp/seismic-abi-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    const struct seismic_sample raw[] = {
        {  1900000, -16384, 8192, 16384, SEISMIC_SF_SIMULATED },
        { 12200000,      0,    0,     0, SEISMIC_SF_OVERRUN },
    };
    assert(write(fd, raw, sizeof raw) == (ssize_t)sizeof raw);
    assert(close(fd) == 0);

    seismic_reading_t sample;
    assert(seismic_open(path) == 0);
    assert(seismic_open(path) == -1 && errno == EBUSY);
    assert(seismic_read_sample(NULL) == -1 && errno == EINVAL);
    assert(seismic_read_sample(&sample) == 0 && sample.t_ms == 0);
    assert(sample.ax == -1.0f && sample.ay == 0.5f && sample.az == 1.0f);
    assert(sample.overrun == 0);
    comprobar_controles();
    seismic_close();
    assert(seismic_read_sample(&sample) == -1 && errno == EBADF);

    /* La segunda muestra de la sesión anterior seguía pendiente al cerrar. */
    assert(seismic_open(path) == 0);
    assert(unlink(path) == 0);
    assert(seismic_read_sample(&sample) == 0 && sample.t_ms == 0);
    assert(sample.ax == -1.0f && sample.overrun == 0);
    assert(seismic_read_sample(&sample) == 0 && sample.t_ms == 10);
    assert(sample.overrun == 1);
    assert(seismic_read_sample(&sample) == -1 && errno == EIO);
    seismic_close();
    puts("Pruebas de libseismic.a correctas.");
    return 0;
}
