
#ifndef SEISMIC_INTERNAL_H
#define SEISMIC_INTERNAL_H

#include "../include/seismic_ioctl.h"

#define FIFO_SIZE 256

/* Agregar una muestra al buffer del driver. */
void seismic_push_sample(struct seismic_sample *sample);

/* Funciones del simulador. */
void seismic_sim_start(void);
void seismic_sim_stop(void);

#endif
