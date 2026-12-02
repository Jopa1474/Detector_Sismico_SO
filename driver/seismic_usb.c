// Driver propio para el CH340G
#include <linux/module.h>
#include <linux/usb.h>
#include <linux/slab.h>
#include <linux/kthread.h>
#include <linux/mutex.h>
#include <linux/delay.h>
#include <linux/ktime.h>
#include <linux/jiffies.h>
#include <linux/string.h>

#include "seismic_internal.h"

// Identificadores del chip CH340G
#define VENDOR_ID  0x1a86
#define PRODUCT_ID 0x7523

// Tamaño de los paquetes de datos y comandos
#define SAMPLE_SIZE 10
#define COMMAND_SIZE 5

#define USB_TIMEOUT 100

// Líneas de control del CH340G (registro de modem, request 0xA4).
// El chip las recibe INVERTIDAS: se envía ~(bits activos).
#define CH340_DTR (1 << 5)
#define CH340_RTS (1 << 6)

// Información del dispositivo conectado
struct seismic_usb_device {

    // Referencia al dispositivo USB
    struct usb_device *udev;

    // Hilo que recibe los datos del Arduino
    struct task_struct *thread;

    // Endpoints para recibir y enviar datos
    int ep_in, ep_out;

    // Tamaño del buffer de recepción
    int rx_size;
    u8 *rx;

    // Indica si el Arduino está conectado
    bool connected;

    // Buffer para reconstruir un paquete de 10 bytes
    u8 packet[SAMPLE_SIZE];

    // Cantidad de bytes recibidos del paquete actual
    int pos;

    // Número de secuencia de la última muestra
    u8 last_seq;

    // Indica si ya se recibió alguna muestra
    bool has_seq;
};

// Solo se permite un dispositivo conectado
static struct seismic_usb_device *device;

// Evita que varias partes accedan al USB al mismo tiempo
static DEFINE_MUTEX(usb_lock);


// Enviar una orden de configuración al CH340G
static int control_out(struct usb_device *udev, u8 request, u16 value, u16 index){

    // Enviar un mensaje de control por el endpoint 0
    return usb_control_msg(udev, usb_sndctrlpipe(udev, 0),
        request,
        USB_TYPE_VENDOR | USB_RECIP_DEVICE | USB_DIR_OUT,
        value, index, NULL, 0, 1000);
}


// Configurar el puerto serial CH340G a 115200 baudios, 8N1.
static int configure_ch340(struct usb_device *udev)
{
    u8 version[2] = {0};
    int ret;
    u16 baud = 0xCC03;

    /* 1. Consultar version del chip. */
    ret = usb_control_msg_recv(
        udev, 0, 0x5F,
        USB_TYPE_VENDOR | USB_RECIP_DEVICE | USB_DIR_IN,
        0, 0, version, sizeof(version),
        1000, GFP_KERNEL
    );

    if (ret < 0)
        return ret;

    pr_info("seismic_usb: version CH340G: 0x%02X\n",
            version[0]);

    /* 2. Inicializar puerto serial. */
    ret = control_out(udev, 0xA1, 0, 0);

    if (ret < 0)
        return ret;

    /* 3. Preparar divisor para 115200 baudios. */
    if (version[0] > 0x27)
        baud |= 0x0080;

    ret = control_out(udev, 0x9A, 0x1312, baud);

    if (ret < 0)
        return ret;

    /* 4. Configurar 8N1: RX habilitado, TX habilitado y 8 bits. */
    if (version[0] >= 0x30) {
        ret = control_out(udev, 0x9A, 0x2518, 0x00C3);

        if (ret < 0)
            return ret;
    }

    /*
     * 5. Activar DTR y RTS, igual que hace el driver oficial ch341 al abrir
     *    el puerto (por eso con ch341 + Python sí llegaban datos).
     *
     *    En el Arduino UNO, DTR va por un capacitor de 100 nF al pin RESET:
     *    este flanco reinicia el ATmega328P, igual que al abrir el Monitor
     *    Serie. Así el firmware arranca de nuevo con el MPU ya energizado.
     *    El Arduino tarda ~1-2 s (bootloader + setup) en empezar a enviar;
     *    receive_byte() descarta lo que no sea un paquete válido.
     */
    ret = control_out(udev, 0xA4, (u16)~(CH340_DTR | CH340_RTS), 0);

    if (ret < 0)
        return ret;

    /*
     * 6. Desactivar control de flujo RTS/CTS.
     * Registro FLOW_CTL = 0x27, valor = 0. El driver oficial ch341 hace la
     * misma escritura en ch341_set_flow_control() al abrir el puerto.
     */
    ret = control_out(udev, 0x9A, 0x2727, 0);

    if (ret < 0) {
        pr_err("seismic_usb: error desactivando flow control: %d\n",
               ret);
        return ret;
    }

    pr_info(
        "seismic_usb: CH340G configurado: 115200 baudios, 8N1, sin flow control\n"
    );

    return 0;
}


