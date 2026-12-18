"""Build the offline theme comparison from real LVGL host test frames."""
import base64
from io import BytesIO
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
PAGES = (
    ("flow_zh", "能量流向", "上半圈显示当前功率占比。示例机型 6KU 的额定功率为 6.5 kW，光伏输入上限为 9 kW。电池下半圈显示电量。"),
    ("flow_status_zh", "系统状态", "查看告警、运行模式、电池连接和天气。"),
    ("lvgl_menu", "系统菜单", "绿色边框和底色共同标出当前选项。"),
    ("theme_groups_zh", "逆变器设置", "九类参数按原有顺序排列，上下选择，确认进入。"),
    ("theme_grid", "电网", "蓝色显示电网功率，左侧文字说明取电或馈电。"),
    ("theme_solar", "光伏", "金色显示光伏总功率，下方按输入通道排列。"),
    ("flow_battery_detail", "电池", "绿色显示充放电功率，按确认进入 BMS。"),
    ("theme_load", "负载", "紫色显示输出功率，电量、电压和电流列在下方。"),
    ("lvgl_bms", "电池状态", "电池电量以大字和进度条同步显示。"),
    ("lvgl_setting_reads", "参数列表", "当前行高亮，读取中和未返回的项目用灰色文字说明。"),
    ("lvgl_voltage_editor", "参数修改", "当前值与拟设值左右对照，待保存的数值和按键保持同色。"),
    ("lvgl_alarms", "故障告警", "红色标出故障，琥珀色标出告警。历史数据以灰色和文字区分。"),
)


def frame(name):
    with Image.open(ROOT / "tmp" / (name + ".ppm")) as image:
        assert image.size == (320, 240)
        png = BytesIO()
        image.save(png, "PNG")
        return "data:image/png;base64," + base64.b64encode(png.getvalue()).decode("ascii")


def build():
    cards = []
    for name, title, hint in PAGES:
        light = "theme_menu_light" if name == "lvgl_menu" else name + "_light"
        cards.append(f'<button data-hint="{hint}" aria-label="放大{title}">'
                     f'<img width="320" height="240" alt="{title}" '
                     f'data-light="{frame(light)}" data-dark="{frame(name)}"></button>')
    html = TEMPLATE.replace("<!--SCREENS-->", "\n".join(cards))
    (ROOT / "docs" / "panel-ui-baseline.html").write_text(html, encoding="utf-8")


