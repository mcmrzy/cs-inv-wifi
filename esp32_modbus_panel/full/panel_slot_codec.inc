/* Compact the exact V3 wire representation. A future or noncanonical
 * payload always takes the raw path, including its original topic. */
#define SLOT_ROUTE "~3/heartbeat"
#define SLOT_RUN 185U  /* 87 little-endian words, 11 bytes of null bits */
#define SLOT_BMS 290U  /* plus layout, 100 bytes, 32-bit age in ms */
#define SLOT_MASK ((SLOT_BMS+7U)/8U)
#define SLOT_RAW 0U
#define SLOT_FULL 1U
#define SLOT_DELTA 2U

/* Walk the same grammar in both directions. Output is bounded by the
 * maximum decimal lengths: even 87 x 65535 + 100 x 255 fits in 1024. */
static unsigned slot_heartbeat(char *text,uint8_t *data,unsigned size)
{
    bool render=size!=0;
    if(render && size!=SLOT_RUN && size!=SLOT_BMS)return 0;
    if(!render)memset(data,0,SLOT_BMS);
    char *p=text;
    for(unsigned i=0;i<190;i++){
        const char *sep=",";
        if(i==0)sep="{\"run\":[";
        if(i==87){
            if(render ? size==SLOT_RUN : !strcmp(p,"]}")){
                if(render)strcpy(p,"]}");
                return SLOT_RUN;
            }
            sep="],\"bms_summary\":{\"layout\":";
        }
        if(i==88)sep=",\"bytes\":[";
        if(i==188)sep="],\"age_ms\":";
        if(i==189){
            if(render)strcpy(p,"}}");
            return !strcmp(p,"}}")?SLOT_BMS:0;
        }
        unsigned n=strlen(sep);
        if(render)memcpy(p,sep,n);
        else if(strncmp(p,sep,n))return 0;
        p+=n;
        if(i<87){
            uint8_t *bits=data+174+i/8,bit=1U<<(i%8);
            if(render ? (*bits&bit)!=0 : !strncmp(p,"null",4)){
                if(render)memcpy(p,"null",4);
                else *bits|=bit;
                p+=4;
                continue;
            }
        }
        unsigned bytes=i<87?2:i==188?4:1;
        unsigned off=i<87?2*i:SLOT_RUN+i-87;
        uint32_t value=0;
        if(render){
            memcpy(&value,data+off,bytes);
            p+=sprintf(p,"%lu",(unsigned long)value);
        }else{
            if(*p<'0'||*p>'9'||(*p=='0' && p[1]>='0' && p[1]<='9'))return 0;
            do{
                unsigned digit=*p++-'0';
                if(value>(UINT32_MAX-digit)/10U)return 0;
                value=value*10+digit;
            }while(*p>='0' && *p<='9');
            if((bytes==1 && value>255)||(bytes==2 && value>65535))return 0;
            memcpy(data+off,&value,bytes);
        }
    }
    return 0;
}

/* A delta depends solely on the sector's first (immutable) full record.
 * Its PUBACK lives outside the base bytes. No chain or retained RAM state. */
static unsigned slot_delta(uint8_t *packed,uint8_t *value,const uint8_t *base,
                           unsigned size,unsigned encoded)
{
    unsigned pos=SLOT_MASK;
    if(encoded && encoded<SLOT_MASK)return 0;
    if(!encoded)memset(packed,0,SLOT_MASK);
    for(unsigned i=0;i<size;i++){
        unsigned bit=1U<<(i%8);
        if(encoded){
            if(packed[i/8]&bit){
                if(pos>=encoded)return 0;
                value[i]=packed[pos++];
            }else value[i]=base[i];
        }else if(value[i]!=base[i]){
            packed[i/8]|=bit;
            packed[pos++]=value[i];
        }
    }
    return pos;
}