// Convertir dos bytes en un entero de 16 bits con signo
static s16 read_int16(const u8 *p){

    // El primer byte es la parte baja y el segundo la alta
    return (s16)(p[0] | (p[1] << 8));
}


// Recibir bytes y reconstruir paquetes completos
static bool receive_byte(struct seismic_usb_device *dev, u8 byte){

    // Estructura donde se guardará la muestra
    struct seismic_sample sample = {0};

    // Apuntar al buffer del paquete actual
    u8 *p = dev->packet;

    u8 checksum = 0;
    int i;

    // Guardar el nuevo byte y avanzar la posición
    p[dev->pos++] = byte;

    // Esperar hasta tener los 10 bytes del paquete
    if (dev->pos < SAMPLE_SIZE)
        return false;

    // Calcular el checksum usando XOR
    for (i = 2; i < 9; i++)
        checksum ^= p[i];

    // Revisar que el paquete tenga la cabecera correcta
    // y que el checksum coincida
    if (p[0] != 0xA5 || p[1] != 0x5A || checksum != p[9]) {

        pr_warn_ratelimited(
            "seismic_usb: paquete invalido: cabecera=%02X %02X, checksum recibido=%02X, esperado=%02X\n",
            p[0], p[1], p[9], checksum
        );

        // Si el paquete es incorrecto, descartar el primer byte
        // y mover los demás una posición hacia la izquierda
        memmove(p, p + 1, SAMPLE_SIZE - 1);

        // Quedan 9 bytes guardados para intentar nuevamente
        dev->pos = SAMPLE_SIZE - 1;

        return false;
    }

    // Guardar el tiempo en que se recibió la muestra
    sample.t_ns = ktime_get_ns();

    // Extraer los valores de aceleración de cada eje
    // Cada eje utiliza dos bytes
    sample.ax = read_int16(&p[3]);
    sample.ay = read_int16(&p[5]);
    sample.az = read_int16(&p[7]);

    // Revisar si se perdió alguna muestra
    // El número de secuencia debería aumentar de uno en uno
    if (dev->has_seq && p[2] != (u8)(dev->last_seq + 1))
        sample.flags |= SEISMIC_SF_OVERRUN;

    // Guardar el número de secuencia actual
    dev->last_seq = p[2];

    // Marcar que ya se recibió al menos una muestra
    dev->has_seq = true;

    // Reiniciar la posición para recibir el siguiente paquete
    dev->pos = 0;

    // Enviar la muestra al módulo principal
    seismic_push_sample(&sample);

    // Indicar que se recibió una muestra válida
    return true;
}


// Enviar un comando al Arduino
int seismic_usb_send(u8 command, u8 value){

    u8 *packet;
    int ret, actual = 0;

    // Reservar memoria para los 5 bytes del comando
    packet = kmalloc(5, GFP_KERNEL);

    if (!packet)
        return -ENOMEM;

    // Construir el paquete que se envía al Arduino
    packet[0] = 0x5A;             // Primer byte de cabecera
    packet[1] = 0xA5;             // Segundo byte de cabecera
    packet[2] = command;          // Comando que se quiere enviar
    packet[3] = value;            // Valor asociado al comando
    packet[4] = command ^ value;  // Checksum del comando

    // Bloquear el acceso mientras se utiliza el dispositivo
    mutex_lock(&usb_lock);

    // Comprobar que el Arduino siga conectado
    if (!device || !device->connected) {

        ret = -ENODEV;

    } else {

        // Enviar los 5 bytes por el endpoint de salida
        ret = usb_bulk_msg(device->udev,
            usb_sndbulkpipe(device->udev, device->ep_out),
            packet, 5, &actual, 200);

        // Comprobar que se enviaron todos los bytes
        if (ret == 0 && actual != 5)
            ret = -EIO;
    }

    // Permitir que otras partes vuelvan a utilizar el USB
    mutex_unlock(&usb_lock);

    // Liberar la memoria utilizada por el paquete
    kfree(packet);

    // Devolver el resultado del envío
    return ret;
}


