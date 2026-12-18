#pragma once
#include "direct_ui.h"
#include "direct_gfx.h"
#include "panel_ui.h"
#include "panel_bms_protocol.h"
#include "panel_usb_mode.h"
#ifdef PANEL_BMS_GATEWAY_ENABLED
#include "bms_gateway_codec.h"
#endif
#define FULL_UI_OPEN_MODBUS ((direct_ui_action_t)99)
#define FULL_UI_SAVE_BMS_PROTOCOL ((direct_ui_action_t)100)
#define FULL_UI_DETECT_BMS ((direct_ui_action_t)101)
#define FULL_UI_SAVE_USB_MODE ((direct_ui_action_t)102)
#define FULL_UI_SAVE_GATEWAY_WIRING ((direct_ui_action_t)103)
#define FULL_UI_USB_UPGRADE ((direct_ui_action_t)104)
#define FULL_UI_SAVE_HA ((direct_ui_action_t)106)
#ifdef PANEL_BMS_VOLTAGE_TEST
#define FULL_UI_BENCH_USB ((direct_ui_action_t)105)
#endif
typedef enum {FULL_BATTERY_NONE,FULL_BATTERY_INVERTER,FULL_BATTERY_DIRECT} full_battery_source_t;
static inline const char *full_bms_display_name(panel_bms_protocol_t protocol,bool zh)
{
    switch(protocol){
    case PANEL_BMS_BBJ:return zh?"比比赞":"BBJ";
    case PANEL_BMS_CSERGY:return zh?"辰烁":"CSERGY";
    case PANEL_BMS_JBD_A14:return zh?"嘉佰达":"JBD";
    case PANEL_BMS_PYLON:return zh?"派能":"Pylon";
    default:return "--";
    }
}

static inline bool full_inverter_alarm_active(const direct_ui_data_t *d)
{
    return d->status_valid && (d->status.fault || d->status.warning[0] ||
                               d->status.warning[1] || d->status.warning[2]);
}
static inline bool full_battery_sample_valid(const direct_ui_data_t *d)
{
    if(!d || (!d->bms_received && !d->bms_online))return false;
    const direct_bms_measurement_t *b=&d->bms;
    return direct_bms_pack_valid(b);
}
static inline full_battery_source_t full_battery_source(const direct_ui_data_t *d)
{
    return full_battery_sample_valid(d)?FULL_BATTERY_DIRECT:FULL_BATTERY_NONE;
}
static inline unsigned full_battery_cell_pages(const direct_ui_data_t *d)
{
    if(!full_battery_sample_valid(d))return 0;
    unsigned cells=0;
    for(unsigned i=0;i<32;i++)if(d->bms.cell_mv[i] && d->bms.cell_mv[i]<=8191U)cells=i+1;
    return (cells+7U)/8U;
}
static inline bool full_battery_dump(const direct_ui_data_t *d)
{
#ifdef PANEL_USB_UNIFIED_RELEASE
    return d->bms_online && d->bms_protocol==PANEL_BMS_PYLON && d->pylon_dump &&
           d->bms.pylon_42.status!=PYLON_OK && !(d->bms.valid_groups&BMS_CELLS);
#else
    (void)d;return false;
#endif
}
static inline unsigned full_battery_pages(const direct_ui_data_t *d)
{
    if(full_battery_dump(d))return 2;
    return 1+full_battery_cell_pages(d);
}
static inline unsigned full_battery_page(const direct_ui_state_t *u,const direct_ui_data_t *d)
{
    unsigned count=full_battery_pages(d);
    return u->detail_page<count?u->detail_page:0;
}
static inline bool full_battery_cells(const direct_ui_state_t *u,const direct_ui_data_t *d)
{
    unsigned page=full_battery_page(u,d);
    return page && page<=full_battery_cell_pages(d);
}
/* event.index is the native destination; value is a setting category. */
/* Changes on successful local Modbus context saves; BMS is independent. */
uint32_t full_link_context_generation(void);
/* Reload committed LCD/local preferences into the direct compatibility cache. */
void full_ui_reload_local_preferences(void);
bool full_ui_cache_flush_due(uint32_t now,uint32_t last_flush);
void full_ui_scene_draw_frame(direct_gfx_t *,const direct_ui_state_t *,
                              const direct_ui_data_t *,const direct_ui_view_t *,uint8_t focus);
