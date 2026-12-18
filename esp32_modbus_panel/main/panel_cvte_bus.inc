/* The OTA worker owns UART0 only between the owner's grant and release.
 * Do not block the bus task's heartbeat, even during inverter reboot. */
#include "panel_cvte_ota.h"
enum { CVTE_IDLE, CVTE_REQUEST, CVTE_GRANTED, CVTE_RETURN };
static atomic_int cvte_phase;

static void cvte_delay(unsigned ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms)+1);
}

static bool cvte_exchange(const uint8_t *tx,size_t n,uint8_t *rx,size_t expected)
{
    if(uart_flush_input(UART_NUM_0)!=ESP_OK ||
       uart_write_bytes(UART_NUM_0,tx,n)!=(int)n ||
       uart_wait_tx_done(UART_NUM_0,pdMS_TO_TICKS(600))!=ESP_OK)return false;
    size_t used=0;
    uint32_t start=uptime(NULL);
    while(used<expected){
        uint32_t elapsed=uptime(NULL)-start;
        if(elapsed>=800)return false;
        int nread=uart_read_bytes(UART_NUM_0,rx+used,expected-used,pdMS_TO_TICKS(800-elapsed));
        if(nread<=0)return false;
        used+=(size_t)nread;
    }
    return true;
}

bool panel_cvte_acquire(cvte_io_t *io)
{
    if(!panel_bus_software_healthy())return false;
    xSemaphoreTake(s_lock,portMAX_DELAY);
    bool ready=!s_reserved && !atomic_load(&s_quiet) && !s_shared.scanning &&
        !panel_bus_usb_upgrading() && s_shared.config.address==1 &&
        s_shared.config.baud==9600 && !s_shared.config.parity &&
        atomic_load(&cvte_phase)==CVTE_IDLE;
    if(ready){
        s_reserved=s_shared.command_busy=true;
        atomic_store(&cvte_phase,CVTE_REQUEST);
    }
    xSemaphoreGive(s_lock);
    if(!ready)return false;
    uint32_t start=uptime(NULL);
    while(atomic_load(&cvte_phase)!=CVTE_GRANTED){
        if(uptime(NULL)-start>3000){
            int expected=CVTE_REQUEST;
            if(atomic_compare_exchange_strong(&cvte_phase,&expected,CVTE_IDLE)){
                xSemaphoreTake(s_lock,portMAX_DELAY);
                s_reserved=s_shared.command_busy=false;
                xSemaphoreGive(s_lock);
                return false;
            }
        }
        cvte_delay(10);
    }
    io->exchange=cvte_exchange;
    io->delay=cvte_delay;
    return true;
}

void panel_cvte_release(void)
{
    atomic_store(&cvte_phase,CVTE_RETURN);
    while(atomic_load(&cvte_phase)!=CVTE_IDLE)cvte_delay(10);
}

static bool cvte_owner_step(void)
{
    int phase=CVTE_REQUEST;
    if(atomic_compare_exchange_strong(&cvte_phase,&phase,CVTE_GRANTED) ||
       phase==CVTE_GRANTED){
        if(atomic_load(&usb_installed))usb_discard_input();
        cvte_delay(10);
        return true;
    }
    if(phase==CVTE_RETURN){
        uart_flush_input(UART_NUM_0);
        if(atomic_load(&usb_installed))usb_discard_input();
        s_last_end=uptime(NULL);
        s_have_read=s_have_request=false;
        panel_device_context_reset(&s_live,&s_live.config);
        atomic_store(&s_context_generation,s_live.context_generation);
        memset(&s_setting_query,0,sizeof(s_setting_query));
        xSemaphoreTake(s_lock,portMAX_DELAY);
        s_setting_version++;
        s_reserved=false;
        publish_locked(&s_live);
        atomic_store(&cvte_phase,CVTE_IDLE);
        xSemaphoreGive(s_lock);
    }
    return false;
}