// Hilo que recibe datos continuamente

static int usb_reader(void *arg)
{
    struct seismic_usb_device *dev = arg;

    unsigned long next_heartbeat = jiffies;
    unsigned long last_sample = jiffies;
    unsigned long next_report = jiffies + HZ;

    unsigned int bytes_window = 0;
    unsigned int packets_window = 0;

    int actual, ret, i;

    while (!kthread_should_stop()) {

        actual = 0;

        ret = usb_bulk_msg(
            dev->udev,
            usb_rcvbulkpipe(dev->udev, dev->ep_in),
            dev->rx,
            dev->rx_size,
            &actual,
            100
        );

        if (ret == 0 || ret == -ETIMEDOUT) {

            if (actual > 0)
                bytes_window += actual;

            for (i = 0; i < actual; i++) {

                if (receive_byte(dev, dev->rx[i])) {
                    last_sample = jiffies;
                    packets_window++;
                }
            }

        } else {

            pr_err_ratelimited(
                "seismic_usb: error en lectura USB: ret=%d, actual=%d, endpoint=0x%02X\n",
                ret, actual, dev->ep_in
            );

            dev->pos = 0;
            msleep(100);
        }

        /*
         * Heartbeat cada 500 ms durante una sesion activa.
         */
        if (seismic_session_active() &&
            dev->has_seq &&
            time_before(jiffies, last_sample + HZ) &&
            time_after_eq(jiffies, next_heartbeat)) {

            ret = seismic_usb_send('H', 0);

            if (ret < 0) {
                pr_warn_ratelimited(
                    "seismic_usb: error enviando heartbeat: %d\n",
                    ret
                );
            }

            next_heartbeat = jiffies + msecs_to_jiffies(500);
        }

        /*
         * Estadisticas temporales de recepcion.
         */
        if (time_after_eq(jiffies, next_report)) {

            pr_info(
                "seismic_usb: RX: %u bytes/s, %u paquetes validos/s, "
                "has_seq=%d, pos=%d, rx_size=%d\n",
                bytes_window,
                packets_window,
                dev->has_seq,
                dev->pos,
                dev->rx_size
            );

            bytes_window = 0;
            packets_window = 0;

            next_report = jiffies + HZ;
        }
    }

    return 0;
}


// Conexión del Arduino
// Esta función se ejecuta cuando Linux detecta el dispositivo USB
static int seismic_usb_probe(struct usb_interface *interface,
                             const struct usb_device_id *id){

    struct seismic_usb_device *dev;

    // Endpoints de entrada y salida del dispositivo
    struct usb_endpoint_descriptor *in, *out;

    int ret;

    // Bloquear el acceso mientras se configura el dispositivo
    mutex_lock(&usb_lock);

    // No permitir conectar otro Arduino si ya hay uno registrado
    if (device) {
        mutex_unlock(&usb_lock);
        return -EBUSY;
    }

    // Reservar memoria para la información del dispositivo
    // kzalloc también inicializa la memoria en cero
    dev = kzalloc(sizeof(*dev), GFP_KERNEL);

    if (!dev) {
        mutex_unlock(&usb_lock);
        return -ENOMEM;
    }

    // Obtener una referencia al dispositivo USB conectado
    dev->udev = usb_get_dev(interface_to_usbdev(interface));

    // Buscar los endpoints para recibir y enviar datos
    ret = usb_find_common_endpoints(interface->cur_altsetting,
                                    &in, &out, NULL, NULL);

    // Si no se encuentran, cancelar la conexión
    if (ret < 0)
        goto error;

    // Guardar los números de los endpoints
    dev->ep_in = usb_endpoint_num(in);
    dev->ep_out = usb_endpoint_num(out);

    // Obtener el tamaño máximo de paquete del endpoint de entrada
    dev->rx_size = usb_endpoint_maxp(in);

    // Comprobar que el tamaño sea válido
    if (dev->rx_size <= 0) {
        ret = -ENODEV;
        goto error;
    }

    pr_info(
        "seismic_usb: endpoints: IN=0x%02X (%u bytes), "
        "OUT=0x%02X (%u bytes)\n",
        in->bEndpointAddress,
        usb_endpoint_maxp(in),
        out->bEndpointAddress,
        usb_endpoint_maxp(out)
    );

    // Reservar memoria para recibir los datos del USB
    dev->rx = kmalloc(dev->rx_size, GFP_KERNEL);

    if (!dev->rx) {
        ret = -ENOMEM;
        goto error;
    }

    // Configurar el CH340G para comunicarse con el Arduino
    ret = configure_ch340(dev->udev);

    if (ret < 0)
        goto error;

    // Avisar al módulo principal que el Arduino está conectado
    ret = seismic_usb_state(true);

    if (ret < 0)
        goto error;

    // Marcar el dispositivo como conectado
    dev->connected = true;

    // Guardar el dispositivo para poder usarlo desde otras funciones
    device = dev;

    // Crear el hilo encargado de recibir los datos continuamente
    dev->thread = kthread_run(usb_reader, dev, "seismic_reader");

    // Comprobar que el hilo se haya creado correctamente
    if (IS_ERR(dev->thread)) {

        ret = PTR_ERR(dev->thread);

        // Quitar el dispositivo registrado
        device = NULL;

        // Avisar al módulo principal que no hay conexión
        seismic_usb_state(false);

        goto error;
    }

    // Asociar la información del dispositivo con la interfaz USB
    // Esto permite recuperarla cuando se desconecte
    usb_set_intfdata(interface, dev);

    // Desbloquear el acceso porque terminó la configuración
    mutex_unlock(&usb_lock);

    pr_info("seismic_usb: Arduino conectado a 115200 baudios\n");

    return 0;

error:
    // Si falla alguna parte de la conexión, liberar los recursos

    // Liberar el buffer de recepción
    kfree(dev->rx);

    // Liberar la referencia al dispositivo USB
    usb_put_dev(dev->udev);

    // Liberar la estructura del dispositivo
    kfree(dev);

    // Desbloquear el acceso
    mutex_unlock(&usb_lock);

    // Devolver el error que ocurrió
    return ret;
}


