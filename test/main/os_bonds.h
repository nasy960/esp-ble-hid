#pragma once
#include "esp_err.h"
#include "host/ble_hs.h"
#include <stdbool.h>
// Host task only. Two independent credentials per identity, for either A or B.
esp_err_t os_bonds_init(void);
void os_bonds_install(void);
bool os_bonds_begin(const ble_addr_t *addr, unsigned slot, bool enroll, int profile);
bool os_bonds_ready(const ble_addr_t *addr);
bool os_bonds_success(const ble_addr_t *addr);
void os_bonds_failed(unsigned slot, int reason);
void os_bonds_end(unsigned slot);
void os_bonds_retry(void);
esp_err_t os_bonds_forget(const ble_addr_t *addr);
