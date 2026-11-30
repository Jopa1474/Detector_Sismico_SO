#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/uaccess.h>
#include <linux/wait.h>
#include <linux/spinlock.h>
#include <linux/atomic.h>
#include <linux/mutex.h>
#include <linux/compat.h>


#include "seismic_internal.h"


// Buffer circular para las muestras de aceleración
static struct seismic_sample fifo[FIFO_SIZE];

static unsigned int head, tail, fifo_count;

// Contadores de muestras
static u64 samples_total;
static u64 samples_dropped;

// Para el estado de los actuadores
static unsigned int servo_deg;
static unsigned int alarm_on;

// Evitar que dos procesos abran el dispositivo al mismo tiempo
static atomic_t device_opened = ATOMIC_INIT(0);

static DEFINE_SPINLOCK(fifo_lock);
static DEFINE_MUTEX(control_lock);

static DECLARE_WAIT_QUEUE_HEAD(read_queue);

//////// BUFFER CIRCULAR //////////

// Inserta una muestra en el buffer circular
void seismic_push_sample(struct seismic_sample *sample){
    unsigned long flags;
    spin_lock_irqsave(&fifo_lock, flags);

    // Si esta lleno, eliminar la muestra mas vieja 
    if (fifo_count == FIFO_SIZE) {
        
        tail = (tail + 1) % FIFO_SIZE;
        fifo_count--;
        samples_dropped++;

        // Marcar la siguiente muestra disponible
        fifo[tail].flags |= SEISMIC_SF_OVERRUN;
    }

    // Guardar la muestra nueva
    fifo[head] = *sample;
    head = (head + 1) % FIFO_SIZE;
    fifo_count++;

    samples_total++;

    spin_unlock_irqrestore(&fifo_lock, flags);

    // Despertar al proceso que espera los datos
    wake_up_interruptible(&read_queue);
}

// Extrae una muestra del buffer circular
static int get_sample(struct seismic_sample *sample) {
    unsigned long flags;
    spin_lock_irqsave(&fifo_lock, flags);

    if (fifo_count == 0) {
        spin_unlock_irqrestore(&fifo_lock, flags);
        return 0;
    }

    *sample = fifo[tail];
    tail = (tail + 1) % FIFO_SIZE;
    fifo_count--;   

    spin_unlock_irqrestore(&fifo_lock, flags);
    return 1;
}

static void flush_fifo(void){
    unsigned long flags;
    spin_lock_irqsave(&fifo_lock, flags);

    head = 0;
    tail = 0;
    fifo_count = 0;

    spin_unlock_irqrestore(&fifo_lock, flags);
}

//////// CONTROL DE LOS ACTUADORES /////////

// 
static void set_servo(unsigned int deg){
    mutex_lock(&control_lock);

    if (servo_deg != deg){
        servo_deg = deg;
        pr_info("seismic: servo en un %u grados", deg);
    }

    mutex_unlock(&control_lock);
}

static void set_alarm(unsigned int on){
    mutex_lock(&control_lock);

    on = on ? 1 : 0;

    if (alarm_on != on) {
        alarm_on = on;
        pr_info("seismic: alarma %s\n", on ? "encendida" : "apagada");
    }

    mutex_unlock(&control_lock);
}

////// OPEN ////////
static int seismic_open(struct inode *inode, struct file *file)
{
    if (atomic_cmpxchg(&device_opened, 0, 1) != 0)
        return -EBUSY;

    pr_info("seismic: dispositivo abierto\n");

    return 0;
}

//////// READ /////////
static ssize_t seismic_read(struct file *file, char __user *buf, size_t count, loff_t *offset){
    struct seismic_sample sample;

    size_t max_samples;
    size_t copied = 0;

    int result;

    // Solo se permiten muestras completas
    if (count < sizeof(struct seismic_sample))
        return -EINVAL;
    
    max_samples = count / sizeof(struct seismic_sample);

    if (max_samples > FIFO_SIZE)
        max_samples = FIFO_SIZE;

    while (copied < max_samples) {
        // Intentar obtener una muestra
        if (!get_sample(&sample)){

            // Si ya se copiaron todos los datos, ez
            if (copied > 0)
                break;
            
            if (file->f_flags & O_NONBLOCK)
                return -EAGAIN;
        
            // Esperar hasta que lleguen datos
            result = wait_event_interruptible(read_queue, READ_ONCE(fifo_count) > 0);
            
            if (result != 0)
                return result;

            continue;
        }
    }
}