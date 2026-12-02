#define _POSIX_C_SOURCE 200809L
#include "seismic.h"
#include "seismic_ioctl.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <sys/ioctl.h>
#include <unistd.h>

static int device_fd = -1;
static struct seismic_sample batch[32];
static size_t next_sample, sample_count;
static bool have_origin;
static uint64_t origin_ns;

static int require_device(void)
{
    if (device_fd >= 0) return 0;
    errno = EBADF;
    return -1;
}

int seismic_open(const char *path)
{
    if (device_fd >= 0) {
        errno = EBUSY;
        return -1;
    }
    device_fd = open(path ? path : SEISMIC_DEVICE_PATH, O_RDWR | O_CLOEXEC);
    if (device_fd < 0) return -1;

    next_sample = 0;
    sample_count = 0;
    have_origin = false;
    return 0;
}

int seismic_read_sample(seismic_reading_t *out)
{
    if (require_device() < 0) return -1;
    if (!out) {
        errno = EINVAL;
        return -1;
    }

    if (next_sample == sample_count) {
        ssize_t bytes = read(device_fd, batch, sizeof batch);
        if (bytes < 0) return -1;
        if (bytes == 0 || (size_t)bytes % sizeof batch[0] != 0) {
            errno = EIO;
            return -1;
        }
        sample_count = (size_t)bytes / sizeof batch[0];
        next_sample = 0;
    }

    const struct seismic_sample *raw = &batch[next_sample++];
    if (!have_origin) {
        origin_ns = raw->t_ns;
        have_origin = true;
    }
    out->t_ms = (raw->t_ns - origin_ns) / 1000000;
    out->ax = (float)raw->ax / SEISMIC_ACCEL_LSB_PER_G;
    out->ay = (float)raw->ay / SEISMIC_ACCEL_LSB_PER_G;
    out->az = (float)raw->az / SEISMIC_ACCEL_LSB_PER_G;
    out->overrun = (raw->flags & SEISMIC_SF_OVERRUN) != 0;
    return 0;
}

int seismic_set_servo(int deg)
{
    if (require_device() < 0) return -1;
    if (deg < 0) deg = 0;
    if (deg > SEISMIC_SERVO_MAX_DEG) deg = SEISMIC_SERVO_MAX_DEG;
    __u32 value = (__u32)deg;
    return ioctl(device_fd, SEISMIC_IOC_SET_SERVO, &value);
}

int seismic_set_alarm(int on)
{
    if (require_device() < 0) return -1;
    __u32 value = on != 0;
    return ioctl(device_fd, SEISMIC_IOC_SET_ALARM, &value);
}

int seismic_get_status(seismic_status_t *out)
{
    if (require_device() < 0) return -1;
    if (!out) {
        errno = EINVAL;
        return -1;
    }
    struct seismic_info info;
    if (ioctl(device_fd, SEISMIC_IOC_GET_INFO, &info) < 0) return -1;
    out->rate_hz = info.rate_hz;
    out->simulated = info.source == SEISMIC_SRC_SIMULATED;
    out->samples_total = info.samples_total;
    out->samples_dropped = info.samples_dropped;
    return 0;
}

void seismic_close(void)
{
    if (device_fd < 0) return;
    /* release() del driver apaga la alarma y devuelve el servo a 180 GRADOS. */
    close(device_fd);
    device_fd = -1;
}
