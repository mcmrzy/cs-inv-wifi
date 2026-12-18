"""Rasterize the board's MiSans Medium glyphs at the sizes used on the LCD.

Pass MiSans/ttf/MiSans-Medium.ttf from the official MiSans.zip download.
"""
import argparse
import hashlib
import re
from collections import Counter
from itertools import accumulate
from pathlib import Path

from fontTools.ttLib import TTFont
from PIL import Image, ImageDraw, ImageFont

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('font', type=Path, help='Official MiSans-Medium.ttf')
args = parser.parse_args()
paths=[p for p in (root/'main').glob('*.c') if p.name!='panel_fonts.c']
paths+=list((root/'main').glob('panel_locale*.inc'))
paths+=[root/'full'/name for name in ['direct_ui.c','full_ui_bridge.h','direct_ui_scene.c','direct_ui_locale.c','full_panel_runtime.inc','panel_lvgl.c','panel_wifi_ui.inc','panel_firmware_ui.inc','panel_weather_ui.inc','panel_weather_art.inc']]
paths+=[root.parent/'esp32_direct/main/direct/direct_onboarding_scene.c']
paths+=[root/'full'/'panel_product_ui.inc',root/'full'/'panel_diagnostics.inc',
        root/'full'/'panel_flow_home.inc',root/'full'/'panel_flow_layout.inc']
literals=[]
for path in paths:
    source=path.read_text(encoding='utf-8')
    literals+=re.findall(r'"(?:[^"\\]|\\.)*"',source)
needed=set(range(32,127))|{ord(c) for c in ''.join(literals) if ord(c)>=128}
# Retain the original glyph repertoire for historical labels.
needed.update(map(ord, '原直'))
font_sha256 = hashlib.sha256(args.font.read_bytes()).hexdigest()
with TTFont(args.font) as source:
    cmap = source.getBestCmap()
missing = sorted(needed - cmap.keys())
if missing:
    parser.error('MiSans is missing required glyphs: ' + ', '.join(f'U+{cp:04X}' for cp in missing))
if ImageFont.truetype(args.font, 16).getname() != ('MiSans', 'Medium'):
    parser.error('Expected the official MiSans Medium face')

lines=['/* Generated board glyphs from MiSans Medium.',
       ' * Copyright 2020-2025 Beijing Xiaomi Mobile Software Co., Ltd.',
       ' * https://hyperos.mi.com/font/download',
       f' * Source font SHA256: {font_sha256} */',
       '#include "direct_gfx_assets.h"','#include <string.h>',
       'typedef struct {uint16_t cp,offset;uint8_t width,advance;} entry_t;',
       '_Static_assert(sizeof(entry_t)==6,"packed flash metrics");']
raw_glyphs={}
strides={}


def rasterize(face, size, height, baseline, codepoints):
    font = ImageFont.truetype(args.font, size, layout_engine=ImageFont.Layout.BASIC)
    digits = '0123456789'
    digit_width = max(round(font.getlength(digit)) for digit in digits)
    metrics = {}
    for cp in sorted(codepoints):
        char = chr(cp)
        left, top, right, bottom = font.getbbox(char, anchor='ls')
        assert -baseline <= top <= bottom <= height - baseline, (size, char, top, bottom)
        advance = max(1, round(font.getlength(char)))
        x = max(0, -left)
        if char in digits:
            x += (digit_width - advance) // 2
            advance = digit_width
        width = max(advance, right + x)
        stride = (width + 1) // 2
        if size == 32 and char == ' ':
            width = stride = glyph_height = 0
            bitmap = b''
        else:
            glyph_height = height
            image = Image.new('L', (stride * 2, height))
            ImageDraw.Draw(image).text((x, baseline), char, font=font, fill=255, anchor='ls')
            alpha = image.tobytes()
            bitmap = bytes((alpha[i]*15+127)//255 << 4 | (alpha[i+1]*15+127)//255
                           for i in range(0, len(alpha), 2))
        assert stride * glyph_height == len(bitmap) <= (256 if size == 16 else 512)
        name = f'{face}_{cp:x}'
        raw_glyphs[name] = bitmap
        strides[name] = stride
        metrics[cp] = (width, glyph_height, stride, advance, name, 4)
    return metrics


def write_table(name, glyphs):
    lines.append(f'static const entry_t {name}[]={{')
    for cp, fields in glyphs.items():
        width, _, _, advance, key, _ = fields
        lines.append(f'{{0x{cp:x},{key},{width},{advance}}},')
    lines.append('};')


def update_digest(digest, cp, glyph):
    width, height, stride, advance, name, bpp = glyph
    digest.update(cp.to_bytes(4, 'little') + bytes((width, height, stride, advance, bpp))
                  + raw_glyphs[name])


