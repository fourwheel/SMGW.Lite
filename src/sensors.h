#pragma once
#include <OneWire.h>
#include <DallasTemperature.h>
#include "meter_value.h"

extern DallasTemperature Temp_sensors;
extern unsigned long     last_temperature;
extern bool              read_temperature;

// myStrom read runs in its own task (1.5.3); the store drives it through these.
void mystromTask(void *pvParameters);
bool myStrom_resultReady();            // true once the task resolved the current request
void myStrom_requestRead();            // ask the task for a fresh read (store trigger)
void myStrom_applyResult(MeterValue &v); // copy the resolved solar/temperature into v
void myStrom_resetResult();            // consume the result after a committed store
// Status for the web UI: 0 = not requested yet, 1 = last request ok,
// 2 = last request failed. Retried once per store (TAF14/TAF7 cadence) via mystromTask,
// not on a fixed delay.
int      myStrom_state();
uint32_t myStrom_ago_min(); // minutes since the last request result
int      myStrom_power();   // W, from the last successful request
void handle_temperature();