// Desconexión del Arduino
// Esta función se ejecuta cuando se desconecta el dispositivo USB
static void seismic_usb_disconnect(struct usb_interface *interface){

    // Recuperar la información guardada durante la conexión
    struct seismic_usb_device *dev = usb_get_intfdata(interface);

    // Si no hay dispositivo registrado, no hacer nada
    if (!dev)
        return;

    // Quitar la información asociada a la interfaz USB
    usb_set_intfdata(interface, NULL);

    // Bloquear el acceso mientras se cambia el estado
    mutex_lock(&usb_lock);

    // Marcar que el dispositivo ya no está conectado
    dev->connected = false;

    // Avisar al módulo principal que se perdió la conexión
    seismic_usb_state(false);

    mutex_unlock(&usb_lock);

    // Detener el hilo que estaba recibiendo datos
    // Se debe detener antes de liberar su memoria
    kthread_stop(dev->thread);

    mutex_lock(&usb_lock);

    // Quitar la referencia global al dispositivo
    device = NULL;

    mutex_unlock(&usb_lock);

    // Liberar el buffer de recepción
    kfree(dev->rx);

    // Liberar la referencia al dispositivo USB
    usb_put_dev(dev->udev);

    // Liberar la estructura del dispositivo
    kfree(dev);

    pr_info("seismic_usb: Arduino desconectado\n");
}


// Lista de dispositivos USB que reconoce este driver
static const struct usb_device_id seismic_ids[] = {

    // Identificadores del CH340G
    {USB_DEVICE(VENDOR_ID, PRODUCT_ID)},

    // Marca el final de la lista
    { }
};

// Permitir que Linux reconozca los identificadores del driver
MODULE_DEVICE_TABLE(usb, seismic_ids);


// Estructura que registra el driver USB en Linux
static struct usb_driver seismic_usb_driver = {

    // Nombre del driver
    .name = "seismic_usb",

    // Lista de dispositivos compatibles
    .id_table = seismic_ids,

    // Función que se ejecuta cuando se conecta el Arduino
    .probe = seismic_usb_probe,

    // Función que se ejecuta cuando se desconecta el Arduino
    .disconnect = seismic_usb_disconnect
};


// Registrar el driver USB en el sistema
int seismic_usb_start(void){

    // Linux comenzará a buscar dispositivos compatibles
    return usb_register(&seismic_usb_driver);
}


// Quitar el driver USB del sistema
void seismic_usb_stop(void){

    // Dejar de controlar el dispositivo USB
    usb_deregister(&seismic_usb_driver);
}