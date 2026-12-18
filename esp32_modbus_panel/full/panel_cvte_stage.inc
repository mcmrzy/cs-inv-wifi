/* Only the OTA owner uses this slot. Keep sector 0 blank: arbitrary PCS
 * bytes must never look like an ESP image to the bootloader. */
static const esp_partition_t *cvte_slot;
static size_t cvte_bytes,cvte_limit;
static bool cvte_stage_open(size_t bytes,char *detail,size_t cap)
{
    cvte_bytes=0;
    cvte_limit=bytes;
    cvte_slot=offline_slot_claim(false);
    if(!cvte_slot || bytes>cvte_slot->size-4096U){
        snprintf(detail,cap,"standby slot unavailable or offline data pending");
        return false;
    }
    return true;
}
static bool cvte_stage_write(const uint8_t *data,size_t n)
{
    if(!cvte_slot || !n || n>cvte_limit-cvte_bytes)return false;
    if(!cvte_bytes && esp_partition_erase_range(cvte_slot,0,
        4096U+((cvte_limit+4095U)&~4095U))!=ESP_OK)return false;
    if(esp_partition_write(cvte_slot,4096U+cvte_bytes,data,n)!=ESP_OK)return false;
    cvte_bytes+=n;
    return true;
}
static bool cvte_stage_read(void *context,size_t offset,uint8_t *out,size_t n)
{
    (void)context;
    return cvte_slot && cvte_bytes==cvte_limit && offset<=cvte_bytes &&
        n<=cvte_bytes-offset && esp_partition_read(cvte_slot,4096U+offset,out,n)==ESP_OK;
}
