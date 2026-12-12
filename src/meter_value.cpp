#include "meter_value.h"
#include "app_globals.h"
#include "log_buffer.h"
#include "debug_log.h"

// ---------------------------------------------------------------------------
// Globals defined here — declared as extern in meter_value.h
// ---------------------------------------------------------------------------
bool     config_temperature_enabled = false;
bool     config_solar_enabled       = false;
bool     config_obis280_enabled     = false;
bool     config_180_enabled         = true;

uint8_t* MeterValueBuffer           = nullptr;
int      Meter_Value_Buffer_Size    = 234;
bool     meter_value_buffer_overflow = false;
bool     meter_value_buffer_full     = false;
// Write indices into the ring buffer. TAF7 and TAF14 fill it from opposite ends:
//
// meter_value_override_i — next slot for override stores (TAF7, also boot
//   snapshot and manual TAF6). Grows upward from index 0 and OVERWRITES
//   whatever is in the slot, including TAF14 entries; on reaching the end it
//   wraps to 0 and sets meter_value_buffer_overflow. TAF7 has priority, so its
//   values are always stored even when the buffer is full.
//
// meter_value_NON_override_i — next slot for TAF14 stores. Grows downward from
//   the last index and NEVER overwrites: if the target slot is not empty, the
//   buffer counts as full (meter_value_buffer_full) and the TAF14 value is
//   dropped (log 1016/1206). The most recent TAF14 entry is therefore at
//   meter_value_NON_override_i + 1.
int      meter_value_override_i      = 0;
int      meter_value_NON_override_i  = 233; // Meter_Value_Buffer_Size - 1

MeterValue LastMeterValue = {};
// The parsers (telegramTask) replace LastMeterValue as a whole; a plain struct
// copy is not atomic on the dual-core ESP32, so readers that need a consistent
// set of fields (store, /showLastMeterValue) copy it under this lock.
static portMUX_TYPE last_meter_value_mux = portMUX_INITIALIZER_UNLOCKED;

void MeterValue_setLast(const MeterValue &v)
{
  portENTER_CRITICAL(&last_meter_value_mux);
  LastMeterValue = v;
  portEXIT_CRITICAL(&last_meter_value_mux);
}

MeterValue MeterValue_getLast()
{
  portENTER_CRITICAL(&last_meter_value_mux);
  MeterValue v = LastMeterValue;
  portEXIT_CRITICAL(&last_meter_value_mux);
  return v;
}
MeterValue PrevMeterValue = {};
// Written by MeterValue_store() (loop()/store task), read field-by-field by the
// telegram parsers (telegramTask, possibly the other core) for the regression
// check (log 1208). Same torn-read risk as LastMeterValue above, same fix.
static portMUX_TYPE prev_meter_value_mux = portMUX_INITIALIZER_UNLOCKED;

void MeterValue_setPrev(const MeterValue &v)
{
  portENTER_CRITICAL(&prev_meter_value_mux);
  PrevMeterValue = v;
  portEXIT_CRITICAL(&prev_meter_value_mux);
}

MeterValue MeterValue_getPrev()
{
  portENTER_CRITICAL(&prev_meter_value_mux);
  MeterValue v = PrevMeterValue;
  portEXIT_CRITICAL(&prev_meter_value_mux);
  return v;
}

int  last_init_buffer_kb = -1;
bool last_init_temp      = false;
bool last_init_solar     = false;
bool last_init_280       = false;
bool last_init_180       = true;

bool         meter_value_buffer_is_auto  = false;

// ---------------------------------------------------------------------------
// Buffer layout
// ---------------------------------------------------------------------------
size_t MeterValue_EntrySize()
{
  size_t s = 4;
  if (config_180_enabled)         s += 4;
  if (config_temperature_enabled) s += 4;
  if (config_solar_enabled)       s += 4;
  if (config_obis280_enabled)     s += 4;
  return s;
}

static inline size_t MeterValue_Offset(int index)
{
  return (size_t)index * MeterValue_EntrySize();
}

