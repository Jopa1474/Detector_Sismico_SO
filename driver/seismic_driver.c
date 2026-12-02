#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/uaccess.h>
#include <linux/wait.h>
#include <linux/spinlock.h>
#include <linux/mutex.h>
#include <linux/compat.h>
#include <linux/jiffies.h>

#include "seismic_internal.h"

// Seleccionar la fuente de datos al cargar el modulo
static bool simulate = false;

// Permitir seleccionar el modo de funcionamiento desde insmod
// 0444 indica que el parametro es de solo lectura
module_param(simulate, bool, 0444);
MODULE_PARM_DESC(simulate, "1: simulador, 0: Arduino USB");

// Buffer circular para las muestras de aceleracion
static struct seismic_sample fifo[FIFO_SIZE];

// head: posicion donde se guarda la siguiente muestra
// tail: posicion de la muestra mas antigua
// fifo_count: cantidad de muestras guardadas
static unsigned int head, tail, fifo_count;

// Contadores de muestras recibidas y descartadas
static __u64 samples_total;
static __u64 samples_dropped;

// Estado actual de los actuadores
static unsigned int servo_deg;
static unsigned int alarm_on;

// Indica si algun proceso tiene abierto el dispositivo
static bool device_opened;

// Indica si el Arduino esta conectado
static bool hardware_connected;

// Indica si se perdio la conexion durante una sesion
static bool session_dead;

// Proteger el buffer circular y el estado de la conexion
static DEFINE_SPINLOCK(fifo_lock);

// Evitar que varios procesos controlen los actuadores al mismo tiempo
static DEFINE_MUTEX(control_lock);

// Cola de espera para los procesos que necesitan leer muestras
static DECLARE_WAIT_QUEUE_HEAD(read_queue);


//////// BUFFER CIRCULAR //////////

// Inserta una muestra en el buffer circular
void seismic_push_sample(struct seismic_sample *sample){

    // Guardar el estado de las interrupciones
    unsigned long flags;

    // Bloquear el acceso al buffer y desactivar interrupciones locales
    spin_lock_irqsave(&fifo_lock, flags);

    // Ignorar los datos si no esta conectado el Arduino
    // En modo simulacion no se necesita una conexion
    if (!device_opened || session_dead ||
        (!simulate && !hardware_connected)) {
        spin_unlock_irqrestore(&fifo_lock, flags);
        return;
    }

    // Si el buffer esta lleno, eliminar la muestra mas vieja
    if (fifo_count == FIFO_SIZE) {

        // Avanzar tail de forma circular
        tail = (tail + 1) % FIFO_SIZE;

        fifo_count--;
        samples_dropped++;

        // Marcar la siguiente muestra para indicar que hubo una perdida
        fifo[tail].flags |= SEISMIC_SF_OVERRUN;
    }

    // Guardar la muestra nueva en la posicion head
    fifo[head] = *sample;

    // Avanzar head y volver al inicio si llega al final
    head = (head + 1) % FIFO_SIZE;

    fifo_count++;

    // Aumentar el contador total de muestras recibidas
    samples_total++;

    // Liberar el buffer y restaurar las interrupciones
    spin_unlock_irqrestore(&fifo_lock, flags);

    // Despertar a los procesos que estan esperando datos
    wake_up_interruptible(&read_queue);
}


// Extrae una muestra del buffer circular
static int get_sample(struct seismic_sample *sample) {

    unsigned long flags;
    spin_lock_irqsave(&fifo_lock, flags);

    // Si se perdio la conexion, devolver un error
    if (session_dead) {
        spin_unlock_irqrestore(&fifo_lock, flags);
        return -ENODEV;
    }

    // Si el buffer esta vacio, indicar que no hay muestras
    if (fifo_count == 0) {
        spin_unlock_irqrestore(&fifo_lock, flags);
        return 0;
    }

    // Copiar la muestra mas antigua
    *sample = fifo[tail];

    // Avanzar tail para retirar la muestra del buffer
    tail = (tail + 1) % FIFO_SIZE;
    fifo_count--;

    spin_unlock_irqrestore(&fifo_lock, flags);

    // Indicar que se obtuvo una muestra correctamente
    return 1;
}


// Vaciar el buffer circular
static void flush_fifo(void){

    unsigned long flags;
    spin_lock_irqsave(&fifo_lock, flags);

    // Reiniciar las posiciones y la cantidad de muestras
    // No es necesario borrar los datos de la memoria
    head = 0;
    tail = 0;
    fifo_count = 0;

    spin_unlock_irqrestore(&fifo_lock, flags);
}