body = rasterize('body', 16, 20, 15, needed)
write_table('body', body)
digest = hashlib.sha256()
for cp, glyph in body.items():
    update_digest(digest, cp, glyph)
lines.append(f'/* Body bitmap SHA256: {digest.hexdigest()} */')

# Pairing PINs, power readings and other numeric labels use native-size glyphs.
small = rasterize('small', 12, 12, 10, map(ord, '0123456789 .%+-:/WVAkHz'))
large = rasterize('large24', 24, 24, 21, map(ord, '0123456789 .-+%VWAmkHzhdins'))
headline = rasterize('headline', 32, 32, 29, map(ord, '0123456789 .%-VHzAkW'))
write_table('small12', small)
write_table('large24', large)
write_table('headline32', headline)
face_digest = hashlib.sha256()
for size, face in [(12, small), (24, large), (32, headline)]:
    for cp in range(32, 127):
        face_digest.update(size.to_bytes(4, 'little'))
        update_digest(face_digest, cp, face.get(cp, body[cp]))
lines.append(f'/* Face bitmap SHA256: {face_digest.hexdigest()} */')
# A byte-normalized range asymmetric numeral system (rANS). Each glyph
# starts a new stream, so there is no dictionary to allocate or seek through.
# Four alpha classes for the left, upper left and upper pixels give 64 CDFs.
def alpha_class(value):
    return int(value != 0) + int(value >= 8) + int(value == 15)


def symbols(raw, stride):
    pixels = [v for byte in raw for v in (byte >> 4, byte & 15)]
    width = stride * 2
    for i, value in enumerate(pixels):
        left = pixels[i - 1] if i % width else 0
        above = pixels[i - width] if i >= width else 0
        corner = pixels[i - width - 1] if i >= width and i % width else 0
        context = 16 * alpha_class(left) + 4 * alpha_class(corner) + alpha_class(above)
        yield context, value


def cumulative(counts):
    # Use integer largest remainders so builds are independent of host math.
    # Keep the last interval non-empty to fit every lower bound in uint8_t.
    freq = [int(counts[i] > 0 or i == 15) for i in range(16)]
    slots = 256 - sum(freq)
    total = sum(counts.values())
    if not total:
        return list(range(16)) + [256]
    quotients = [divmod(slots * counts[i], total) for i in range(16)]
    freq = [n + q for n, (q, _) in zip(freq, quotients)]
    order = sorted(range(16), key=lambda i: -quotients[i][1])
    for i in order[:256-sum(freq)]:
        freq[i] += 1
    return list(accumulate(freq, initial=0))


def verify_stream(encoded, stream, tables):
    # Prove that decoding consumes precisely this glyph, including when
    # a CDF has repeated boundaries for alpha levels absent in a context.
    state = int.from_bytes(encoded[:2], 'little')
    pos = 2
    for context, value in stream:
        cdf = tables[context]
        slot = state & 255
        assert cdf[value] <= slot < cdf[value+1]
        state = (state >> 8) * (cdf[value+1] - cdf[value]) + slot - cdf[value]
        if state < 256:
            state = (state << 8) | encoded[pos]
            pos += 1
    assert state == 256 and pos == len(encoded)


def pack(stream, tables):
    state = 256
    payload = bytearray()
    for context, value in reversed(stream):
        cdf = tables[context]
        start = cdf[value]
        freq = cdf[value + 1] - start
        assert freq > 0
        if state >= freq * 256:
            payload.append(state & 255)
            state >>= 8
        q, r = divmod(state, freq)
        state = q * 256 + start + r
        assert 256 <= state < 65536
    return state.to_bytes(2, 'little') + payload[::-1]


counts = [Counter() for _ in range(64)]
streams = {}
trim = {}
for key, raw in raw_glyphs.items():
    stride = strides[key]
    rows = len(raw) // stride if stride else 0
    first = last = 0
    while first < min(15, rows) and not any(raw[first*stride:(first+1)*stride]):
        first += 1
    while last < min(15, rows-first) and not any(raw[(rows-last-1)*stride:(rows-last)*stride]):
        last += 1
    trim[key] = first * 16 + last
    streams[key] = list(symbols(raw[first*stride:(rows-last)*stride], stride))
for stream in streams.values():
    for ctx, alpha in stream:
        counts[ctx][alpha] += 1
tables = [cumulative(row) for row in counts]
lines.append('static const uint8_t font_cdf[64][16]={')
for cdf in tables:
    lines.append('{' + ','.join(map(str, cdf[:-1])) + '},')
lines.append('};')
lines.append('static const uint8_t font_hint[64][16]={')
for cdf in tables:
    hints = [max(i for i in range(16) if cdf[i] <= x) for x in range(0, 256, 16)]
    for slot in range(cdf[1], cdf[15]):
        alpha = hints[slot >> 4]
        while cdf[alpha+1] <= slot:
            alpha += 1
        assert alpha < 15 and cdf[alpha] <= slot < cdf[alpha+1]
    lines.append('{' + ','.join(map(str, hints)) + '},')
