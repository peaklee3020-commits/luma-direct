// The link is a capability. Keep it only in this page's memory, including
// through reconnects. A reload must start with the client's original link.
(() => {
'use strict';
const $ = id => document.getElementById(id);
function takeFragment() {
    const value = location.hash.slice(1);
    if (location.hash) history.replaceState(null, '', '/');
    return /^[0-9a-f]{64}$/i.test(value) ? value.toLowerCase() : '';
}
let token = takeFragment();
const view = $('viewer'), surface = $('surface');
let video = $('picture');
let detail = makeDetail(video,$('detailFrame'),view);
const connect = $('connect'), audio = new Audio(), encode = new TextEncoder();
const platform = /Mac|iPhone|iPad|iPod/.test(navigator.platform) ? 1 : 2;
const now = () => performance.now();
const clamp = (v, lo, hi) => Math.max(lo, Math.min(hi, v));
const flag = (b, value) => b.setAttribute('aria-pressed', String(value));
const icon = (b, name) => b.querySelector('use').setAttribute('href', '#' + name);
let info, active, retry, checking, recoveryDeadline, stopAt = 0, retryCount = 0, noticeTime, hideTime;
let sound = false, original = false, magnify = 1, offset = [0, 0], generation = 0;
const mac = 1;
const noPermission = '链接已停用或已被替换。请从共享端重新复制有效链接。';
const direct = '若使用代理，请将 ' + location.hostname + ' 设为直连。';
const unreachable = '无法访问共享端。请确认已开始共享，且 HTTPS 端口 49329 可达。' + direct;
const failed = 'WebRTC 连接失败。' + direct + '请检查共享端 UDP 49330–49337 和浏览器 H.264 支持。';
const occupied = '共享端已有会话，不会中断现有连接。页面会自动检查，空闲后请点击下方按钮连接。';
const recoveryTime = 35000;
class UserError extends Error {}
class InvalidLink extends UserError {}
class Busy extends UserError {}
$('host').textContent = location.hostname;
for (let i = 0; i < 32; i++) {
    const p = document.createElementNS('http://www.w3.org/2000/svg', 'path');
    const t = i / 31;
    p.setAttribute('d', 'M-5 ' + (35 + t * 97) + ' C115 ' + (28 + t * 46) +
        ' 118 ' + (161 - t * 108) + ' 236 85 S370 ' + (15 + 112 * t) + ' 480 ' + (43 + 66 * t));
    p.setAttribute('opacity', String(.13 + .24 * (1 - t)));
    $('wave').appendChild(p);
}
function alertMessage(text, waiting = false) {
    const message = $('message');
    message.hidden = !text;
    message.classList.toggle('busy', waiting);
    message.setAttribute('role', waiting ? 'status' : 'alert');
    if (message.textContent !== text) message.textContent = text;
}
function status(text, kind = '') {
    const indicator = $('indicator');
    if (indicator.textContent !== text) indicator.textContent = text;
    indicator.className = kind;
}
function button(text, disabled = false) {
    connect.querySelector('span').textContent = text;
    connect.disabled = disabled;
}
function notice(text) {
    clearTimeout(noticeTime);
    $('notice').hidden = !text;
    $('notice').textContent = text;
    noticeTime = setTimeout(() => $('notice').hidden = true, 2800);
}
function pending(text) {
    view.classList.toggle('waiting', !!text);
    $('hold').hidden = !text;
    $('hold').textContent = text;
}
function unavailable(message, expired = false) {
    info = null;
    $('link').textContent = '无法访问桌面';
    $('options').hidden = $('grant').hidden = true;
    $('host').textContent = location.hostname;
    status(expired ? '链接无效' : '未连接', 'error');
    alertMessage(message);
    button('重新验证链接', !token);
}
async function post(route, body, signal) {
    const abort = new AbortController();
    let failure = route === 'offer' ? '未收到共享端的 HTTPS 连接应答。' + direct : unreachable;
    const cancel = () => abort.abort();
    const timer = setTimeout(cancel, 9000);
    signal?.addEventListener('abort', cancel);
    try {
        const response = await fetch('/v1/' + route, {
            method:'POST', headers:{'Content-Type':'application/json',Authorization:'Bearer ' + token},
            credentials:'omit', mode:'same-origin', redirect:'error', cache:'no-store',
            // WebKit sends Origin: null for a no-referrer POST. Expose only
            // our root to this same origin, never the link fragment or query.
            referrer:location.origin + '/', referrerPolicy:'same-origin',
            body:JSON.stringify(body), signal:abort.signal
        });
        // A proxy can synthesize 403/409 or even a successful HTML page.
        // Only Luma's own response can change grant or occupancy state.
        failure = 'HTTPS 响应异常（HTTP ' + response.status + '）。请检查访问地址和代理。' + direct;
        if (!/^application\/json(?:\s*;|$)/i.test(response.headers.get('Content-Type') || ''))
            throw new UserError(failure);
        const data = await response.json();
        if (response.status === 400) {
            if (data?.error === 'invalid_origin')
                throw new UserError('浏览器的请求来源未通过验证（HTTP 400）。请用 Safari 或 Chrome 直接打开完整的 HTTPS 链接。');
            if (data?.error === 'invalid_content_type')
                throw new UserError('共享端不支持此请求类型（HTTP 400）。请重新打开链接，并检查代理是否改写了请求头。');
            if (data?.error === 'invalid_request')
                throw new UserError('共享端无法识别请求格式（HTTP 400）。请直接打开从共享端复制的完整链接。');
        }
        if (response.status === 403 && data?.error === 'invalid_link') throw new InvalidLink(noPermission);
        if (response.status === 409 && data?.error === 'busy' && route === 'offer') throw new Busy();
        if (response.status === 422 && data?.error === 'incompatible') throw new UserError(failed);
        if (!response.ok || typeof data?.viewOnly !== 'boolean' || typeof data.audio !== 'boolean'
            || (route === 'offer' ? typeof data.sdp !== 'string' || !/^v=0\r?\n/.test(data.sdp)
                : typeof data.name !== 'string' || !Number.isInteger(data.maxEdge)
                    || ![1,2].includes(data.platform) || typeof data.busy !== 'boolean'))
            throw new UserError(failure);
        return data;
    } catch (e) {
        throw e instanceof UserError ? e : new UserError(failure);
    } finally {
        clearTimeout(timer);
        signal?.removeEventListener('abort', cancel);
    }
}
function cancelCheck() {
    clearTimeout(retry);
    checking?.abort();
    checking = null;
}
function checkLater(ms) {
    clearTimeout(retry);
    retry = setTimeout(identify, ms);
}
// No offer is sent while a session is occupied. Only a previously playing
// stream may resume automatically, and only inside its recovery window.
function waitForHost(message = '') {
    info.busy = true;
    if (stopAt) {
        pending('共享端已有会话，空闲后将自动重连。可点击「断开」停止等待。');
    } else {
        status('已有会话', 'busy');
        alertMessage(message || occupied, true);
        button('等待共享端空闲', true);
    }
    checkLater(document.hidden && !stopAt ? 12000 : 2500);
}
function refreshWait() {
    if (info?.busy && !checking && !document.hidden) identify();
}
async function identify() {
    if (checking || active) return;
    clearTimeout(retry);
    if (!token) {
        unavailable('请从 Luma Direct 客户端复制完整的 HTTPS 访问链接，再在浏览器中打开。', true);
        return;
    }
    if (!window.isSecureContext || !window.RTCPeerConnection) {
        unavailable('请在支持 WebRTC 的浏览器中打开 HTTPS 链接。');
        return;
    }
    const request = checking = new AbortController();
    const waiting = !!info?.busy;
    const reconnecting = !!stopAt;
    if (!waiting && !reconnecting) {
        button('正在验证', true);
        alertMessage('');
        status('正在验证链接');
    }
    try {
        const result = await post('info', {}, request.signal);
        if (checking !== request) return;
        const previous = info;
        info = result;
        $('link').textContent = info.name;
        $('host').textContent = (info.platform === mac ? 'macOS' : 'Windows') + '   ·   ' + location.hostname;
        $('access').textContent = $('grant').textContent = info.viewOnly ? '仅查看' : '可控制';
        $('grant').hidden = $('options').hidden = false;
        const select = $('qualitySelect');
        const available = Math.max(1280, info.maxEdge);
        const display = Math.max(screen.width, screen.height) * (devicePixelRatio || 1);
        const target = Math.max(1920, Math.round(display));
        const choices = [];
        for (const option of select.options) {
            option.disabled = Number(option.value) > available;
            if (!option.disabled) choices.push(Number(option.value));
        }
        // Keep settings chosen while waiting, unless the host lowered its limit.
        if (!previous || !choices.includes(Number(select.value)))
            select.value = String(choices.find(n => n >= target) || choices[choices.length-1]);
        const qualityNote = $('qualityNote');
        qualityNote.textContent = info.platform === mac
            ? 'Mac 优先保留桌面布局，按需提高渲染分辨率。视频按所选上限传输。'
            : '2K 或 4K 会按需临时调整远端主屏，断开后恢复。';
        select.onchange = () => qualityNote.hidden = Number(select.value) < 2560;
        select.onchange();
        $('detailRow').hidden = !(info.detail && video.requestVideoFrameCallback && window.Worker);
        const fps = $('fps');
        fps.options[0].disabled = info.maxFps < 60;
        if (fps.options[0].disabled) fps.value = '30';
        else if (!previous) fps.value = '60';
        $('systemAudio').hidden = !info.audio;
        $('systemAudio').disabled = !info.audio;
        $('noAudio').hidden = !!info.audio;
        if (info.busy) { waitForHost(); return; }
        if (reconnecting) {
            if (now() >= stopAt) { recoveryExpired(); return; }
            pending('共享端已就绪，正在重连…');
            start(true);
            return;
        }
        status(waiting ? '共享端已空闲' : '链接已验证', 'ok');
        alertMessage('');
        button(info.viewOnly ? '查看桌面' : '连接桌面');
    } catch (e) {
        if (checking !== request) return;
        if (e instanceof InvalidLink) {
            if (reconnecting) finish(noPermission, true);
            else unavailable(noPermission, true);
        } else if (reconnecting) {
            pending('正在重新联系共享端… ' + direct);
            checkLater(2500);
        } else if (waiting) {
            status('正在重试', 'busy');
            alertMessage(unreachable + '页面会自动重试。', true);
            checkLater(document.hidden ? 12000 : 5000);
        } else unavailable(e.message);
    } finally {
        if (checking === request) checking = null;
    }
}
function send(payload) {
    if (active?.routes?.hold(payload)) return true;
    const dc = active?.dc;
    if (!dc || dc.readyState !== 'open') return false;
    // Don't let a queue of stale clicks build up on a stalled connection.
    if (dc.bufferedAmount > 65536) { fail(active, '输入通道拥塞'); return false; }
    try {
        dc.send(typeof payload === 'string' ? encode.encode(payload) : payload);
        return true;
    } catch { return false; }
}
// Only absolute pointer positions can supersede one another. Do not
// introduce a frame timer on a healthy connection. Preserve every button,
// scroll and key, along with the position immediately preceding it.
function flushPosition(s) {
    const point=s.latestPosition;
    s.latestPosition=null;
    if (point && active===s && canControl()) send(point);
}
function input(kind, x = 0, y = 0) {
    if (!active?.ready || active.readOnly || active.switching ||
        ((active.paused || active.handoff || active.frozen) && kind !== 6)) return;
    const s=active;
    if (kind===1 || kind===6) s.latestPosition=null;
    else flushPosition(s);
    if (s!==active) return;
    const d = new DataView(new ArrayBuffer(12));
    d.setUint32(0, kind);
    d.setInt32(4, x);
    d.setInt32(8, y);
    if (kind===1 && s.dc.onbufferedamountlow && s.dc.bufferedAmount>s.dc.bufferedAmountLowThreshold &&
        s.dc.bufferedAmount<=65536) s.latestPosition=d.buffer;
    else send(d.buffer);
}
// A fast tap can be up already by the time WebKit handles pointerdown.
// Without native capture, finish that same press even over another control.
const uncaptured=new Map();
function capture(target,id) {
    try {
        target.setPointerCapture(id);
        if (target.hasPointerCapture(id)) return;
    } catch {}
    uncaptured.set(id,target);
}
window.addEventListener('pointerdown',e=>uncaptured.delete(e.pointerId),true);
for (const type of ['pointermove','pointerup','pointercancel','lostpointercapture']) {
    window.addEventListener(type,e=>{
        const owner=uncaptured.get(e.pointerId);
        if (!owner) return;
        if (type!=='pointermove') uncaptured.delete(e.pointerId);
        if (e.composedPath().includes(owner)) return;
        e.stopPropagation();
        if (e.cancelable) e.preventDefault();
        owner['on'+type]?.(e);
    },true);
}
function release() {
    uncaptured.clear();
    held.clear();
    drag.clear();
    pointer = physicalPosition = null;
    deck.reset();
    mouse.reset();
    input(6);
}
// Display directories travel over the ordered control channel. Only the
// current session's IDs are selectable. Video and detail have separate
// timing, so a directory by itself cannot release input onto a new screen.
const screenTabs=$('displayTabs'), picker=$('displayPicker'), choices=picker.querySelector('select');
let drawnScreens='';
function readDirectory(data) {
    const d=new DataView(data);
    if (data.byteLength<32 || d.getUint32(0)!==0x4c445331) return;
    const revision=d.getUint32(4), current=d.getUint32(8), count=d.getUint32(12);
    if (!revision || count<1 || count>16 || data.byteLength!==16+16*count) return;
    const items=[];
    for (let i=16;i<data.byteLength;i+=16) {
        const id=d.getUint32(i), w=d.getUint32(i+4), h=d.getUint32(i+8), flags=d.getUint32(i+12);
        if (!id || w<16 || h<16 || w>65535 || h>65535 || flags>15 ||
            items.some(item=>item.id===id || (flags & item.flags & 1))) return;
        const kind=flags&2 ? '虚拟屏' : flags&1 ? '主屏' : '副屏';
        items.push({id,w,h,flags,kind});
    }
    const selected=items.find(item=>item.id===current);
    if (!selected) return;
    for (const item of items) {
        const same=items.filter(x=>x.kind===item.kind);
        item.name=item.kind+(same.length>1 ? same.indexOf(item)+1 : '');
    }
    return {revision,items,selected};
}
function screenMessage(...words) {
    const d=new DataView(new ArrayBuffer(4*words.length));
    words.forEach((n,i)=>d.setUint32(4*i,n));
    return send(d.buffer);
}
function drawScreens() {
    const s=active, items=s?.screens?.items || [];
    const multiple=items.length>1;
    screenTabs.hidden=!multiple;
    view.classList.toggle('multi',multiple);
    if (!multiple) {
        drawnScreens='';
        for (const button of screenTabs.querySelectorAll('button')) button.remove();
        choices.replaceChildren();
        return;
    }
    screenTabs.style.width=Math.min(330,items.length*66)+'px';
    const width=screenTabs.clientWidth;
    const overflow=width<items.length*54-3;
    const slots=overflow ? Math.max(0,Math.floor((width-34)/54)) : items.length;
    // A repeated directory must not disturb a focused tab or native picker.
    const key=[slots,s.shown,s.switching?.id,...items.map(d=>[d.id,d.w,d.h,d.flags])].join('/');
    if (drawnScreens===key) return;
    drawnScreens=key;
    // Keep current, requested, main and virtual screens within one tap
    // where possible. The native picker always lists every display.
    const order=new Set([s.switching?.id,s.shown,
        items.find(x=>x.flags&1)?.id,items.find(x=>x.flags&2)?.id,...items.map(x=>x.id)]);
    const visible=[...order].filter(id=>items.some(x=>x.id===id)).slice(0,slots);
    const old=new Map([...screenTabs.querySelectorAll('button')].map(b=>[+b.dataset.screen,b]));
    const options=[];
    screenTabs.setAttribute('aria-busy',String(!!s.switching));
    for (const item of items) {
        const current=item.id===s.shown, target=item.id===s.switching?.id;
        const title=item.name+' · 渲染源 '+item.w+' × '+item.h+(target?' · 切换中':current?' · 当前显示':'');
        if (overflow) options.push(new Option(title,item.id,false,current));
        if (!visible.includes(item.id)) continue;
        let b=old.get(item.id);
        if (!b) {
            b=document.createElement('button');
            b.dataset.screen=item.id;
            b.onclick=()=>selectScreen(item.id);
        }
        old.delete(item.id);
        b.disabled=!!s.switching || current;
        b.title=title;
        b.setAttribute('aria-label',title);
        flag(b,current);
        b.classList.toggle('switching',target);
        b.textContent=item.name+(target?'…':'');
        screenTabs.insertBefore(b,picker);
    }
    for (const b of old.values()) b.remove();
    picker.hidden=!overflow;
    choices.disabled=!!s.switching;
    choices.replaceChildren(...options);
}
new ResizeObserver(()=>{if (!screenTabs.hidden) drawScreens();}).observe(screenTabs);
choices.onchange=()=>selectScreen(Number(choices.value));
function selectScreen(id) {
    const s=active;
    if (!s?.ready || s.paused || s.switching || s.routes?.blocked() || document.hidden || id===s.shown ||
        !s.screens?.items.some(item=>item.id===id)) return;
    release();
    if (s!==active) return;
    detail.close();
    s.switching={id,started:now()};
    drawScreens();
    surface.focus({preventScroll:true});
    scheduleTools();
    if (!screenMessage(0x4c444331,s.screens.revision,id)) fail(s,failed);
}
function frameCount() {
    const q=video.getVideoPlaybackQuality?.();
    return q ? q.totalVideoFrames-q.droppedVideoFrames : video.currentTime;
}
function directory(s, screens) {
    const {revision,selected,items}=screens;
    const previous=s.screens;
    if (!previous) {
        s.shown=selected.id;
        if (selected.flags&4) notice('主屏保持原分辨率。可在 Windows 共享端安装虚拟显示驱动。');
        else if (selected.flags&8) notice('无法应用所选分辨率，正在使用远端主屏的实际分辨率。');
    } else if (revision!==previous.revision) {
        if (!s.switching) release();
        if (s!==active) return;
        detail.close();
        if (s.switching && s.switching.id!==selected.id) notice('所选屏幕不可用，正在恢复画面。');
        s.switching={id:selected.id,started:now(),frame:frameCount(),waiting:true};
    } else {
        if (selected.id!==previous.selected.id) return;
        // A display can be unplugged before the host takes our request.
        if (s.switching && !items.some(item=>item.id===s.switching.id)) {
            s.switching=null;
            notice('所选屏幕已断开，继续显示当前屏幕。');
        }
    }
    s.screens=screens;
    drawScreens();
    if (!previous || revision===previous.revision || document.hidden) {
        // A duplicate directory gets its own reply. Do not discard the
        // original outstanding ACK until a fresh frame has been presented.
        if (s.switching?.waiting && revision!==previous.revision) s.switching.ack=true;
        if (!screenMessage(0x4c444131,revision)) fail(s,failed);
    }
}
function screenFrame(s, meta) {
    const change=s.switching;
    if (!change?.waiting || document.hidden || s.paused) return;
    if (meta ? meta.presentationTime<change.started : frameCount()<=change.frame) return;
    if (!change.ack && !screenMessage(0x4c444131,s.screens.revision)) { fail(s,failed); return; }
    s.shown=change.id;
    s.switching=null;
    drawScreens();
    layout(true);
}
function dispose(s, intentional) {
    if (!s) return;
    // release() and BYE share the normal data channel. A full queue can
    // synchronously call fail() while an intentional close is in progress.
    s.closing = true;
    if (intentional) {
        release();
        send('BYE');
    }
    active = null;
    drawScreens();
    detail.close();
    deck.access(false);
    mouse.access(false);
    s.abort.abort();
    s.routes?.close();
    s.handoff?.remove();
    clearTimeout(s.handoffDeadline);
    clearTimeout(s.frozenDeadline);
    clearInterval(s.tick);
    clearTimeout(s.deadline);
    if (s.frameId) video.cancelVideoFrameCallback(s.frameId);
    s.latestPosition=null;
    s.dc.onbufferedamountlow = s.dc.onclose = s.dc.onmessage = s.dc.onopen = null;
    s.pc.ontrack = s.pc.onconnectionstatechange = null;
    s.dc.close();
    // Give the BYE a chance to travel before closing the underlying transport.
    if (intentional) setTimeout(() => s.pc.close(), 160);
    else s.pc.close();
    video.srcObject = audio.srcObject = null;
    uncaptured.clear();
    held.clear();
    drag.clear();
    pointer = physicalPosition = null;
}
function finish(message = '', invalid = false, leaving = false) {
    generation++;
    cancelCheck();
    clearTimeout(recoveryDeadline);
    if (stopAt && info?.busy) info = null;
    stopAt = 0;
    retryCount = 0;
    dispose(active, true);
    if (document.fullscreenElement) document.exitFullscreen().catch(() => {});
    view.hidden = true;
    $('home').hidden = false;
    pending('');
    notice('');
    if (leaving) return;
    if (invalid) unavailable(message, true);
    else if (info?.busy) waitForHost(message);
    else {
        button(!info ? '重新验证链接' : info.viewOnly ? '查看桌面' : '连接桌面');
        status('已断开');
        alertMessage(message);
    }
}
function recoveryExpired() {
    if (!stopAt) return;
    finish(info?.busy ? '共享端仍有会话，自动重连已停止。' : '重连超时。' + failed);
}
function fail(s, message) {
    if (s !== active || s.closing) return;
    const retryable = s?.ready || stopAt;
    dispose(s, false);
    if (!retryable) { finish(message); return; }
    if (!stopAt) {
        stopAt = now() + recoveryTime;
        recoveryDeadline = setTimeout(recoveryExpired, recoveryTime);
    }
    const delay = Math.min(4200, 900 + 500 * retryCount++);
    $('stats').replaceChildren();
    pending('连接中断，正在重连 · ' + retryCount);
    if (now() + delay < stopAt) checkLater(delay);
}
function ready(s) {
    if (s !== active || s.ready || !s.playing || s.dc.readyState !== 'open') return;
    s.ready = true;
    s.routes?.presented();
    s.lastPong = now();
    clearTimeout(s.deadline);
    clearTimeout(recoveryDeadline);
    stopAt = retryCount = 0;
    pending('');
    mouse.access(!s.readOnly);
    deck.access(!s.readOnly,info.platform===mac);
    layout();
    surface.focus({preventScroll:true});
    scheduleTools();
}
function deliveredPicture(s) {
    if (!s.frozen || s.handoff || document.hidden) return;
    clearTimeout(s.frozenDeadline);
    s.frozen=false;
    if (now()-s.lastPong<2600) {
        s.paused=false;
        pending('');
    }
}
function waitPicture(s) {
    clearTimeout(s.frozenDeadline);
    s.frozenDeadline=setTimeout(()=>{
        if (s===active && s.frozen && !s.handoff && !document.hidden) fail(s,failed);
    },7500);
}
function frame(s) {
    if (!video.requestVideoFrameCallback) return;
    const element=video;
    s.frameId = element.requestVideoFrameCallback((_, meta) => {
        if (s !== active || s.handoff || element!==video) return;
        s.presented = meta.presentedFrames;
        deliveredPicture(s);
        if (s.switching) screenFrame(s,meta);
        if (s !== active) return;
        if (s.detail && !s.switching) detail.frame(meta.rtpTimestamp);
        s.playing = true;
        ready(s);
        frame(s);
    });
}
// Keep the current picture visible until the next decoder actually has
// pixels. The extra muted element only lives during this short handover.
function nextPicture(track, complete, failed) {
    const element=document.createElement('video');
    element.muted=element.autoplay=element.playsInline=element.disablePictureInPicture=true;
    element.className='web-preview';
    element.setAttribute('aria-hidden','true');
    let finished=false;
    function loaded() {
        if (finished || !element.videoWidth || element.readyState<2) return;
        finished=true;
        complete();
    }
    element.addEventListener('loadeddata',loaded,{once:true});
    element.addEventListener('playing',loaded,{once:true});
    element.srcObject=new MediaStream([track.track]);
    surface.appendChild(element);
    element.play().catch(()=>{if (!finished) failed();});
    return {
        element,
        remove() {
            finished=true;
            element.srcObject=null;
            element.remove();
        }
    };
}
function multipath(s,withAudio) {
    const original=s.pc.ontrack;
    function swap(preview) {
        if (s!==active) {preview.remove();return;}
        const next=preview.element, old=video;
        clearTimeout(s.handoffDeadline);
        clearTimeout(s.frozenDeadline);
        s.frozen=false;
        s.previous=null;
        if (s.frameId) old.cancelVideoFrameCallback(s.frameId);
        detail.close();
        old.removeAttribute('id');
        next.style.cssText=old.style.cssText;
        next.className='';
        next.removeAttribute('aria-hidden');
        next.id='picture';
        old.replaceWith(next);
        video=next;
        old.srcObject=null;
        detail=makeDetail(video,$('detailFrame'),view);
        observePicture(video);
        s.frameId=0;
        frame(s);
        layout();
        s.playing=true;
        s.paused=false;
        pending('');
        ready(s);
    }
    function track(link,event) {
        if (s!==active) return;
        if (!s.handoff || event.track.kind==='audio') { original(event);return; }
        if (s.handoff.element) return;
        const next=s.handoff=nextPicture(link.video,()=>{
            if (s.handoff!==next) return;
            s.handoff=null;
            swap(next);
        },()=>fail(s,failed));
    }
    function present(link,preview,changed,forced) {
        if (s!==active) {preview?.remove();return;}
        s.previous=null;
        s.rtt=null;
        s.lastPong=now();
        if (link.audio) original(link.audio);
        if (!changed) {
            if (link.video) original(link.video);
            return;
        }
        s.handoff?.remove();
        s.handoff=null;
        clearTimeout(s.handoffDeadline);
        clearTimeout(s.frozenDeadline);
        s.presented=0;
        if (forced) release();
        if (preview) swap(preview);
        else {
            // A hard failure can preempt the normal keyframe handshake.
            // Retain the last good image, but never act on a stale view.
            s.paused=true;
            s.playing=false;
            if (s.frameId) video.cancelVideoFrameCallback(s.frameId);
            s.frameId=0;
            s.handoff={remove(){}};
            s.handoffDeadline=setTimeout(()=>{
                if (s===active && s.handoff) fail(s,failed);
            },7500);
            if (link.video) track(link,link.video);
        }
        if (s===active) send('KEY');
    }
    return makeWebPaths(s,withAudio,info.stun===true,{
        current:()=>s===active && !s.closing,
        canSwap:rescue=>(rescue || s.ready && !s.paused) && !s.handoff && !s.switching && !document.hidden,
        frames:()=>document.hidden || s.handoff || s.switching ? 0xffffffff :
            (video.requestVideoFrameCallback ? s.presented : Math.trunc(frameCount()*1000))>>>0,
        stalled:()=>{
            if (s.frozen || s.handoff || s.switching || document.hidden) return;
            pauseInput(s);
            if (s!==active) return;
            s.frozen=true;
            waitPicture(s);
        },
        flush:()=>flushPosition(s), prepare:nextPicture, ready:()=>ready(s), lost:()=>fail(s,failed),
        message:s.dc.onmessage, present, track, send, release
    });
}
async function start(reconnecting = false) {
    if (!info || info.busy || active || (reconnecting && !stopAt)) return;
    const id = ++generation;
    const withAudio = !!info.audio && $('systemAudio').checked;
    let s;
    try {
        if (!reconnecting) {
            sound = withAudio;
            original = false;
            magnify = 1;
            flag($('zoom'), false);
            alertMessage('');
            pending('正在建立加密连接…');
        }
        $('home').hidden = true;
        view.hidden = false;
        $('name').textContent = info.name;
        $('stats').replaceChildren();
        const pc = new RTCPeerConnection({iceServers:[],bundlePolicy:'max-bundle'});
        pc.addTransceiver('video', {direction:'recvonly'});
        if (withAudio) pc.addTransceiver('audio', {direction:'recvonly'});
        const dc = pc.createDataChannel('input', {ordered:true});
        dc.binaryType = 'arraybuffer';
        s = active = {pc,dc, abort:new AbortController(), ready:false, readOnly:true, playing:false,
            presented:0, paused:false, previous:null, lastPong:now(), ping:0, rtt:null, ticking:null};
        s.deadline = setTimeout(() => fail(s,failed), 18000);
        $('ime').hidden = $('apps').hidden = info.viewOnly;
        $('mute').hidden = !withAudio;
        setSound(sound);
        pc.ontrack = event => {
            if (active !== s) return;
            const track = event.track, media = track.kind === 'video' ? video : audio;
            const r = event.receiver;
            try { if ('playoutDelayHint' in r) r.playoutDelayHint = 0; } catch {}
            try { if ('jitterBufferTarget' in r) r.jitterBufferTarget = 0; } catch {}
            media.srcObject = new MediaStream([track]);
            media.play().catch(() => {
                if (s !== active || media !== audio) return;
                setSound(false);
                notice('点击工具栏的声音按钮以播放音频');
            });
        };
        pc.onconnectionstatechange = () => {
            if (s !== active) return;
            if (pc.connectionState === 'failed') fail(s, failed);
            if (pc.connectionState === 'disconnected') {
                pauseInput(s);
            }
            if (pc.connectionState === 'connected' && s.ready) {
                s.paused = false;
                pending('');
                send('KEY');
            }
        };
        if ('onbufferedamountlow' in dc) {
            dc.bufferedAmountLowThreshold=128;
            dc.onbufferedamountlow=()=>flushPosition(s);
        }
        dc.onopen = () => ready(s);
        dc.onmessage = e => {
            if (active !== s || !(e.data instanceof ArrayBuffer)) return;
            if (e.data.byteLength===8 && new DataView(e.data).getUint32(0)===0x4c445431) {
                // Echo the sender's opaque pacing sample only on this peer.
                if (dc.readyState==='open' && dc.bufferedAmount<1024) send(e.data);
                return;
            }
            if (e.data.byteLength > 16) {
                const screens=readDirectory(e.data);
                if (screens) directory(s,screens);
                else if (s.detail && s.ready && !s.paused && !s.switching) detail.packet(e.data);
                return;
            }
            const msg = new TextDecoder().decode(e.data);
            if (msg === 'BYE') { finish('共享端已结束会话。'); return; }
            if (msg === 'PONG') {
                s.lastPong = now();
                s.rtt = Math.max(1, Math.round(s.lastPong - s.ping));
                if (s.ready && s.paused && !s.handoff && !s.frozen) {
                    s.paused = false;
                    pending('');
                    send('KEY');
                }
            }
        };
        dc.onclose = () => fail(s, failed);
        if (info.paths===1) s.routes=multipath(s,withAudio);
        const offer = await pc.createOffer();
        if (s !== active) return;
        await pc.setLocalDescription(offer);
        if (s !== active) return;
        const alternative=s.routes ? await s.routes.initial() : null;
        if (s!==active) return;
        const answer = await post('offer', {
            paths:s.routes ? 1 : 0, direct:alternative,
            sdp:pc.localDescription.sdp, platform, audio:withAudio, displays:true,
            detail:!$('detailRow').hidden && $('textDetail').checked,
            edge:Number($('qualitySelect').value), fps:Number($('fps').value)
        }, s.abort.signal);
        if (s !== active) return;
        s.detail = !!answer.detail;
        s.readOnly = answer.viewOnly;
        $('access').textContent = answer.viewOnly ? '仅查看' : '可控制';
        $('apps').hidden = $('ime').hidden = answer.viewOnly;
        $('mute').hidden = !answer.audio;
        $('more').hidden = answer.viewOnly && !answer.audio;
        clearTimeout(s.deadline);
        s.deadline = setTimeout(() => fail(s,failed), 15000);
        s.tick = setInterval(() => measure(s), 1000);
        frame(s);
        if (s.routes) await s.routes.answer(answer);
        else await pc.setRemoteDescription({type:'answer',sdp:answer.sdp});
    } catch (e) {
        if (id !== generation) return;
        if (!s) { finish(failed); return; }
        if (s !== active) return;
        if (e instanceof Busy) {
            dispose(s, false);
            info.busy = true;
            if (reconnecting) waitForHost();
            else finish();
        } else if (e instanceof InvalidLink) finish(e.message, true);
        else fail(s, e instanceof UserError ? e.message : failed);
    }
}
function setSound(enabled) {
    sound = enabled;
    audio.muted = !sound;
    icon($('mute'), sound ? 'sound' : 'silent');
    $('mute').title = sound ? '关闭声音 (F10)' : '开启声音 (F10)';
    flag($('mute'), sound);
    if (sound && audio.srcObject) audio.play().catch(() => setSound(false));
}
function pauseInput(s) {
    if (s.paused || !s.ready) return;
    release();
    if (active !== s) return;
    detail.clear();
    s.paused = true;
    pending('网络不稳定，已暂停操作，正在恢复…');
}
// Keep the compact toolbar at its existing width. The full source and video
// sizes are available on hover and via the same 1:1 control on touchscreens.
function resolutionText() {
    const s = active, screen = s?.screens?.selected;
    if (!s?.ready || s.switching || !video.videoWidth || !video.videoHeight) return '';
    const received = '视频 ' + video.videoWidth + '×' + video.videoHeight;
    if (!screen || screen.id !== s.shown) return received;
    return '渲染源 ' + screen.w + '×' + screen.h + ' · ' + received;
}
function showStats(values,latency) {
    const stats=$('stats');
    while (stats.children.length<values.length) stats.appendChild(document.createElement('span'));
    values.forEach((text,index)=>{
        const span=stats.children[index];
        if (span.textContent!==text) span.textContent=text;
        if (index===0) span.title=resolutionText();
        if (index===1 || index===2) span.title=latency;
    });
}
$('stats').onclick=()=>{
    const summary=$('stats').children[2]?.title;
    if (summary) notice(summary);
};
async function measure(s) {
    if (s !== active) return;
    let measured;
    try {
        if (s.ready && !document.hidden && now() - s.lastPong > 9500) {
            fail(s, '网络中断');
            return;
        }
        if (s.ready && !document.hidden && now() - s.lastPong > 2600) pauseInput(s);
        if (s.switching && !document.hidden && now()-s.switching.started>12000) {
            fail(s,'切换屏幕超时');
            return;
        }
        if (s.dc.readyState === 'open') {
            if (!s.playing || s.switching?.waiting || s.handoff || s.frozen) send('KEY');
            s.ping = now();
            send('PING');
        }
        // A preview can decode while the old picture is still visible.
        // Do not count preview frames as displayed after the transfer.
        if (s.handoff || s.switching || document.hidden || !s.ready ||
            (video.requestVideoFrameCallback && !s.presented)) {
            s.previous=null;
            return;
        }
        const peer=s.pc, player=video;
        if (s.ticking===peer || s!==active) return;
        measured=s.ticking=peer;
        const report = await peer.getStats();
        if (peer!==s.pc || player!==video || s!==active || s.handoff || s.switching || document.hidden) return;
        let v, pair, selected;
        report.forEach(r => {
            if (r.type==='transport' && r.selectedCandidatePairId) selected=report.get(r.selectedCandidatePairId);
            if (r.type === 'inbound-rtp' && (r.kind || r.mediaType) === 'video') v = r;
            if (r.type === 'candidate-pair' && r.nominated && r.state === 'succeeded') pair = r;
        });
        if (selected) pair=selected;
        if (!v) return;
        const sample = {
            time:now(), shown:video.requestVideoFrameCallback ? s.presented :
                (video.getVideoPlaybackQuality ? frameCount() : v.framesDecoded),
            decoded:v.framesDecoded || 0, bytes:v.bytesReceived || 0, work:v.totalDecodeTime,
            processing:v.totalProcessingDelay, id:v.id
        };
        const p = s.previous;
        s.previous = sample;
        if (!p || !s.ready || p.id!==v.id) return;
        const elapsed = Math.max(1, sample.time - p.time);
        const rate = delta => clamp(Math.round(delta * 1000 / elapsed), 0, 1000);
        const fps = rate(sample.shown-p.shown), decoded = rate(sample.decoded-p.decoded);
        const frames=sample.decoded-p.decoded;
        const average=(total,last)=>frames>0 && total>=last ? (total-last)*1000/frames : null;
        const decode=average(sample.work,p.work);
        const processing=average(sample.processing,p.processing);
        const us=(decode ?? 0)*1000;
        const mbps = Math.max(0, (sample.bytes-p.bytes)*.008/elapsed);
        const rtt = pair?.currentRoundTripTime ? Math.max(1,Math.round(pair.currentRoundTripTime*1000)) : s.rtt;
        // Processing includes decode. Neither number measures the return
        // path from an input, so never add them to the network round trip.
        const detail=['网络往返 '+(rtt ?? '–')+' ms'];
        if (s.route!==undefined)
            detail.unshift(s.route===1?'局域网 UDP 直连':s.route===3?'公网 UDP 直连':'原地址 · WebRTC');
        if (processing!==null) detail.push('接收至解码 '+processing.toFixed(1)+' ms');
        if (decode!==null) detail.push((processing===null?'':'其中')+'解码用时 '+decode.toFixed(1)+' ms');
        showStats([video.videoWidth + ' × ' + video.videoHeight, fps + ' FPS',
            (rtt ?? '–') + ' ms', mbps.toFixed(1) + ' Mbps'],detail.join(' · '));
        const d = new DataView(new ArrayBuffer(20));
        [0x4c445031, fps, 0, decoded, clamp(Math.round(us),0,10000000)].forEach((x,i) => d.setUint32(4*i,x));
        send(d.buffer);
        if (!decoded && sample.bytes > p.bytes && !document.hidden) send('KEY');
    } catch { /* A closing RTCPeerConnection may reject getStats(). */ }
    finally { if (measured && s.ticking===measured) s.ticking=null; }
}

function layout(reset = false) {
    const w = video.videoWidth, h = video.videoHeight;
    if (!w || !h || view.hidden) return;
    const sw = surface.clientWidth, sh = surface.clientHeight;
    const scale = original ? 1/(devicePixelRatio || 1) : Math.min(sw/w,sh/h)*magnify;
    const size = [w*scale,h*scale], space = [sw,sh];
    if (reset || (!original && magnify===1)) offset = [0,0];
    const position = size.map((length,i) => {
        const limit = Math.max(0,(length-space[i])/2);
        offset[i] = clamp(offset[i],-limit,limit);
        return Math.round(((space[i]-length)/2+offset[i]) * devicePixelRatio) / devicePixelRatio;
    });
    video.style.width = size[0]+'px';
    video.style.height = size[1]+'px';
    video.style.left = position[0]+'px';
    video.style.top = position[1]+'px';
    $('detailFrame').style.cssText = video.style.cssText;
    mouse.locate();
}
function pixelMode() {
    original = magnify===1 && !original;
    magnify = 1;
    flag($('zoom'),original);
    layout(true);
    const message = [original ? '原始像素' : '适应窗口', resolutionText()];
    if (original && (video.clientWidth > surface.clientWidth || video.clientHeight > surface.clientHeight))
        message.push(navigator.maxTouchPoints ? active?.readOnly ? '单指平移，双指缩放' : '单指移鼠标，双指滚动或缩放' : '按住 Alt 滚轮移动视口，按住 Shift 可横移');
    notice(message.filter(Boolean).join(' · '));
}
function scheduleTools() {
    clearTimeout(hideTime);
    view.classList.remove('quiet');
    $('showTools').hidden = true;
    if (view.classList.contains('full')) {
        hideTime = setTimeout(() => {
            deck.menu(false);
            view.classList.add('quiet');
            $('showTools').hidden = false;
        },2600);
    }
}
async function fullscreen() {
    try {
        if (document.fullscreenElement) await document.exitFullscreen();
        else await view.requestFullscreen();
    } catch { notice('此浏览器暂不支持全屏'); }
}
document.addEventListener('fullscreenchange', () => {
    const full = !!document.fullscreenElement;
    view.classList.toggle('full',full);
    icon($('full'),full ? 'collapse' : 'expand');
    scheduleTools();
    layout(true);
});
$('showTools').onpointerenter = $('showTools').onclick = scheduleTools;
view.querySelector('nav').onpointermove = scheduleTools;
window.addEventListener('resize', () => layout());
function observePicture(element) {
    element.addEventListener('resize', () => {if (video===element) layout(true);});
    element.addEventListener('playing', () => {
        if (element!==video || !active || video.requestVideoFrameCallback || !video.videoWidth) return;
        active.playing = true;
        ready(active);
    });
    element.addEventListener('timeupdate',()=>{
        if (element!==video || !active || video.requestVideoFrameCallback) return;
        deliveredPicture(active);
        if (active.switching) screenFrame(active);
    });
}
observePicture(video);
const held = new Set(), drag = new Set();
let pointer = null, physicalPosition = null;
function move(e, force = false) {
    if (!canControl() || !video.videoWidth) return false;
    const r = video.getBoundingClientRect();
    if (r.width <= 0 || r.height <= 0) return false;
    const x = (e.clientX - r.left) / r.width;
    const y = (e.clientY - r.top) / r.height;
    if (!force && (x<0 || y<0 || x>1 || y>1)) return false;
    const px=Math.round(clamp(x,0,1)*65535), py=Math.round(clamp(y,0,1)*65535);
    // A move between down and up is a drag on macOS, even if delta = 0.
    // Keep the last genuine drag position, including a changed up position.
    if (drag.size && physicalPosition && physicalPosition.x===px && physicalPosition.y===py) return true;
    physicalPosition={x:px,y:py};
    mouse.point(x,y,false);
    input(1,px,py);
    return true;
}
surface.addEventListener('contextmenu', e => e.preventDefault());
surface.addEventListener('auxclick', e => e.preventDefault());
const mouseButton = [1,3,2,4,5];
function buttonChange(e,down) {
    const which = mouseButton[e.button];
    if (!which || drag.has(which) === down) return;
    // Never strand a pressed button if the video is resized or temporarily
    // unavailable when the pointer comes up.
    if (down) {
        if (!move(e)) return;
        drag.add(which);
    } else {
        move(e,true);
        drag.delete(which);
    }
    mouse.physical(which,down);
}
function anchor(p) {
    const box=video.getBoundingClientRect();
    return {width:box.width,x:(p.x-box.left)/box.width,y:(p.y-box.top)/box.height,cx:p.x,cy:p.y};
}
function zoomAt(point,ratio) {
    const box=surface.getBoundingClientRect();
    const width=Math.min(box.width,video.videoWidth*box.height/video.videoHeight);
    if (!width || !point.width) return;
    original=false;
    magnify=clamp(point.width*ratio/width,1,8);
    const w=width*magnify, h=w*video.videoHeight/video.videoWidth;
    offset=[point.cx-box.left-box.width/2+(.5-point.x)*w,point.cy-box.top-box.height/2+(.5-point.y)*h];
    flag($('zoom'),magnify>1);
    layout();
}
function pan(dx,dy) {
    if (!active?.readOnly || (!original && magnify===1)) return;
    offset[0]+=dx;
    offset[1]+=dy;
    layout();
}
function revealPoint(x,y) {
    if (!original && magnify===1) return;
    const locate = (value,space)=>clamp(value,24,space-24)-value;
    const dx=locate(video.offsetLeft+x*video.clientWidth,surface.clientWidth);
    const dy=locate(video.offsetTop+y*video.clientHeight,surface.clientHeight);
    if (dx===0 && dy===0) return;
    offset[0]+=dx;
    offset[1]+=dy;
    layout();
}
surface.onpointerdown = e => {
    if (active?.switching) return;
    if (e.pointerType==='touch') {
        if (!active?.ready || active.paused || !video.videoWidth) return;
        e.preventDefault();
        surface.focus({preventScroll:true});
        capture(surface,e.pointerId);
        mouse.show();
        mouse.gesture.down(e);
        return;
    }
    if (!e.isPrimary || !canControl() || !mouseButton[e.button]) return;
    e.preventDefault();
    surface.focus({preventScroll:true});
    buttonChange(e,true);
    if (!drag.size) return;
    pointer=e.pointerId;
    capture(surface,pointer);
};
surface.onpointerup = e => {
    if (e.pointerType==='touch') {mouse.gesture.up(e);return;}
    if (pointer!==e.pointerId) return;
    buttonChange(e,false);
    if (drag.size) release();
    pointer = physicalPosition = null;
};
// Capture can fail or end if the page changes layout mid-drag.
window.addEventListener('pointerup',e=>{
    if (pointer===e.pointerId && drag.size && e.pointerType!=='touch') surface.onpointerup(e);
});
surface.onpointermove = e => {
    if (e.pointerType==='touch') {mouse.gesture.move(e);return;}
    if (!e.isPrimary) return;
    if (e.clientY < 5) scheduleTools();
    // A second mouse button while the first is held is a pointermove.
    if (pointer===e.pointerId && e.button>=0 && e.pointerType==='mouse') {
        const mask=[1,4,2,8,16][e.button];
        if (mask && drag.has(mouseButton[e.button])!==!!(e.buttons & mask)) {
            buttonChange(e,!!(e.buttons & mask));
            return;
        }
    }
    move(e,drag.size>0);
};
surface.onpointercancel = release;
surface.onlostpointercapture = e => {
    if (mouse.gesture.has(e.pointerId) || (pointer === e.pointerId && drag.size)) release();
};
surface.onpointerleave = e => {
    if (canControl() && e.pointerType!=='touch' && !drag.size) mouse.show();
};
surface.addEventListener('wheel', e => {
    e.preventDefault();
    const unit = e.deltaMode === 1 ? 40 : e.deltaMode === 2 ? surface.clientHeight : 1;
    if ((original || magnify>1) && (e.altKey || active?.readOnly)) {
        offset[0] -= (e.deltaX + (e.shiftKey ? e.deltaY : 0))*unit;
        if (!e.shiftKey) offset[1] -= e.deltaY*unit;
        layout();
    } else if (move(e)) {
        mouse.gesture.external();
        const steps = d => clamp(Math.round(d*unit*1.2),-12000,12000);
        input(4,steps(e.deltaX),steps(-e.deltaY));
    }
},{passive:false});
const codes = new Map();
function keys(start, ordered) {
    ordered.split(' ').forEach((code,i) => { if (code !== '_') codes.set(code,start+i); });
}
for (let i = 0; i < 26; i++) codes.set('Key'+String.fromCharCode(65+i),4+i);
for (let i = 1; i <= 10; i++) codes.set('Digit'+(i%10),29+i);
for (let i = 1; i <= 24; i++) codes.set('F'+i,i<=12 ? 57+i : 91+i);
keys(40,'Enter Escape Backspace Tab Space Minus Equal BracketLeft BracketRight Backslash _ Semicolon Quote Backquote Comma Period Slash CapsLock');
keys(70,'PrintScreen ScrollLock Pause Insert Home PageUp Delete End PageDown ArrowRight ArrowLeft ArrowDown ArrowUp');
keys(83,'NumLock NumpadDivide NumpadMultiply NumpadSubtract NumpadAdd NumpadEnter Numpad1 Numpad2 Numpad3 Numpad4 Numpad5 Numpad6 Numpad7 Numpad8 Numpad9 Numpad0 NumpadDecimal IntlBackslash ContextMenu Power NumpadEqual');
keys(135,'IntlRo KanaMode IntlYen Convert NonConvert');
keys(144,'Lang1 Lang2 Lang3 Lang4 Lang5');
keys(224,'ControlLeft ShiftLeft AltLeft MetaLeft ControlRight ShiftRight AltRight MetaRight');
const canControl = () => !!active?.ready && !active.readOnly && !active.paused && !active.handoff && !active.frozen && !active.switching && !document.hidden;
const mouse = makeMouse({$,getVideo:()=>video,surface,capture,canControl,input,flag,clamp,revealPoint,anchor,zoom:zoomAt,pan});
const deck = makeControls({$,codes,held,surface,capture,layout,input,release,flag,allowed:canControl});
function keyboard(e) {
    if (view.hidden) return;
    const down = e.type === 'keydown';
    if (e.code === 'F9' && e.ctrlKey && e.shiftKey) {
        e.preventDefault();
        if (down) finish();
        return;
    }
    if (e.target===choices) return;
    const special = {F6:pixelMode,F7:() => input(7),F10:toggleSound,F11:fullscreen};
    if (special[e.code] && !e.altKey && !e.ctrlKey && !e.metaKey && !e.shiftKey) {
        e.preventDefault();
        if (down && !e.repeat) special[e.code]();
        return;
    }
    if (e.target.closest?.('button') && !held.size && ['Enter','Space','Tab'].includes(e.code)) return;
    if (!canControl()) return;
    const code = codes.get(e.code);
    if (!code) return;
    e.preventDefault();
    if (down && e.repeat && !held.has(code)) return;
    if (down) held.add(code);
    else if (!held.delete(code)) return;
    input(5,code,Number(down));
    // macOS browsers can omit a non-modifier keyup while Command is held.
    if (!down && (code === 227 || code === 231)) {
        for (const key of held) if (key < 224) { input(5,key,0); held.delete(key); }
    }
}
function toggleSound() {
    if (!$('mute').hidden) setSound(!sound);
}
window.addEventListener('keydown',keyboard);
window.addEventListener('keyup',keyboard);
window.addEventListener('blur',release);
window.addEventListener('pagehide',() => finish('',false,true));
// Pasting a link into the same tab as the landing page can keep this document.
function changeLink() {
    if (!location.hash) return;
    const next = takeFragment();
    if (active || stopAt) {
        if (next !== token) notice('请先断开当前会话，再打开其他链接。');
        return;
    }
    cancelCheck();
    token = next;
    info = null;
    $('options').hidden = $('grant').hidden = true;
    $('link').textContent = '远程桌面';
    $('host').textContent = location.hostname;
    identify();
}
window.addEventListener('hashchange',changeLink);
window.addEventListener('pageshow',e => {
    if (e.persisted) location.hash ? changeLink() : identify();
});
window.addEventListener('online',refreshWait);
document.addEventListener('visibilitychange',() => {
    if (document.hidden) {
        release();
        detail.clear();
        const s=active;
        if (s?.switching?.waiting && !s.switching.ack)
            s.switching.ack=screenMessage(0x4c444131,s.screens.revision);
    }
    else if (info?.busy) refreshWait();
    else if (active) {
        for (const player of [video,active.handoff?.element])
            if (player?.srcObject && player.paused) player.play().catch(()=>{});
        if (active.frozen && !active.handoff) waitPicture(active);
        if (active.switching) {
            active.switching.started=now();
            active.switching.frame=frameCount();
        }
        active.previous = null;
        active.lastPong = now();
        send('KEY');
    }
});
connect.onclick = () => { if (!connect.disabled) info ? start() : identify(); };
$('leave').onclick = () => finish();
$('ime').onclick = () => input(7);
$('apps').onclick = () => input(8);
$('mute').onclick = toggleSound;
$('zoom').onclick = pixelMode;
$('full').onclick = fullscreen;
$('full').hidden = !document.fullscreenEnabled;
view.querySelector('nav').addEventListener('click',e => {
    if (!view.hidden && e.target!==choices) surface.focus({preventScroll:true});
});
identify();
})();