// Actualizar el estado de la conexion USB
// Se llama desde el driver USB al conectar o desconectar el Arduino
int seismic_usb_state(bool connected){

    unsigned long flags;
    spin_lock_irqsave(&fifo_lock, flags);

    // Evitar reconectar sobre una sesion anterior que perdio la conexion
    // El proceso debe cerrar el dispositivo antes de volver a conectarlo
    if (connected && device_opened && session_dead) {
        spin_unlock_irqrestore(&fifo_lock, flags);
        return -EBUSY;
    }

    // Actualizar el estado del Arduino
    hardware_connected = connected;

    // Descartar las muestras de la conexion anterior
    head = 0;
    tail = 0;
    fifo_count = 0;

    // Si el Arduino se desconecta mientras se esta utilizando,
    // marcar la sesion como terminada
    if (!connected && device_opened)
        session_dead = true;

    spin_unlock_irqrestore(&fifo_lock, flags);

    // Despertar a los procesos para que revisen el nuevo estado
    wake_up_interruptible(&read_queue);

    return 0;
}


// Comprobar si hay una sesion activa
bool seismic_session_active(void){

    // READ_ONCE evita que el compilador reutilice valores anteriores
    // de estas variables que pueden cambiar desde otros hilos
    return READ_ONCE(device_opened) && !READ_ONCE(session_dead);
}


//////// CONTROL DE LOS ACTUADORES /////////

// Cambiar la posicion del servo
static int set_servo(unsigned int deg){

    int ret = 0;

    // Bloquear el control de los actuadores
    mutex_lock(&control_lock);

    // Enviar el comando S al Arduino con el angulo del servo
    // En simulacion no se envia ningun comando
    if (!simulate)
        ret = seismic_usb_send('S', (u8)deg);

    // Actualizar el estado solamente si no hubo errores
    if (ret == 0) {

        // Mostrar un mensaje solamente si cambio el angulo
        if (servo_deg != deg) {
            servo_deg = deg;
            pr_info("seismic: servo en %u grados\n", deg);
        }
    }

    // Permitir que se vuelvan a controlar los actuadores
    mutex_unlock(&control_lock);

    return ret;
}


// Encender o apagar la alarma
static int set_alarm(unsigned int on){

    int ret = 0;

    // Convertir cualquier valor diferente de cero en 1
    on = on ? 1 : 0;

    mutex_lock(&control_lock);

    // Enviar el comando A al Arduino
    // 1 enciende la alarma y 0 la apaga
    if (!simulate)
        ret = seismic_usb_send('A', (u8)on);

    // Actualizar el estado si el comando fue exitoso
    if (ret == 0) {

        // Mostrar un mensaje solamente si cambio el estado
        if (alarm_on != on) {
            alarm_on = on;
            pr_info("seismic: alarma %s\n", on ? "encendida" : "apagada");
        }
    }

    mutex_unlock(&control_lock);

    return ret;
}


//////// OPEN ////////

// Se ejecuta cuando un proceso abre /dev/seismic0
static int seismic_open(struct inode *inode, struct file *file){

    unsigned long flags;
    spin_lock_irqsave(&fifo_lock, flags);

    // Solo un proceso puede abrir el dispositivo
    if (device_opened) {
        spin_unlock_irqrestore(&fifo_lock, flags);
        return -EBUSY;
    }

    // Si se utiliza hardware real, comprobar que este conectado
    if (!simulate && !hardware_connected) {
        spin_unlock_irqrestore(&fifo_lock, flags);
        return -ENODEV;
    }

    // Marcar el dispositivo como abierto
    device_opened = true;

    // Iniciar una nueva sesion
    session_dead = false;

    // Eliminar muestras antiguas al abrir el dispositivo
    head = 0;
    tail = 0;
    fifo_count = 0;

    samples_total = 0;
    samples_dropped = 0;

    spin_unlock_irqrestore(&fifo_lock, flags);

    pr_info("seismic: dispositivo abierto\n");

    return 0;
}


//////// READ /////////

