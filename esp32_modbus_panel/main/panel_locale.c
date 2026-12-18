#include "panel_locale.h"
#include <stdint.h>
#include <string.h>
#include "panel_locale_terms.inc"

/* Compare a source prefix or copy the translation, without allocating a
 * decoded dictionary. The generator verifies the maximum token depth. */
static size_t expand(const uint8_t *p,const uint8_t *end,const uint8_t dict[256][2],
                     const char *source,char *out,size_t room)
{
    uint8_t stack[12];
    unsigned top=0;
    size_t n=0;
    while((top || p!=end) && n<room){
        uint8_t c=top?stack[--top]:*p++;
        while(dict[c][0]){
            stack[top++]=dict[c][1];
            c=dict[c][0];
        }
        if(source){
            if((uint8_t)source[n]!=c)return 0;
        }else out[n]=(char)c;
        n++;
    }
    return n;
}

void panel_locale_english(char *text,size_t capacity)
{
    if(!text || !capacity)return;
    char translated[256];
    size_t used=0;
    const char *source=text;
    while(*source && used+1<sizeof(translated)){
        size_t consumed=0;
        if((uint8_t)*source>=0x80 || strchr("BPCM6",*source)){
            for(const uint8_t *p=terms;*p;p+=*p){
                if(p[1]!=(uint8_t)*source)continue;
                const uint8_t *value=p+3+p[2];
                consumed=expand(p+3,value,zh_pairs,source,NULL,SIZE_MAX);
                if(!consumed)continue;
                used+=expand(value,p+*p,en_pairs,NULL,translated+used,sizeof(translated)-1-used);
                break;
            }
        }
        if(consumed)source+=consumed;
        else translated[used++]=*source++;
    }
    if(used>=capacity)used=capacity-1;
    memcpy(text,translated,used);text[used]=0;
}