TEMPLATE = """<!doctype html>
<html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>深浅主题对照 · CSERGY 面板</title>
<style>
*{box-sizing:border-box}
:root{--bg:#fff;--text:#102d32;--sub:#425f63;--mint:#00604c;--line:#b3ccc6;--face:#fff;--tint:#fff;--grid:#006799;--pv:#935300;--battery:#00674f;--load:#61479f}
:root.dark{--bg:#111a20;--text:#f0f7f8;--sub:#a8bccb;--mint:#53edc4;--line:#32414a;--face:#050507;--tint:#20333b;--grid:#56caff;--pv:#ffcb50;--battery:#53edc4;--load:#b4a5ff}
body{margin:0;background:var(--bg);color:var(--text);font-family:"Microsoft YaHei",sans-serif}
main{max-width:1416px;margin:auto;padding:32px 38px 24px}
header,footer,nav,.colors,.pair,span{display:flex;justify-content:space-between;align-items:center;gap:18px;flex-wrap:wrap}
header{margin-bottom:24px}h1{margin:0;font-size:32px;letter-spacing:3px;font-weight:600}
small{display:block;font:bold 12px/1.4 "Segoe UI",sans-serif;letter-spacing:2.5px;color:var(--mint);margin-bottom:3px}
.colors{gap:24px}span{gap:8px;font-size:14px}
i{width:28px;height:6px;background:var(--c);border-radius:3px}
button{font:inherit;color:inherit;cursor:pointer;padding:0;background:var(--face);border:0;border-radius:5px}
button:focus-visible,button:hover{outline:2px solid var(--mint)}
.pair{gap:4px;padding:4px;border-radius:9px;border:1px solid var(--line);background:var(--face)}
.pair button{font-size:15px;padding:8px 23px}
button[aria-pressed=true]{background:var(--mint);color:var(--face);font-weight:bold}
section{display:grid;grid-template-columns:repeat(4,1fr);gap:20px}
section button{overflow:hidden;outline:1px solid var(--line)}
img{width:100%;display:block;height:auto;image-rendering:pixelated}
footer{margin-top:23px;font-size:13px;color:var(--sub)}b{color:var(--mint)}
dialog{border:1px solid var(--line);padding:20px;max-width:min(96vw,682px);width:682px;background:var(--bg);border-radius:12px;color:var(--text)}
dialog::backdrop{background:#02090dc9}nav{margin-bottom:16px;gap:9px}
nav button{padding:6px 10px;font-size:14px;background:var(--tint)}
article{margin:15px 0 3px;color:var(--sub);font-size:15px;line-height:1.6}
nav strong{margin-right:auto}dialog img{max-height:65vh;object-fit:contain}
@media(max-width:1250px){section{grid-template-columns:repeat(3,1fr)}}
@media(max-width:930px){section{grid-template-columns:repeat(2,1fr)}main{padding:24px 16px}.colors{order:3;width:100%;gap:10px}}
@media(max-width:600px){section{grid-template-columns:1fr}main{max-width:400px}h1{font-size:25px}small{font-size:10px;letter-spacing:1.5px}nav strong{width:100%}footer{gap:6px}i{width:19px}.pair button{padding:7px 12px}nav button{padding:6px 8px}dialog{padding:13px}}
</style>
<main><header><div><small>CSERGY &nbsp; / &nbsp; PANEL UI</small><h1>薄荷晨光</h1></div>
<div class="colors"><span><i style="--c:var(--grid)"></i>电网</span><span><i style="--c:var(--pv)"></i>光伏</span><span><i style="--c:var(--battery)"></i>电池</span><span><i style="--c:var(--load)"></i>负载</span></div>
<div class="pair" role="group" aria-label="切换预览主题"><button id="light">浅色</button><button id="dark">深色</button></div></header>
<section><!--SCREENS--></section>
<footer><div>320 × 240 &nbsp; / &nbsp; LVGL 固件渲染 &nbsp; / &nbsp; 模拟数据</div>
<div>辅助设置　›　显示设置　›　主题　›　<b>浅色</b></div></footer></main>
<dialog aria-label="界面放大预览"><nav><strong></strong><button id="swap">看深色</button><button id="prev">← 上一张</button><button id="next">下一张 →</button><button id="close">关闭</button></nav><img alt=""><article></article></dialog>
<script>
const $=s=>document.querySelector(s), pages=[...document.querySelectorAll("section button")], d=$("dialog");
let at=0, dark=false;
function show(n){
  at=(n+pages.length)%pages.length;
  const page=pages[at],img=page.firstElementChild;
  $("strong").textContent=img.alt+"　"+(at+1)+" / "+pages.length;
  $("dialog img").src=img.src;
  $("dialog img").alt=img.alt;
  $("article").textContent=page.dataset.hint;
  if(!d.open)d.showModal();
}
function setTheme(night){
  dark=night;
  document.documentElement.classList.toggle("dark",night);
  $("h1").textContent=night?"薄荷夜色":"薄荷晨光";
  $("#light").setAttribute("aria-pressed",!night);
  $("#dark").setAttribute("aria-pressed",night);
  $("b").textContent=night?"深色":"浅色";
  $("#swap").textContent=night?"看浅色":"看深色";
  for(const page of pages){
    const img=page.firstElementChild;
    img.src=night?img.dataset.dark:img.dataset.light;
  }
  if(d.open)show(at);
}
$("#light").onclick=()=>setTheme(false);
$("#dark").onclick=()=>setTheme(true);
$("#swap").onclick=()=>setTheme(!dark);
pages.forEach((page,i)=>page.onclick=()=>show(i));
$("#prev").onclick=()=>show(at-1);
$("#next").onclick=()=>show(at+1);
$("#close").onclick=()=>d.close();
d.onkeydown=e=>{if(e.key==="ArrowRight")show(at+1);if(e.key==="ArrowLeft")show(at-1)};
d.onclick=e=>{if(e.target===d)d.close()};
setTheme(location.hash==="#dark");
</script></html>
"""

if __name__ == "__main__":
    build()