// Se ejecuta cuando un proceso realiza un read sobre /dev/seismic0
static ssize_t seismic_read(struct file *file, char __user *buf, size_t count, loff_t *offset){

    // Variable temporal para guardar cada muestra
    struct seismic_sample sample;

    // Cantidad maxima de muestras que se pueden leer
    size_t max_samples;

    // Cantidad de muestras copiadas al proceso
    size_t copied = 0;

    int result;

    // Solo se permiten muestras completas
    // El buffer del usuario debe tener espacio para al menos una muestra
    if (count < sizeof(struct seismic_sample))
        return -EINVAL;

    // Calcular cuantas muestras caben en el buffer del usuario
    max_samples = count / sizeof(struct seismic_sample);

    // Limitar la lectura a la capacidad del buffer circular
    if (max_samples > FIFO_SIZE)
        max_samples = FIFO_SIZE;

    // Leer muestras hasta alcanzar la cantidad solicitada
    while (copied < max_samples) {

        // Intentar extraer una muestra del buffer circular
        result = get_sample(&sample);

        // Si el Arduino se desconecto, se recibe un error
        if (result < 0) {

            // Si ya se copiaron muestras, devolverlas
            if (copied > 0)
                break;

            return result;
        }

        // Si no hay muestras disponibles
        if (result == 0) {

            // Si ya se copiaron muestras, no esperar por mas
            if (copied > 0) break;

            // Si la lectura es no bloqueante, devolver un error
            // El usuario puede intentar leer nuevamente despues
            if (file->f_flags & O_NONBLOCK) return -EAGAIN;

            if (simulate) {

                // Dormir el proceso hasta que llegue una muestra
                // De esta forma no se desperdicia CPU esperando
                result = wait_event_interruptible(
                    read_queue,
                    READ_ONCE(fifo_count) > 0
                );

                // Si una señal interrumpe la espera, devolver el error
                if (result < 0)
                    return result;

            } else {

                // En modo hardware esperar hasta que:
                // Llegue una muestra, se pierda la conexion
                // o pasen 3 segundos sin recibir datos
                result = wait_event_interruptible_timeout(
                    read_queue,
                    READ_ONCE(fifo_count) > 0 || READ_ONCE(session_dead),
                    msecs_to_jiffies(3000)
                );

                // Si una señal interrumpe la espera
                if (result < 0)
                    return result;

                // Si pasaron los 3 segundos sin recibir datos
                if (result == 0)
                    return -ETIMEDOUT;
            }

            // Volver a intentar obtener una muestra
            continue;
        }

        // Copiar la muestra desde el kernel al espacio de usuario
        // La posicion depende de cuantas muestras ya se copiaron
        if (copy_to_user(
                buf + copied * sizeof(sample),
                &sample,
                sizeof(sample))) {

            // Si falla la copia, devolver los bytes copiados anteriormente
            if (copied > 0)
                return copied * sizeof(sample);

            // Si no se pudo copiar ninguna muestra
            return -EFAULT;
        }

        // Aumentar la cantidad de muestras copiadas
        copied++;
    }

    // read debe devolver la cantidad de bytes leidos, no de muestras
    return copied * sizeof(struct seismic_sample);
}


/////////// IOCTL ///////////

// Recibir comandos de control desde el espacio de usuario
static long seismic_ioctl(struct file *file, unsigned int cmd, unsigned long arg){

    // Valor recibido desde el usuario
    __u32 value;

    // Estructura para devolver informacion del driver
    struct seismic_info info = {0};

    unsigned long flags;

    // Seleccionar la operacion segun el comando recibido
    switch (cmd) {

    // Cambiar la posicion del servo
    case SEISMIC_IOC_SET_SERVO:

        // No permitir comandos si se perdio la conexion
        if (READ_ONCE(session_dead))
            return -ENODEV;

        // Copiar el angulo desde el espacio de usuario al kernel
        if (copy_from_user(&value, (void __user *)arg, sizeof(value)))
            return -EFAULT;

        // Comprobar que el angulo no supere el limite permitido
        if (value > SEISMIC_SERVO_MAX_DEG)
            return -EINVAL;

        // Cambiar la posicion del servo
        return set_servo(value);


    // Encender o apagar la alarma
    case SEISMIC_IOC_SET_ALARM:

        // Comprobar que la sesion siga activa
        if (READ_ONCE(session_dead))
            return -ENODEV;

        // Obtener el valor enviado por el usuario
        if (copy_from_user(&value, (void __user *)arg, sizeof(value)))
            return -EFAULT;

        return set_alarm(value);


    // Obtener informacion y estadisticas del driver
    case SEISMIC_IOC_GET_INFO:

        // Frecuencia de muestreo
        info.rate_hz = SEISMIC_RATE_HZ;

        // Factor para convertir la aceleracion a unidades g
        info.lsb_per_g = SEISMIC_ACCEL_LSB_PER_G;

        // Capacidad maxima del buffer circular
        info.fifo_capacity = FIFO_SIZE;

        // Indicar si los datos vienen del simulador o del Arduino
        info.source = simulate ? SEISMIC_SRC_SIMULATED : SEISMIC_SRC_HARDWARE;

        // Bloquear el acceso mientras se consultan los contadores
        spin_lock_irqsave(&fifo_lock, flags);

        // Obtener las estadisticas de las muestras
        info.samples_total = samples_total;
        info.samples_dropped = samples_dropped;

        spin_unlock_irqrestore(&fifo_lock, flags);

        // Copiar la informacion al espacio de usuario
        if (copy_to_user((void __user *)arg, &info, sizeof(info)))
            return -EFAULT;

        return 0;


    // Vaciar el buffer circular
    case SEISMIC_IOC_FLUSH:

        flush_fifo();

        return 0;


    // Si el comando no existe, devolver un error
    default:
        return -ENOTTY;
    }
}


//////// RELEASE ////////

