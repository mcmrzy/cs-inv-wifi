#include "panel_ha_udp.h"
#include "panel_preferences.h"
#include "esp_netif.h"
#include "lwip/sockets.h"
#include <errno.h>
#include <stdatomic.h>
#include <unistd.h>

static int fd=-1;
static atomic_uint bound_ip;
static uint32_t mask,last_check;

uint32_t panel_ha_ipv4(void){return ntohl(atomic_load(&bound_ip));}

static void stop_listener(void)
{
    if(fd>=0){close(fd);fd=-1;}
    atomic_store(&bound_ip,0);
}

void panel_ha_tick(uint32_t now,bool available)
{
    /* Main loop owns the socket. A preference writer can defer one tick. */
    panel_preferences_t prefs;
    if(!available){if(fd>=0)stop_listener();return;}
    if(!panel_preferences_try_get(&prefs))return;
    if(!prefs.ha_enabled){if(fd>=0)stop_listener();return;}
    if(now-last_check>=1000U){
        last_check=now;
        esp_netif_t *sta=esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        esp_netif_ip_info_t info;
        if(!sta || esp_netif_get_ip_info(sta,&info)!=ESP_OK || !info.ip.addr || !info.netmask.addr){
            stop_listener();return;
        }
        if(info.ip.addr!=atomic_load(&bound_ip) || mask!=info.netmask.addr){
            stop_listener();
            struct sockaddr_in local={.sin_family=AF_INET,.sin_port=htons(HA_UDP_PORT),
                                      .sin_addr.s_addr=info.ip.addr};
            fd=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
            if(fd<0)return;
            if(bind(fd,(struct sockaddr *)&local,sizeof(local))!=0){stop_listener();return;}
            mask=info.netmask.addr;
            atomic_store(&bound_ip,info.ip.addr);
        }
    }
    if(fd<0)return;
    /* Bound work per tick even during a burst. One extra byte detects truncation. */
    uint8_t frame[HA_FRAME_BYTES+1];
    struct sockaddr_in peer;
    socklen_t len=sizeof(peer);
    int n=recvfrom(fd,frame,sizeof(frame),MSG_DONTWAIT,(struct sockaddr *)&peer,&len);
    if(n<0){
        if(errno!=EAGAIN && errno!=EWOULDBLOCK && errno!=EINTR)stop_listener();
        return;
    }
    uint32_t ip=peer.sin_addr.s_addr,local=atomic_load(&bound_ip);
    if(n>HA_FRAME_BYTES || ((ip^local)&mask) || ip==local ||
       !(ip&~mask) || (ip&~mask)==~mask || !peer.sin_port)return;
    size_t bytes=panel_bus_ha_reply(frame,(size_t)n);
    if(bytes)sendto(fd,frame,bytes,MSG_DONTWAIT,(struct sockaddr *)&peer,len);
}
