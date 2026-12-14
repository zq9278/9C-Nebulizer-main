#ifndef SERVICES_HEAT_HEAT_CONTROL_H_
#define SERVICES_HEAT_HEAT_CONTROL_H_

#include <nebulizer/app_types.h>

int heat_control_init(void);
fault_code_t heat_control_step(const telemetry_status_t *status);
fault_code_t heat_control_keep_warm_step(const telemetry_status_t *status);
int heat_control_stop(void);
void heat_control_reset_posture(void);
int heat_control_set_pid(const pid_params_t *pid);
void heat_control_get_pid(pid_params_t *pid);
int heat_control_set_preheat_pid(const pid_params_t *pid);
void heat_control_get_preheat_pid(pid_params_t *pid);
void heat_control_get_default_thermal_map(heat_thermal_map_t *map);
int heat_control_set_thermal_map(const heat_thermal_map_t *map);
void heat_control_get_thermal_map(heat_thermal_map_t *map);
bool heat_control_take_thermal_map_dirty(heat_thermal_map_t *map);
void heat_control_get_diag(heat_control_diag_t *diag);
int heat_control_manual_set(uint16_t output_permille);
int heat_control_manual_stop(void);

#endif /* SERVICES_HEAT_HEAT_CONTROL_H_ */
