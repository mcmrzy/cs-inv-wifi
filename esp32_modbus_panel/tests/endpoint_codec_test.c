#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "panel_endpoint_codec.h"

int main(void)
{
    const char *public_key = "2152f8d19b791d24453242e15f2eab6cb7cffa7b6a5ed30097960e069881db12";
    const char *signature =
        "7efe3acce82244dba02e524718ff2668950d19e68167e3d2b37feaa9f47d71a1b5"
        "2ff4e7729b62bb3662525abbc11e91820b7d2f1d0339bca8810d8ecaf7690b";
    const char *payload =
        "eyJzY29wZSI6InBhbmVsIiwicmV2aXNpb24iOjcsInNuIjoiTUIwMDAwMTEyMjMzNDQ1NSIs"
        "Im1xdHRfaG9zdCI6Im1xdHQtbmV3LmV4YW1wbGUudGVzdCIsIm1xdHRfcG9ydCI6ODg4M30";
    uint8_t key[32];
    panel_endpoint_t endpoint = {0};
    assert(panel_endpoint_key(public_key, key));
    assert(panel_endpoint_decode(payload, signature, key, "MB00001122334455", &endpoint));
    assert(endpoint.revision == 7 && endpoint.port == 8883);
    assert(!strcmp(endpoint.host, "mqtt-new.example.test"));
    assert(!panel_endpoint_decode(payload, signature, key, "MB00001122334456", &endpoint));
    char altered[256];
    strcpy(altered, payload);
    altered[20] = altered[20] == 'a' ? 'b' : 'a';
    assert(!panel_endpoint_decode(altered, signature, key, "MB00001122334455", &endpoint));
    strcat(strcpy(altered, payload), "=");
    assert(!panel_endpoint_decode(altered, signature, key, "MB00001122334455", &endpoint));
    assert(!panel_endpoint_host_valid("mqtt.-bad.example"));
    assert(!panel_endpoint_host_valid("mqtt.example:8883"));
    assert(!panel_endpoint_host_valid("mqtt.example."));
    puts("PASS endpoint codec: interop Ed25519 signature, target isolation, tamper rejection and endpoint validation");
    return 0;
}
