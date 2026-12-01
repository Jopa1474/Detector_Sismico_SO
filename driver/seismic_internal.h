#ifndef SEISMIC_INTERNAL_H
#define SEISMIC_INTERNAL_H

#include <linux/types.h>

#include "../include/seismic_ioctl.h"

#define FIFO_SIZE 256

/* Buffer del driver. */
void seismic_push_sample(struct seismic_sample *sample);

/* Simulador. */
void seismic_sim_start(void);
void seismic_sim_stop(void);

/* Estado de la conexion USB. */
int seismic_usb_state(bool connected);
bool seismic_session_active(void);

/* Driver USB. */
int seismic_usb_start(void);
void seismic_usb_stop(void);
int seismic_usb_send(u8 command, u8 value);

#endif