lines.append('};')
blobs = {face: bytearray() for face in ('body','small','large24','headline')}
offsets = {}
for name, stream in streams.items():
    blob = blobs[name.split('_',1)[0]]
    offsets[name] = len(blob)
    blob.append(trim[name])
    payload = pack(stream, tables)
    verify_stream(payload, stream, tables)
    blob.extend(payload)
lines=[re.sub(r'((?:body|small|large24|headline)_[0-9a-f]+)(?=,)',
              lambda m:str(offsets[m[1]]),line) for line in lines]
for face,blob in blobs.items():
    assert len(blob)<=65536
    lines.append('static const uint8_t '+face+'_blob[]={')
    lines.extend(','.join(map(str,blob[start:start+24]))+',' for start in range(0,len(blob),24))
    lines.append('};')
lines+=['static const entry_t *lookup(const entry_t *t,unsigned n,uint32_t cp){unsigned l=0,r=n;while(l<r){unsigned m=l+(r-l)/2;if(t[m].cp<cp)l=m+1;else r=m;}return l<n&&t[l].cp==cp?&t[l]:0;}',
'#define FIND(t,cp) lookup(t,sizeof(t)/sizeof(t[0]),cp)',
'int direct_gfx_has_glyph(uint32_t cp){return FIND(body,cp)!=0;}',
'''/* The height is constant per face, except the empty 32 px space. */
const direct_gfx_glyph_t *panel_font_glyph_info(uint32_t cp,int size){
 const entry_t *g=0;const uint8_t *base=body_blob;
 unsigned height=20;
 if(size==32){g=FIND(headline32,cp);if(g){base=headline_blob;height=g->width?32:0;}}
 if(size==12){g=FIND(small12,cp);if(g){base=small_blob;height=12;}}
 if(size==22||size==24){g=FIND(large24,cp);if(g){base=large24_blob;height=24;}}
 if(!g)g=FIND(body,cp);
 if(!g)g=FIND(body,63);
 static direct_gfx_glyph_t metrics;
 metrics=(direct_gfx_glyph_t){g->width,height,(g->width+1)/2,g->advance,base+g->offset,4};
 return &metrics;
}

/* Decode one 4-bit glyph into the LCD owner's existing scratch buffer.
 * The first byte stores blank row counts above and below the ink. The
 * upper row is already in pixels. No heap, division or look-ahead. */
const direct_gfx_glyph_t *direct_gfx_glyph(uint32_t cp,int size){
 const direct_gfx_glyph_t *g=panel_font_glyph_info(cp,size);
 static direct_gfx_glyph_t decoded;
 static uint8_t pixels[512];
 static const uint8_t classes[16]={0,1,1,1,1,1,1,1,2,2,2,2,2,2,2,3};
 const uint8_t *at=g->data;
 unsigned first=*at>>4,stop=g->height-(*at++&15U);
 memset(pixels,0,first*g->stride);
 memset(pixels+stop*g->stride,0,(g->height-stop)*g->stride);
 unsigned state=at[0]|((unsigned)at[1]<<8);
 at+=2;
 for(unsigned y=first;y<stop;y++){
  uint8_t *row=pixels+y*g->stride;
  unsigned left=0,corner=0;
  for(unsigned x=0;x<g->stride;x++){
   unsigned above=y?(row-g->stride)[x]:0, byte=0;
   for(unsigned half=0;half<2;half++){
    unsigned upper=classes[(above>>4)&15U];
    unsigned context=16*left+4*corner+upper;
    const uint8_t *cdf=font_cdf[context];
    /* The two most common levels bypass the bounded interval search. */
    unsigned slot=state&255U,alpha=0;
    if(slot>=cdf[15])alpha=15;
    else if(slot>=cdf[1]){
     alpha=font_hint[context][slot>>4];
     while(cdf[alpha+1]<=slot)alpha++;
    }
    unsigned start=cdf[alpha],end=alpha==15?256U:cdf[alpha+1];
    state=(state>>8)*(end-start)+slot-start;
    if(state<256)state=(state<<8)|*at++;
    byte=(byte<<4)|alpha;
    left=classes[alpha];corner=upper;above<<=4;
   }
   row[x]=(uint8_t)byte;
  }
 }
 decoded=*g;decoded.data=pixels;
 return &decoded;
}''']
assert all(cp<=0xffff for cp in body)
(root/'main/panel_fonts.c').write_text('\n'.join(lines)+'\n',encoding='utf-8',newline='\r\n')
print(f'Generated {len(body)} MiSans body glyphs and {len(small) + len(large) + len(headline)} numeric glyphs')
