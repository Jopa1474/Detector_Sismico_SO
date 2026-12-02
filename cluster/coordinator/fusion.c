/*
 * fusion.c — Combina los resultados de los 3 nodos.
 * Responsable: Persona A.
 *
 * RMS_REF y umbrales son valores iniciales experimentales; deben ajustarse con
 * registros reales del MPU después de validar el preprocesamiento.
 */
#include "fusion.h"

#define RMS_REF        0.05f
#define ALARM_ON_IAV   40.0f
#define ALARM_OFF_IAV  25.0f
#define PERSIST        2

static int alarm_state, on_count, off_count;

const char *level_name(level_t l)
{
    static const char *n[] = {
        "NORMAL", "BAJA", "MODERADA", "ELEVADA", "MUY_ELEVADA"
    };
    return (l >= LVL_NORMAL && l <= LVL_MUY_ELEVADA) ? n[l] : "?";
}

void fusion_init(void)
{
    alarm_state = 0;
    on_count = 0;
    off_count = 0;
}

void fusion_update(const res_stalta_t *a, const res_fft_t *f,
                   const res_stats_t *s, fusion_out_t *out)
{
    (void)f; /* Pendiente decidir si f_dom / energía por bandas ponderan el IAV. */

    float iav = 100.0f * s->rms / RMS_REF;
    if (iav < 0.0f)   iav = 0.0f;
    if (iav > 100.0f) iav = 100.0f;
    out->iav = iav;

    /* Cinco niveles de actividad, en intervalos de 20 puntos de IAV. */
    int lvl = (int)(iav / 20.0f);
    if (lvl > LVL_MUY_ELEVADA)
        lvl = LVL_MUY_ELEVADA;
    out->level = (level_t)lvl;

    /* Alarma con persistencia e histéresis. */
    if (!alarm_state) {
        on_count = (a->trigger && iav >= ALARM_ON_IAV) ? on_count + 1 : 0;
        if (on_count >= PERSIST) {
            alarm_state = 1;
            off_count = 0;
        }
    } else {
        off_count = (iav < ALARM_OFF_IAV) ? off_count + 1 : 0;
        if (off_count >= PERSIST) {
            alarm_state = 0;
            on_count = 0;
        }
    }
    out->alarm = alarm_state;

    /* Escala mecánica del proyecto: 180, 135, 90, 45 y 0 grados. */
    out->servo_deg = 180 - ((int)out->level * 45);
}