String MeterValue_BuildFieldsParam()
{
  // Every value field is optional (1.6.0-t18); the backend stores a missing
  // m180 as NULL ("not measured").
  String fields = "fields=ts";
  if (config_180_enabled)         fields += ",m180";
  if (config_temperature_enabled) fields += ",temp";
  // solar01 = signed, 0.1 Wh. The old token "solar" meant Ws (pre 1.4.7);
  // the backend converts both to Ws.
  if (config_solar_enabled)       fields += ",solar01";
  if (config_obis280_enabled)     fields += ",m280";
  return fields;
}

// ---------------------------------------------------------------------------
// Buffer read / write
// ---------------------------------------------------------------------------
void MeterValue_write(int index, uint32_t ts, uint32_t m180,
                      int32_t temp, uint32_t solar, uint32_t m280)
{
  if (!MeterValueBuffer) return;
  size_t o = MeterValue_Offset(index);
  memcpy(MeterValueBuffer + o, &ts,   4); o += 4;
  if (config_180_enabled)         { memcpy(MeterValueBuffer + o, &m180, 4); o += 4; }
  if (config_temperature_enabled) { memcpy(MeterValueBuffer + o, &temp,  4); o += 4; }
  if (config_solar_enabled)       { memcpy(MeterValueBuffer + o, &solar, 4); o += 4; }
  if (config_obis280_enabled)     { memcpy(MeterValueBuffer + o, &m280,  4); }
}

void MeterValue_read(int index, uint32_t &ts, uint32_t &m180,
                     int32_t &temp, uint32_t &solar, uint32_t &m280)
{
  ts = 0; m180 = 0; temp = 0; solar = 0; m280 = 0;
  if (!MeterValueBuffer) return;
  size_t o = MeterValue_Offset(index);
  memcpy(&ts,   MeterValueBuffer + o, 4); o += 4;
  if (config_180_enabled)         { memcpy(&m180, MeterValueBuffer + o, 4); o += 4; }
  if (config_temperature_enabled) { memcpy(&temp,  MeterValueBuffer + o, 4); o += 4; }
  if (config_solar_enabled)       { memcpy(&solar, MeterValueBuffer + o, 4); o += 4; }
  if (config_obis280_enabled)     { memcpy(&m280,  MeterValueBuffer + o, 4); }
}

bool MeterValue_slot_empty(int index)
{
  uint32_t ts, m180, solar, m280;
  int32_t  temp;
  MeterValue_read(index, ts, m180, temp, solar, m280);
  return (ts == 0 && m180 == 0);
}

void MeterValue_ClearSlot(int index)
{
  if (!MeterValueBuffer) return;
  memset(MeterValueBuffer + MeterValue_Offset(index), 0, MeterValue_EntrySize());
}

// ---------------------------------------------------------------------------
// Slot count / budget
// ---------------------------------------------------------------------------
int MeterValue_slots_from_budget(size_t budgetBytes)
{
  size_t entrySize = MeterValue_EntrySize();
  if (entrySize == 0) return 8;
  int slots = (int)(budgetBytes / entrySize);
  if (slots < 8) slots = 8;
  return slots;
}

int MeterValue_calc_max_slots_for_display()
{
  int configuredKB = atoi(Meter_Value_Buffer_Size_Char);
  size_t budget = (configuredKB > 0)
                  ? (size_t)configuredKB * 1024
                  : BUFFER_REFERENCE_BYTES;
  return MeterValue_slots_from_budget(budget);
}

