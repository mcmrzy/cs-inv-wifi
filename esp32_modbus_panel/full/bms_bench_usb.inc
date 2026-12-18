/* GPIO18/19 can have only one owner. The collector task changes role once,
 * after explicit confirmation, between completed transactions. No flash I/O. */
void panel_bench_rx_view(bench_rx_view_t *out,uint32_t last)
{
    portENTER_CRITICAL(&s_rx_trace_lock);
    bench_rx_page(&s_bench_rx,last,out);
    portEXIT_CRITICAL(&s_rx_trace_lock);
    out->usb=atomic_load(&s_bench_usb);
}

void panel_bench_usb_request(bool print)
{
    unsigned state=atomic_load(&s_bench_usb);
    if(print){
        if(state==BENCH_USB_READY || state==BENCH_USB_DONE || state==BENCH_USB_RETRY)
            atomic_store(&s_bench_usb,BENCH_USB_PRINT);
    }else if(state==BENCH_USB_OFF && panel_usb_gateway_active())
        atomic_store(&s_bench_usb,BENCH_USB_SWITCH);
}

static bool bench_usb_line(const char *s)
{
    const size_t n=strlen(s);
    atomic_store(&s_serial_tick,xTaskGetTickCount());
    return usb_serial_jtag_is_connected() &&
           usb_serial_jtag_write_bytes(s,n,pdMS_TO_TICKS(500))==(int)n;
}

static void bench_usb_session(bool rx_enabled)
{
    bool ok=!rx_enabled || rmt_disable(s_rx_channel)==ESP_OK;
    if(ok)ok=rmt_del_channel(s_rx_channel)==ESP_OK;
    if(s_tx_channel)gateway_tx_release();
    if(ok){
        gpio_reset_pin(s_tx_pin);
        gpio_reset_pin(s_rx_pin);
        usb_serial_jtag_ll_phy_set_defaults();
        usb_serial_jtag_driver_config_t config={.tx_buffer_size=1024,.rx_buffer_size=256};
        ok=usb_serial_jtag_driver_install(&config)==ESP_OK;
    }
    atomic_store(&s_bench_usb,ok?BENCH_USB_READY:BENCH_USB_ERROR);
    for(;;){
        atomic_store(&s_serial_tick,xTaskGetTickCount());
        if(atomic_load(&s_bench_usb)==BENCH_USB_PRINT)
            atomic_store(&s_bench_usb,bench_rx_emit(&s_bench_rx,bench_usb_line) &&
                usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(500))==ESP_OK?BENCH_USB_DONE:BENCH_USB_RETRY);
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}
