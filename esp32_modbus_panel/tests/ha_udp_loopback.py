"""Windows optional integration check. Requires PyYAML, pymodbus 3.11+ and GCC.

Use loopback only, with a dynamic port. Exercise the production socket loop and
codec with a simulated STA interface and a deterministic inverter cache.
"""
import ctypes
from pathlib import Path
import socket
import subprocess
import tempfile
import threading
import time
import yaml
from pymodbus.client import ModbusUdpClient

root = Path(__file__).resolve().parents[1]
hub, = yaml.safe_load((root / "docs/home-assistant-30s.yaml").read_text(encoding="utf8"))["modbus"]
sensors = hub["sensors"]
assert hub["type"] == "udp" and hub["port"] == 502
assert len(sensors) == len({s["unique_id"] for s in sensors}) == 10
assert all(s["scan_interval"] == 30 and s["slave"] == 1 and s["input_type"] == "holding" for s in sensors)

shim = r'''
#include <winsock2.h>
#include <unistd.h>
#include <errno.h>
#include "panel_preferences.h"
#include "panel_ha_udp.h"
typedef int esp_netif_t;
typedef struct {struct {uint32_t addr;} ip,netmask;} esp_netif_ip_info_t;
#define ESP_OK 0
static esp_netif_t iface;
static esp_netif_t *esp_netif_get_handle_from_ifkey(const char *key){return &iface;}
static int esp_netif_get_ip_info(esp_netif_t *sta,esp_netif_ip_info_t *info){
    info->ip.addr=htonl(0x7f000002);info->netmask.addr=htonl(0xff000000);return 0;
}
static int enabled;
bool panel_preferences_try_get(panel_preferences_t *p){p->ha_enabled=enabled;return true;}
static int test_bind(SOCKET sock,struct sockaddr *local,int len){
    u_long nonblocking=1;
    if(ioctlsocket(sock,FIONBIO,&nonblocking))return -1;
    struct sockaddr_in *sin=(struct sockaddr_in *)local;
    if(ntohs(sin->sin_port)!=502)return -1;
    sin->sin_port=0;
    return bind(sock,local,len);
}
static int test_recv(SOCKET sock,void *buf,int n,int flags,struct sockaddr *peer,int *len){
    int result=recvfrom(sock,buf,n,0,peer,len);
    if(result<0)errno=WSAGetLastError()==WSAEWOULDBLOCK?EAGAIN:EIO;
    return result;
}
#define bind test_bind
#define recvfrom test_recv
#define MSG_DONTWAIT 0
#define close closesocket
#define socklen_t int
#include "panel_ha_udp.c"
size_t panel_bus_ha_reply(uint8_t *frame,size_t size){
    static panel_snapshot_t s;
    const uint16_t samples[][2]={{66,5},{80,2305},{82,5001},{83,0xff85},{88,2201},
        {91,1200},{128,523},{129,0xff85},{132,780},{160,3200}};
    for(unsigned i=0;i<10;i++)panel_store(&s,samples[i][0],samples[i][1],0);
    return panel_ha_reply(&s,frame,size);
}
__declspec(dllexport) int step(unsigned ms,int on,int connected){
    enabled=on;panel_ha_tick(ms,connected);
    struct sockaddr_in local;int len=sizeof(local);
    return fd<0 || getsockname(fd,(struct sockaddr *)&local,&len)?0:ntohs(local.sin_port);
}
'''
with tempfile.TemporaryDirectory(dir=root / "tmp") as folder:
    work = Path(folder)
    (work / "lwip").mkdir()
    for name in ("lwip/sockets.h", "esp_netif.h"):
        (work / name).touch()
    (work / "loop.c").write_text(shim, encoding="utf8")
    dll = work / "loop.dll"
    subprocess.run(["gcc", "-std=c11", "-shared", "-I"+str(work), "-I"+str(root / "full"),
                    "-I"+str(root / "main"), str(work / "loop.c"), str(root / "main/panel_model.c"),
                    "-lws2_32", "-o", str(dll)], check=True)
    import _ctypes
    lib = ctypes.CDLL(str(dll))
    try:
        assert lib.step(1000, 0, 1) == 0
        assert lib.step(2000, 1, 1)
        assert lib.step(2100, 1, 0) == 0
        port = lib.step(3200, 1, 1)
        assert port
        stop = threading.Event()
        def serve():
            t = 3300
            while not stop.wait(0.1):
                lib.step(t, 1, 1)
                t += 100
        thread = threading.Thread(target=serve)
        thread.start()
        try:
            with ModbusUdpClient("127.0.0.2", port=port, retries=0, timeout=hub["timeout"]) as client:
                start = time.monotonic()
                for cycle in range(2):
                    if cycle:
                        time.sleep(max(0, start + sensors[0]["scan_interval"] - time.monotonic()))
                    elapsed = time.monotonic() - start
                    values = []
                    for item in sensors:
                        response = client.read_holding_registers(item["address"], count=1, device_id=item["slave"])
                        assert not response.isError(), response
                        value, = response.registers
                        if item["data_type"] == "int16" and value >= 32768:
                            value -= 65536
                        values.append(round(value*item.get("scale", 1), item.get("precision", 0)))
                    assert values == [5,230.5,50.01,-123,220.1,1200,52.3,-12.3,78,3200], values
                    print(f"PASS cycle at {elapsed:.2f}s: {values}", flush=True)
                assert client.read_input_registers(66, count=1, device_id=1).registers == [5]
                assert client.write_register(66, 1, device_id=1).exception_code == 1
                assert client.read_holding_registers(66, count=1, device_id=1).registers == [5]
        finally:
            stop.set()
            thread.join()
        assert lib.step(36000, 0, 1) == 0
        print("PASS UDP loopback, consent, reconnect, FC04 and rejected FC06")
    finally:
        _ctypes.FreeLibrary(lib._handle)
