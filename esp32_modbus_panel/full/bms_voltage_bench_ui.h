#pragma once
#include "bms_voltage_bench.h"
#include "direct_ui.h"

/* Called once after the splash. Returning to the page must not re-arm it. */
static inline void bench_ui_boot(direct_ui_state_t *u)
{
    u->page=UI_GATEWAY_WIRING;
    u->parent_page=UI_SUBMENU;
    u->menu_selected=4;
    u->submenu_selected=8;
    u->selected=0;
    u->confirm=false;
    u->bench_wait=true;
}

static inline void bench_ui_tick(direct_ui_state_t *u,direct_ui_data_t *d,
                                 const panel_snapshot_t *s,bool visible,uint32_t context)
{
    const bool page=u->page==UI_GATEWAY_WIRING;
    const bool enabled=page && visible && !d->ota_busy && !d->usb_upgrading && d->bench_rx.usb==BENCH_USB_OFF;
    d->bench_dv=0;
    d->bench_check=(bench_check_t){.reason=BENCH_GATEWAY};
    if(!enabled)u->bench_wait=false;
    if(page)u->draft=d->gateway_wiring;
    if(enabled && d->usb_mode_ready && d->usb_mode==PANEL_USB_COLLECTOR){
        if(!d->gateway_2ku && !d->gateway_3ku)d->bench_check.reason=BENCH_MODEL;
        else d->bench_dv=bench_voltage_target(s,&d->bms,d->bms_age_ms,&d->bench_check);
    }
    if(u->bench_wait && d->bench_dv){
        u->bench_wait=false;
        u->confirm=true;
        u->message[0]=0;
    }
    d->bench_seconds=panel_bench_renew(enabled && u->confirm,d->bench_dv,context);
    if(page && !d->bench_seconds)u->confirm=false;
}
