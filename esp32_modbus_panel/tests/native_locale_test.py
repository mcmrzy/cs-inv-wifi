"""Require a complete English translation for every native UI/catalog literal."""
from pathlib import Path
import json
import re
import subprocess
import sys
root=Path(__file__).resolve().parents[1]
texts=set()
for name in ['panel_ui.c','panel_catalog.c']:
 for text in re.findall(r'"([^"\n]*)"',(root/'main'/name).read_text(encoding='utf-8')):
  if any(ord(c)>127 for c in text):texts.add(text)
array=',\n'.join(json.dumps(t,ensure_ascii=False) for t in sorted(texts))
pairs=[line.split('|',1) for line in (root/'tools/native_locale_terms.txt').read_text(encoding='utf-8').splitlines() if line]
expected=',\n'.join('{'+json.dumps(zh,ensure_ascii=False)+','+json.dumps(en,ensure_ascii=False)+'}' for zh,en in pairs)
test=r'''
#include "panel_locale.h"
#include "direct_gfx.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static const char *const source[]={LITERALS};
int main(void){
 static const char *const terms[][2]={EXACT_TERMS};
 for(unsigned i=0;i<sizeof(terms)/sizeof(terms[0]);i++){
  char out[256];snprintf(out,sizeof(out),"%s",terms[i][0]);panel_locale_english(out,sizeof(out));
  if(strcmp(out,terms[i][1])){fprintf(stderr,"BAD TERM %s -> %s vs %s\n",terms[i][0],out,terms[i][1]);return 1;}
 }
 unsigned failures=0;
 for(unsigned i=0;i<sizeof(source)/sizeof(source[0]);i++){
  char out[256];snprintf(out,sizeof(out),"%s",source[i]);panel_locale_english(out,sizeof(out));
  for(const char *p=out;*p;p++)if(!strncmp(p,"℃",3))p+=2;else if((unsigned char)*p>=128){
   fprintf(stderr,"UNTRANSLATED %s -> %s\n",source[i],out);failures++;break;
  }
 }
 assert(!failures);
 printf("PASS native English vocabulary: %u UI/catalog literals translated without Chinese fallback\n",(unsigned)(sizeof(source)/sizeof(source[0])));
}
'''.replace('LITERALS',array).replace('EXACT_TERMS',expected)
path=root/'tmp/native_locale_test.c';path.write_text(test,encoding='utf-8')
exe=path.with_suffix('.exe')
subprocess.run([sys.argv[1],'-std=c11','-Wall','-Wextra','-Werror','-I'+str(root/'main'),
 '-I'+str(root.parent/'esp32_direct/main/direct'),str(path),str(root/'main/panel_locale.c'),'-o',str(exe)],check=True)
subprocess.run([str(exe)],check=True)
