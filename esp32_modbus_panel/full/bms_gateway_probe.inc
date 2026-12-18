/* During a gateway diagnostic view, sample the physical TX pad with the idle
 * RX channel. GPIO matrix input routing does not drive either pin. */
static atomic_bool s_probe_view;
static int s_probe_signal=-1;
static char s_pad_result[3];
static uint16_t s_pad_baud[3];

void panel_usb_gateway_probe(bool viewing_diagnostics)
{
    atomic_store(&s_probe_view,viewing_diagnostics);
}

static void probe_route(int signal,unsigned pin)
{
    esp_rom_gpio_connect_in_signal(pin,signal,(s_gateway_wiring&PANEL_GATEWAY_INVERT)!=0);
}

/* Called after preload has copied every word into the driver's own DMA ring.
 * Only the gateway task accesses the shared staging/capture storage. */
static void probe_begin(void)
{
    const bool a=gpio_ll_get_in_signal_connected_io(&GPIO,RMT_SIG_IN0_IDX)==s_rx_pin;
    const bool b=gpio_ll_get_in_signal_connected_io(&GPIO,RMT_SIG_IN1_IDX)==s_rx_pin;
    if(a==b || gpio_input_enable(s_tx_pin)!=ESP_OK)return;
    const int signal=a?RMT_SIG_IN0_IDX:RMT_SIG_IN1_IDX;
    const rmt_receive_config_t config={
        .signal_range_min_ns=GATEWAY_RX_FILTER_NS,
        .signal_range_max_ns=1500000, /* 9 equal 8N1 bits occupy at most 938 us. */
    };
    probe_route(signal,s_tx_pin);
    if(rmt_receive(s_rx_channel,s_tx_buffer.pad,sizeof(s_tx_buffer.pad),&config)==ESP_OK)
        s_probe_signal=signal;
    else probe_route(signal,s_rx_pin);
}

/* Validate every run against the actual reply, including start/stop bits.
 * The trailing CR has a zero MSB. RMT can omit the final idle-high run.
 * Estimate baud from the first start edge to the last stop edge. */
static char probe_compare(const rmt_symbol_word_t *symbols,unsigned count,
                          const uint8_t *wire,size_t length,bool idle,uint16_t *baud)
{
    *baud=0;
    if(!count)return 'T';
    if(count>=PAD_SYMBOLS || !length || length>BMS_GATEWAY_MAX_REPLY ||
       wire[length-1]!='\r' || !idle)return 'X';
    const unsigned end=length*10U-1U;
    unsigned pos=0,elapsed=0;
    bool stopped=false;
    for(unsigned i=0;i<count;i++){
        for(unsigned k=0;k<2;k++){
            const bool high=k?symbols[i].level1:symbols[i].level0;
            const unsigned us=k?symbols[i].duration1:symbols[i].duration0;
            if(!us){stopped=true;continue;}
            if(stopped)return 'X';
            if(!pos && high)continue;
            if(pos==end && high)continue;
            const unsigned bits=(us+52U)/104U;
            if(!bits || bits>9 || pos+bits>end)return 'X';
            elapsed+=us;
            for(unsigned j=0;j<bits;j++,pos++){
                unsigned byte=0x200U|((unsigned)wire[pos/10]<<1);
                if(((byte>>(pos%10))&1U)!=(unsigned)high)return 'X';
            }
        }
    }
    if(!pos)return 'T';
    if(pos!=end)return 'X';
    *baud=(end*1000000U+elapsed/2U)/elapsed;
    return *baud>=9408 && *baud<=9792?'+':'X';
}

static char probe_finish(const uint8_t *wire,size_t length,bool *enabled,uint16_t *baud)
{
    *baud=0;
    if(s_probe_signal<0)return '?';
    uint32_t count=0;
    /* Most captures have already completed during the normal TX wait. */
    bool done=xTaskNotifyWait(0,UINT32_MAX,&count,pdMS_TO_TICKS(3))==pdTRUE;
    if(!done){
        if(rmt_disable(s_rx_channel)==ESP_OK)*enabled=false;
        /* Consume a notification racing the timeout before rearming RX. */
        done=xTaskNotifyWait(0,UINT32_MAX,&count,0)==pdTRUE;
    }
    probe_route(s_probe_signal,s_rx_pin);
    s_probe_signal=-1;
    if(!done)return 'T';
    return probe_compare(s_tx_buffer.pad,count,wire,length,
                         panel_gateway_signal_level(s_gateway_wiring,gpio_get_level(s_tx_pin)),baud);
}