// ---------------------------------------------------------------------------
// Buffer lifecycle
// ---------------------------------------------------------------------------
void MeterValue_init_Buffer()
{
  // Each field follows only its own setting (1.6.0-t18). Before, thermo_only
  // also forced the temperature into the buffer.
  config_180_enabled         = !thermo_only_object.isChecked();
  config_temperature_enabled = config_temperature_object.isChecked();
  config_solar_enabled       = config_solar_object.isChecked();
  config_obis280_enabled     = config_280_object.isChecked();

  int configuredKB = atoi(Meter_Value_Buffer_Size_Char);
  size_t budget;
  if (configuredKB <= 0) {
    budget                     = BUFFER_REFERENCE_BYTES;
    meter_value_buffer_is_auto = true;
  } else {
    budget                     = (size_t)configuredKB * 1024;
    meter_value_buffer_is_auto = false;
  }

  Meter_Value_Buffer_Size = MeterValue_slots_from_budget(budget);

  // Sema_MeterBuffer also guards every read/write of MeterValueBuffer elsewhere
  // (store, backend upload). Take it here too, so a config save or the
  // /MeterValue_init_Buffer debug route can never delete[] the buffer out from
  // under a store or an in-flight upload that's still reading it (use-after-free).
  // No timeout: Sema_MeterBuffer is held only for bounded operations (a store
  // pass or a network upload), so this call just waits its turn.
  xSemaphoreTake(Sema_MeterBuffer, portMAX_DELAY);

  if (MeterValueBuffer) {
    delete[] MeterValueBuffer;
    MeterValueBuffer = nullptr;
  }

  size_t total = (size_t)Meter_Value_Buffer_Size * MeterValue_EntrySize();
  MeterValueBuffer = new uint8_t[total];
  if (!MeterValueBuffer) {
    DLOGLN("MeterValue buffer allocation failed!");
    Log_Add(1002);
    xSemaphoreGive(Sema_MeterBuffer);
    return;
  }

  memset(MeterValueBuffer, 0, total);
  xSemaphoreGive(Sema_MeterBuffer);

  meter_value_override_i      = 0;
  meter_value_NON_override_i  = Meter_Value_Buffer_Size - 1;
  meter_value_buffer_overflow = false;
  meter_value_buffer_full     = false;

  DLOGF("MeterValue buffer init: %d slots x %d bytes = %d bytes total (%s)\n",
        Meter_Value_Buffer_Size, (int)MeterValue_EntrySize(), (int)total,
        meter_value_buffer_is_auto ? "auto" : "manual");
  DLOGF("  Fields: ts%s%s%s%s\n",
        config_180_enabled         ? ",m180"  : "",
        config_temperature_enabled ? ",temp"  : "",
        config_solar_enabled       ? ",solar01" : "",
        config_obis280_enabled     ? ",m280"  : "");

  last_init_buffer_kb = atoi(Meter_Value_Buffer_Size_Char);
  last_init_temp      = config_temperature_enabled;
  last_init_solar     = config_solar_enabled;
  last_init_280       = config_obis280_enabled;
  last_init_180       = config_180_enabled;
}

void resetMeterValue(MeterValue &val)
{
  int32_t  saved_solar = val.solar;
  int32_t  saved_temp  = val.temperature;
  val = MeterValue{};
  if (mystrom_PV_object.isChecked()) val.solar = saved_solar; // otherwise METER_VALUE_NONE
  val.temperature = saved_temp;
}

// ---------------------------------------------------------------------------
// MeterValues_clear_Buffer  (Written by Claude)
// Zeros the entire packed buffer and resets both write pointers.
// Called after all values have been successfully sent to the backend.
// ---------------------------------------------------------------------------
void MeterValues_clear_Buffer()
{
  if (!MeterValueBuffer) return; // nothing to clear if buffer was never allocated
  memset(MeterValueBuffer, 0, (size_t)Meter_Value_Buffer_Size * MeterValue_EntrySize());
  meter_value_override_i      = 0;
  meter_value_NON_override_i  = Meter_Value_Buffer_Size - 1;
  meter_value_buffer_overflow = false;
  meter_value_buffer_full     = false;
}

// ---------------------------------------------------------------------------
// MeterValue_Num
// Returns the number of values currently stored in the ring-buffer, based on
// the two write-pointer positions. Returns Meter_Value_Buffer_Size when the
// buffer has overflowed (all slots in use).
// ---------------------------------------------------------------------------
int MeterValue_Num()
{
  if (meter_value_buffer_full || meter_value_buffer_overflow)
    return Meter_Value_Buffer_Size;
  return (meter_value_override_i + ((Meter_Value_Buffer_Size - 1) - meter_value_NON_override_i));
}

// ---------------------------------------------------------------------------
// MeterValue_Num2
// Alternative count: iterates the entire buffer and counts non-empty slots.
// Slower but independent of the write-pointer logic — useful for debugging.
// ---------------------------------------------------------------------------
int MeterValue_Num2()
{
  int count = 0;
  for (int i = 0; i < Meter_Value_Buffer_Size; i++)
    if (!MeterValue_slot_empty(i)) count++;
  return count;
}
