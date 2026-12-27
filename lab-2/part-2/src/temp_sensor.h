#ifndef TEMP_SENSOR_H
#define TEMP_SENSOR_H

#include <stdint.h>

void initTemperatureSensor(void);
unsigned int readTemperature(void);
uint16_t readTemperatureFiltered(void);
int16_t rawToCelsiusX10(uint16_t raw);
int16_t celsiusX10ToUnitX10(int16_t c_x10, uint8_t use_f);
void tempSensorGetCalibration(uint16_t *cal30, uint16_t *cal85, uint8_t *tlv_valid);

#endif /* TEMP_SENSOR_H */
