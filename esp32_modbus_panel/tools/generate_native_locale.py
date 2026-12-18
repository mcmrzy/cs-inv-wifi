"""Build the native UI translation table; no runtime allocation is needed."""
from pathlib import Path
from collections import Counter
root=Path(__file__).resolve().parents[1]
pairs=[line.split('|',1) for line in (root/'tools/native_locale_terms.txt').read_text(encoding='utf-8').splitlines() if line]
assert len({pair[0] for pair in pairs})==len(pairs),'Duplicate translation key'
pairs.sort(key=lambda pair:len(pair[0].encode('utf-8')),reverse=True)
text='/* Generated from tools/native_locale_terms.txt; longest source match wins. */\n'
# Byte-pair dictionaries are independent, so a token never collides with
# a literal in its own language. The decoder uses a small bounded stack.
def compress(words):
    table={}
    depth=[0]*256
    for code in sorted(set(range(1,256))-set(b''.join(words))):
        counts=Counter(w[i:i+2] for w in words for i in range(len(w)-1))
        if not counts:break
        token,count=counts.most_common(1)[0]
        if count<4:break
        table[code]=token
        depth[code]=1+max(depth[token[0]],depth[token[1]])
        words=[w.replace(token,bytes([code])) for w in words]
    assert max(depth)<12
    return table,words

columns=[]
for index,name in enumerate(('zh','en')):
    table,words=compress([pair[index].encode() for pair in pairs])
    text+=f'static const uint8_t {name}_pairs[256][2]={{\n'
    text+=''.join(f'[{c}]={{{v[0]},{v[1]}}},\n' for c,v in table.items())+'};\n'
    columns.append(words)
# Advance by the record length on mismatch. No separate flash offset table.
text+='static const uint8_t terms[]={\n'
for (zh,_),key,value in zip(pairs,*columns):
    size=3+len(key)+len(value)
    assert size<=255 and key
    row=bytes([size,zh.encode()[0],len(key)])+key+value
    text+=','.join(map(str,row))+',\n'
text+='0};\n'
(root/'main/panel_locale_terms.inc').write_text(text,encoding='utf-8')
print(f'Generated {len(pairs)} native UI translation terms')
