#pragma once
#include <stdbool.h>

typedef enum { PANEL_BMS_BBJ, PANEL_BMS_CSERGY, PANEL_BMS_JBD_A14, PANEL_BMS_PYLON, PANEL_BMS_PROTOCOL_COUNT } panel_bms_protocol_t;
typedef enum {
    PANEL_BMS_DETECT_IDLE, PANEL_BMS_DETECT_RUNNING, PANEL_BMS_DETECT_MATCHED,
    PANEL_BMS_DETECT_MISSING, PANEL_BMS_DETECT_SAVE_FAILED
} panel_bms_detection_t;

static inline const char *panel_bms_protocol_name(panel_bms_protocol_t protocol)
{
    switch(protocol){
    case PANEL_BMS_BBJ:return "BBJ (0x7C)";
    case PANEL_BMS_CSERGY:return "CSERGY Modbus";
    case PANEL_BMS_JBD_A14:return "JBD A14";
    case PANEL_BMS_PYLON:return "Pylon RS485";
    default:return "--";
    }
}

panel_bms_protocol_t panel_bms_protocol_get(void);
bool panel_bms_protocol_set(panel_bms_protocol_t protocol);
bool panel_bms_probe_failed(void);
bool panel_bms_detect_start(void);
panel_bms_detection_t panel_bms_detection(void);
void panel_bms_request_jbd_version(void);
/* Nine rows of 20 printable digits on the local diagnostic screen. */
enum { PANEL_PYLON_DUMP_SIZE=181 };
