/* SPDX-License-Identifier: MPL-2.0 */
/* Sidecar: the M-VAVE FM-1 as a controller for the Yamaha SEQTRAK. The "application" half of the contract with fm1-base. */
#pragma once
#include <stdint.h>
#include "plat.h"

#define APP_NAME "SIDECAR"
#define SIDECAR_VERSION "0.17.0"          /* shown at power-on */
#define APP_SPLASH
void app_splash(void);
#define APP_SPLASH_RGB RGB(240, 104, 56)
#define APP_BLOCK 256u
#define APP_TOUCH                        /* key velocity (lib/touch.h) */
#define APP_BATTERY_RAW                  /* the FM-1's battery, also while USB powers it (battery.c) */
#define APP_SYSEX                        /* the SEQTRAK's SysEx arrives in app_sysex */
int app_sysex(const uint8_t *p, uint32_t n);

enum { OBJ_SETTINGS, OBJ_PANEL, OBJ_BLE, OBJ_NOBJ };
#if PLAT_SMK37
#define APP_STORE_MAP {0xEB000u, 0xDC000u, 0xDE000u}
#else
#define APP_STORE_MAP {0xFC000u, 0xDC000u, 0xDE000u}
#endif

void app_init(void);
void app_render(int32_t *lr, uint32_t n, uint32_t master_q12);
void app_panic(void);
void app_ui_init(void);
void app_frame(void);
void app_input_only(void);
void app_say(const char *a, const char *b);

#define APP_HOST_EXPECT
int app_expect(const char *what, int *got);
