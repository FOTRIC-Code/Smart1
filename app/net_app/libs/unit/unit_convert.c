#include "libs/unit/unit_convert.h"

#include <math.h>

#define KELVIN_OFFSET 273.15f

double unit_round1d(double v)
{
	if (!isfinite(v))
		return v;
	return round(v * 10.0) / 10.0;
}

float unit_round1f(float v)
{
	if (!isfinite(v))
		return v;
	return (float)unit_round1d((double)v);
}

float temp_kelvin_to_unit(float k, net_enum_temp_unit_t unit)
{
	switch (unit) {
	case NET_TEMP_UNIT_CELSIUS:
		return k - KELVIN_OFFSET;
	case NET_TEMP_UNIT_FAHRENHEIT:
		return (k - KELVIN_OFFSET) * 9.0f / 5.0f + 32.0f;
	case NET_TEMP_UNIT_KELVIN:
	default:
		return k;
	}
}

float temp_unit_to_kelvin(float v, net_enum_temp_unit_t unit)
{
	switch (unit) {
	case NET_TEMP_UNIT_CELSIUS:
		return v + KELVIN_OFFSET;
	case NET_TEMP_UNIT_FAHRENHEIT:
		return (v - 32.0f) * 5.0f / 9.0f + KELVIN_OFFSET;
	case NET_TEMP_UNIT_KELVIN:
	default:
		return v;
	}
}

float temp_kelvin_delta_to_unit(float delta_k, net_enum_temp_unit_t unit)
{
	if (unit == NET_TEMP_UNIT_FAHRENHEIT)
		return delta_k * 9.0f / 5.0f;
	return delta_k;
}

float temp_unit_delta_to_kelvin(float delta_v, net_enum_temp_unit_t unit)
{
	if (unit == NET_TEMP_UNIT_FAHRENHEIT)
		return delta_v * 5.0f / 9.0f;
	return delta_v;
}
