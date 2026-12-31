#!/usr/bin/env python3
"""Build an offline viewer from synthetic cross-process rendering test results."""
from base64 import b64encode
from html import escape
from pathlib import Path
import json
import re
import struct

root = Path(__file__).resolve().parent.parent
target = root / 'target'
version = re.search(r'^version = "([^"]+)"', (root / 'Cargo.toml').read_text(), re.M)[1]
html = r'''<!DOCTYPE html><html lang="zh-CN"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><meta name="color-scheme" content="light">
<title>Luma Direct · 桌面文字对照</title>
<style>
*{box-sizing:border-box}html{background:#f6f7f9;font:15px/1.6 -apple-system,BlinkMacSystemFont,"Segoe UI","Microsoft YaHei",sans-serif;color:#1d212a}
body{max-width:1160px;margin:0 auto;padding:34px 30px 28px}header{display:flex;align-items:center;justify-content:space-between;gap:12px}
header strong{font-size:19px;letter-spacing:-.5px}header span,.muted,footer{font-size:13px;color:#575e6d}h1{font-size:clamp(24px,4vw,36px);line-height:1.22;letter-spacing:-.5px;margin:25px 0 8px}p{margin:0}
nav,.group,.caption,.range{display:flex;align-items:center;justify-content:space-between;gap:10px}nav{margin:26px 0 14px;flex-wrap:wrap}.group{background:#e7e9ee;border-radius:9px;padding:4px;gap:3px}
button{font:inherit;cursor:pointer;border:0;border-radius:6px;padding:5px 14px;color:inherit;background:transparent}button[aria-pressed=true]{background:white;box-shadow:0 1px 4px #0001;font-weight:600}button:focus-visible,input:focus-visible{outline:3px solid #619aff}
.stage{border-radius:15px;background:#161616;color:#fff;overflow:hidden}.caption{padding:14px 18px 12px;color:#c9ced7;font-size:14px;border-bottom:1px solid #fff2}.caption b{color:white}
canvas{width:100%;height:clamp(230px,36vh,405px);display:block;touch-action:none;cursor:ew-resize}
.range{padding:12px 18px 15px;gap:16px;color:#c5c9d4;font-size:13px;border-top:1px solid #fff2}input{width:100%;min-width:0;accent-color:#78b6ff;cursor:ew-resize}output{min-width:45px;text-align:right}
button:focus-visible,input:focus-visible{outline:2px solid #478af0;outline-offset:3px}table{border-spacing:0;border:1px solid #dce0e7;background:white;border-radius:14px;width:100%;overflow:hidden;margin:22px 0 14px;font-variant-numeric:tabular-nums}
td,th{text-align:right;padding:10px 18px;border-bottom:1px solid #e7e8ec}thead{font-size:13px;color:#626974;background:#fafbfc}tbody tr:last-of-type td{border-bottom:0}td:first-child,th:first-child{text-align:left}td b{color:#116459}
footer{margin-top:16px}footer p+p{margin-top:7px}.legend{display:flex;align-items:center;gap:12px}a{color:#1751a1;text-decoration-thickness:1px;text-underline-offset:3px}
@media(max-width:780px){
 body{padding:18px 13px}header{flex-wrap:wrap;gap:3px 10px}header strong{font-size:17px}
 h1{font-size:clamp(21px,6.1vw,28px);margin-top:18px}#intro{font-size:14px}
 nav{display:grid;grid-template-columns:1fr 1fr;gap:7px;margin:16px 0 10px}
 .group{gap:1px;padding:3px;min-width:0}#mode{grid-row:2;grid-column:1/-1}
 button{padding:7px 2px;font-size:13px;flex:1;white-space:nowrap}
 td,th{padding:8px 5px;font-size:12px}.caption{padding:11px;font-size:12px}.range{padding:11px;gap:9px}
}
</style>
<header><strong>Luma Direct &nbsp; @version</strong><span>Mac → Windows &nbsp; / &nbsp; <span id="size"></span></span></header>
<h1>同一字号下的文字清晰度</h1>
<p id="intro">拖动分界线，比较 1080p 和高密度桌面。三档的字号和窗口布局相同。</p>
<nav><div class="group" role="group" aria-label="传输分辨率" id="profiles"><button>1080p</button><button aria-pressed="true">2K</button><button>4K</button></div>
<div class="group" role="group" aria-label="画面对照" id="mode"><button>编码对比</button><button>采集源</button><button>增强后</button><button aria-pressed="true">同字号</button></div>
<div class="group" role="group" aria-label="放大倍数" id="zoom"><button>1 倍</button><button aria-pressed="true">2 倍</button><button>4 倍</button></div></nav>
<section class="stage">
<div class="caption"><b id="left">标准 H.264</b><b id="right">桌面原色增强</b></div>
<canvas aria-label="同一段中英文小字的画质比较"></canvas>
<div class="range"><span style="white-space:nowrap">分界线位置</span><input type="range" aria-label="分界线位置" min="0" max="100" value="48" id="position"><output for="position">48%</output></div>
</section>
<p class="muted" id="guide" style="margin:10px 0;min-height:24px"></p>
<table><thead><tr><th>传输设置</th><th>总帧数</th><th>原色一致帧</th><th>文字误差</th><th>丢帧</th></tr></thead>
<tbody></tbody></table>
<p class="muted"><span id="settings"></span>。表中数值取自完整序列。上图是第 102 帧，原色增强输出<span id="comparison"></span>。</p>
<footer><p>合成桌面固定为 1920 × 1080 点，文字为 12–14 点，包含双向滚动和移动光标。2K 和 4K 都用 3840 × 2160 像素绘制。2K 样片用 vImage 缩至传输尺寸。实际分享使用系统屏幕采集，缩放效果可能不同。Mac 对视频帧使用 VideoToolbox，对原色帧使用无损压缩。经本机 QUIC 传给隔离 Wine 环境中的 Windows 程序，在接收端用软件还原，再由 GDI 按原尺寸绘制。该图不包含 Windows 窗口缩放。每档均以每秒 60 帧为目标。对照图保留了每一档的实际输出像素。</p>
<p>「文字误差」是文字区域隔行采样的 RGB 通道平均绝对误差，范围 0 到 255，越低越好。「原色一致帧」逐像素核对整张画面的红、绿、蓝通道。码率是配置上限。游戏画面、真实网络和显卡驱动的表现需要另行实测。</p>
<p>查看完整 PNG &nbsp; <a download="original.png" id="source">原始画面</a> &nbsp; <a download="h264.png" id="old">H.264</a> &nbsp; <a download="enhanced.png" id="new">桌面原色</a></p></footer>
<script>
const samples=@samples;
const el=s=>document.querySelector(s), cv=el('canvas'), ctx=cv.getContext('2d'), slider=el('input');
let mode=3,zoom=2,ready=false,imgs=[],profile=1;
const base=new Image();base.src='data:image/png;base64,'+(samples[0].rgb||samples[0].source);
async function show(index){
 profile=index; ready=false;
 const s=samples[index];
 const images=[s.video,s.rgb||s.source,s.source].map(src=>{
   const p=new Image();p.src='data:image/png;base64,'+src;return p;
 });
 try{await Promise.all([...images,base].map(i=>i.decode()))}
 catch{if(profile===index)el('#comparison').textContent='无法载入样片，请重新打开本地对照页。';return}
 if(profile!==index)return;
 imgs=images;
 el('#size').textContent=s.w+' × '+s.h;
 el('#comparison').textContent=s.rgb?'仍有压缩误差':'与原图的 RGB 像素完全一致';
 el('#settings').textContent='两次测试的码率上限均为 '+s.cap+' Mbps';
 el('tbody').innerHTML=s.rows;
 ['#old','#new','#source'].forEach((id,i)=>{const a=el(id);a.href=images[i].src;a.download=s.w+'-'+['h264','enhanced','original'][i]+'.png'});
 ready=true;paint();
}
function paint(){
 if(!ready)return;
 const d=devicePixelRatio||1,W=cv.width=Math.round(cv.clientWidth*d),H=cv.height=Math.round(cv.clientHeight*d);
 const s=samples[profile],density=mode===3,split=mode===0||density;
 const {w,h}=density?samples[0]:s,factor=zoom;
 const origin=(span,frame,base)=>span>frame*factor?Math.floor((span-frame*factor)/2):-Math.min(base*factor,frame*factor-span);
 const x=origin(W,w,Math.round(218*w/1920)),y=origin(H,h,Math.round(155*w/1920));
 const pos=Math.round(W*Number(slider.value)/100);
 ctx.imageSmoothingEnabled=density;ctx.imageSmoothingQuality='high';
 function draw(i){ctx.drawImage(i===3?base:imgs[i],x,y,w*factor,h*factor)}
 draw(mode===1?2:1);
 if(split){
  ctx.save();ctx.beginPath();ctx.rect(0,0,pos,H);ctx.clip();draw(density?3:0);ctx.restore();
  ctx.fillStyle='#74bdff';ctx.fillRect(pos-1,0,2,H);
 }
 el('output').textContent=slider.value+'%';
 const label=['1080p','2K','4K'][profile];
 el('#left').textContent=['标准 H.264','Mac 采集源','Windows · 桌面原色','1080p · 基准'][mode];
 el('#right').textContent=density?label+' · '+(profile?'高密度':'同一基准'):mode===0?'桌面原色增强':'第 102 帧';
 el('#guide').textContent=density?
    (profile?'左右均为 Windows 原色增强后的画面。当前每个桌面点用 '+zoom+' 个屏幕像素显示，切换 2K 和 4K 可保持文字大小。':'当前左右是同一张 1080p 画面。选择 2K 或 4K 可查看高密度渲染。'):
    '当前以传输像素的 '+zoom+' 倍显示，选择「同字号」可在固定桌面布局下对比。';
 slider.disabled=!split;
 cv.style.cursor=split?'ew-resize':'default';
}
function select(id,call){
 const all=el(id).querySelectorAll('button');
 all.forEach((b,i)=>b.onclick=()=>{all.forEach(t=>t.setAttribute('aria-pressed',String(t===b)));call(i);paint()});
}
select('#profiles',show);select('#mode',i=>mode=i);select('#zoom',i=>zoom=[1,2,4][i]);
function drag(e){if(mode!==0&&mode!==3)return;slider.value=(e.clientX-cv.getBoundingClientRect().left)*100/cv.clientWidth;paint()}
cv.onpointerdown=e=>{cv.setPointerCapture(e.pointerId);drag(e)};cv.onpointermove=e=>{if(cv.hasPointerCapture(e.pointerId))drag(e)};
slider.oninput=paint;window.addEventListener('resize',paint);
show(profile);
</script></html>'''
samples = []
for width in (1920, 2560, 3840):
    height = width * 9 // 16
    folder = target / f'quality-{width}' / 'target'
    rows = []
    caps = set()
    for key, name in [('old', 'H.264'), ('new', '原色增强')]:
        stat = (folder / f'quality-{key}.txt').read_text().split()
        avc, rgb, err, readings, drops, cap = map(int, stat)
        assert avc + rgb == 180 and readings > 0 and not drops
        caps.add(cap)
        rows.append(f'<tr><td>{name}</td><td>{avc+rgb}</td><td>{rgb}</td>'
                    f'<td><b>{err/readings:.3f}</b></td><td>{drops}</td></tr>')
        print(f'{width}x{height} {key}: {cap} Mbps, {rgb} exact RGB, MAE {err/readings:.3f}')
    assert len(caps) == 1

    def png(key):
        data = (folder / f'quality-{key}.png').read_bytes()
        assert data.startswith(b'\x89PNG') and struct.unpack('>II', data[16:24]) == (width, height)
        return b64encode(data).decode()

    def pixels(key):
        data = (folder / f'quality-{key}.bgra').read_bytes()
        assert len(data) == width * height * 4
        return data

    a, b = pixels('source'), pixels('new')
    same = all(a[i::4] == b[i::4] for i in range(3))
    samples.append(dict(w=width, h=height, cap=caps.pop(), video=png('old'), source=png('source'),
                        rgb=None if same else png('new'), rows=''.join(rows)))
    print('Sample matches source:', same)
page = html.replace('@version', version).replace('@samples', json.dumps(samples, ensure_ascii=False))
notice = escape((root / 'LICENSE').read_text(encoding='utf-8'))
assert page.count('</footer>') == 1
page = page.replace('</footer>', '<details><summary>许可 · Luma Direct NC 1.0</summary>'
                    '<pre style="white-space:pre-wrap;overflow-wrap:anywhere">'
                    + notice + '</pre></details></footer>')
out = root / 'dist' / f'Luma-Direct-{version}-Quality.html'
out.parent.mkdir(exist_ok=True)
out.write_text(page)
print('Offline comparison:', out.name)
