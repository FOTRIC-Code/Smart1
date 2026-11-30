#ifndef NET_APP_UNIT_CONVERT_H
#define NET_APP_UNIT_CONVERT_H

#include "net_common/net_enums.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One decimal place for alarm payloads. Non-finite values pass through. */
float unit_round1f(float v);
double unit_round1d(double v);

float temp_kelvin_to_unit(float k, net_enum_temp_unit_t unit);
float temp_unit_to_kelvin(float v, net_enum_temp_unit_t unit);
float temp_kelvin_delta_to_unit(float delta_k, net_enum_temp_unit_t unit);
float temp_unit_delta_to_kelvin(float delta_v, net_enum_temp_unit_t unit);

#ifdef __cplusplus
}
#endif

#endif
