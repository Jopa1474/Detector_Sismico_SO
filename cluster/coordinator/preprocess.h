/*
 * preprocess.h — Calibración inicial y filtro pasabanda de las muestras.
 * Responsable: Persona B.
 *
 * preprocess_sample():
 *   1  = muestra calibrada y filtrada disponible en out.
 *   0  = muestra consumida durante la calibración inicial (ignorar out).
 *  -1  = argumentos inválidos.
 */
#ifndef SEISMIC_PREPROCESS_H
#define SEISMIC_PREPROCESS_H

#include "common.h"

/* Reinicia la calibración y el estado de los filtros para una nueva sesión. */
void preprocess_init(void);

/*
 * Consume una muestra en g.
 * Las primeras 300 muestras se usan para obtener el offset por eje y verificar
 * estabilidad. A partir de la siguiente muestra, entrega señal filtrada.
 */
int preprocess_sample(const sample_t *in, sample_t *out);

#endif