// Se ejecuta cuando el proceso libera el dispositivo
static int seismic_release(
    struct inode *inode,
    struct file *file)
{

    unsigned long flags;

    // Siempre intentar dejar los actuadores en reposo
    // Apagar la alarma
    if (set_alarm(0) < 0)
        pr_warn("seismic: no se pudo apagar la alarma\n");

    // Regresar el servo a 0 grados
    if (set_servo(180) < 0)
        pr_warn("seismic: no se pudo reiniciar el servo\n");

    spin_lock_irqsave(&fifo_lock, flags);

    // Permitir que otro proceso pueda abrir el dispositivo
    device_opened = false;

    // Eliminar el estado de error de la sesion anterior
    session_dead = false;

    spin_unlock_irqrestore(&fifo_lock, flags);

    pr_info("seismic: dispositivo cerrado\n");

    return 0;
}


/////// REGISTRO DEL DISPOSITIVO /////////

// Asociar las operaciones del dispositivo con las funciones del driver
static const struct file_operations seismic_fops = {

    // Indicar que las funciones pertenecen a este modulo
    .owner = THIS_MODULE,

    // Funcion para abrir el dispositivo
    .open = seismic_open,

    // Funcion para leer muestras
    .read = seismic_read,

    // Funcion para recibir comandos de control
    .unlocked_ioctl = seismic_ioctl,

    // Funcion para liberar el dispositivo
    .release = seismic_release,

// Permitir comandos ioctl desde aplicaciones de 32 bits
#ifdef CONFIG_COMPAT
    .compat_ioctl = compat_ptr_ioctl,
#endif
};


// Informacion del dispositivo que se registrara en Linux
static struct miscdevice seismic_device = {

    // Linux asigna automaticamente el numero menor del dispositivo
    .minor = MISC_DYNAMIC_MINOR,

    // Nombre del dispositivo en /dev
    .name = "seismic0",

    // Operaciones disponibles para el dispositivo
    .fops = &seismic_fops,

    // Permisos de lectura y escritura solo para el propietario
    .mode = 0600
};


/////// INICIALIZACION Y LIMPIEZA DEL MODULO ////////

// Se ejecuta cuando se carga el modulo con insmod
static int __init seismic_init(void){

    int result;

    // Inicializar el buffer circular
    head = 0;
    tail = 0;
    fifo_count = 0;

    // Reiniciar los contadores de muestras
    samples_total = 0;
    samples_dropped = 0;

    // Inicializar el estado de los actuadores
    servo_deg = 180;
    alarm_on = 0;

    // Inicializar el estado de la conexion y la sesion
    device_opened = false;
    hardware_connected = false;
    session_dead = false;

    // Iniciar la fuente de datos seleccionada
    if (simulate) {

        // Iniciar el generador de muestras simuladas
        seismic_sim_start();

    } else {

        // Registrar el driver USB del Arduino
        result = seismic_usb_start();

        // Si falla el registro, cancelar la carga del modulo
        if (result < 0)
            return result;
    }

    // Registrar el dispositivo /dev/seismic0
    result = misc_register(&seismic_device);

    // Si falla el registro, detener la fuente de datos
    if (result != 0) {

        if (simulate)
            seismic_sim_stop();
        else
            seismic_usb_stop();

        return result;
    }

    // Mostrar mensajes de inicializacion en el log del kernel
    pr_info("seismic: modulo cargado\n");
    pr_info("seismic: /dev/seismic0 creado\n");

    // Mostrar el modo de funcionamiento seleccionado
    if (simulate)
        pr_info("seismic: fuente simulada a 100 Hz\n");
    else
        pr_info("seismic: modo hardware USB\n");

    return 0;
}


///////// ELIMINACION DEL MODULO ///////////

// Se ejecuta cuando se elimina el modulo con rmmod
static void __exit seismic_exit(void){

    // Eliminar /dev/seismic0 del sistema
    misc_deregister(&seismic_device);

    if (simulate) {

        // Detener la generacion de muestras simuladas
        seismic_sim_stop();

        // Reiniciar el estado de los actuadores
        set_alarm(0);
        set_servo(180);

    } else {

        // Dejar los actuadores en reposo antes de cerrar la conexion
        set_alarm(0);
        set_servo(180);

        // Eliminar el driver USB y liberar sus recursos
        seismic_usb_stop();
    }

    pr_info("seismic: modulo descargado\n");
}


// Indicar la funcion que se ejecuta al cargar el modulo
module_init(seismic_init);

// Indicar la funcion que se ejecuta al eliminar el modulo
module_exit(seismic_exit);

// Informacion general del modulo
MODULE_LICENSE("GPL");
MODULE_AUTHOR("Grupo Detector Sismico");
MODULE_DESCRIPTION("Driver del detector sismico USB");
MODULE_VERSION("2.0");