'use strict';

// A single cursor and button state shared by the video surface, physical
// mouse and the on-screen mouse. Position is independent of finger placement.
function makeMouse({$,getVideo,surface,capture,canControl,input,flag,clamp,revealPoint,anchor,zoom,pan}) {
    const panel = $('mousePanel'), cursor = $('pointer'), roller = $('mouseWheel');
    const buttons = [$('leftClick'),$('rightClick')];
    const owners = new Map(), captures = new Map();
    let pos = [.5,.5], remainder = [0,0], enabled = false, turn = 0;
    function locate() {
        const video=getVideo();
        if (!enabled || cursor.hidden || !video.videoWidth) return;
        const x = video.offsetLeft + pos[0]*video.clientWidth;
        const y = video.offsetTop + pos[1]*video.clientHeight;
        cursor.style.transform = 'translate3d('+x+'px,'+y+'px,0)';
    }
    function point(x,y,visible=true) {
        pos = [clamp(x,0,1),clamp(y,0,1)];
        cursor.hidden = !enabled || !visible;
        locate();
    }
    function sendPoint() {
        if (!canControl()) return;
        cursor.hidden = false;
        revealPoint(...pos);
        locate();
        input(1,...pos.map(v=>Math.round(v*65535)));
    }
    function relative(dx,dy) {
        const video=getVideo();
        const w=video.clientWidth, h=video.clientHeight;
        if (!w || !h || !canControl()) return;
        // Follow the displayed image at 1:1. A zoomed picture gives finer
        // control. Lifting and continuing at another spot never warps it.
        pos = [clamp(pos[0]+dx/w,0,1),clamp(pos[1]+dy/h,0,1)];
        sendPoint();
    }
    function reflect() {
        buttons.forEach((b,i)=>flag(b,owners.has(i+1)));
        cursor.classList.toggle('down',owners.size>0);
    }
    function button(which,down,owner) {
        if (!which || !canControl()) return;
        const held=owners.get(which);
        if (down) {
            if (held) { held.add(owner); return; }
            owners.set(which,new Set([owner]));
        } else {
            if (!held?.delete(owner) || held.size) return;
            owners.delete(which);
        }
        reflect();
        input(3,which,Number(down));
    }
    function virtual(which,down,owner) {
        if (down) sendPoint();
        button(which,down,owner);
    }
    function tap(which) {
        virtual(which,true,'tap');
        virtual(which,false,'tap');
    }
    function wheel(x,y) {
        if (!canControl() || (!x && !y)) return;
        const steps=[x,y].map((v,i)=>{
            const amount=v+remainder[i], n=Math.trunc(amount/3)*3;
            remainder[i]=amount-n;
            return clamp(n,-12000,12000);
        });
        if (!steps[0] && !steps[1]) return;
        sendPoint();
        input(4,...steps);
        turn=(turn+steps[1]/3)%6;
        roller.style.setProperty('--turn',turn+'px');
    }
    const gesture = makeGestures({
        canControl,anchor,zoom,pan,moving:relative,occupied:()=>owners.size>0,
        press:(which,down)=>virtual(which,down,'screen'), tap, wheel:(x,y)=>wheel(x*3,y*3)
    });
    function physical(which,down) {
        gesture.external();
        button(which,down,'physical');
    }
    function clear() {
        owners.clear();
        captures.clear();
        remainder=[0,0];
        gesture.reset();
        reflect();
        roller.classList.remove('rolling');
    }
    // Share the top toolbar on wide displays. On a phone the mouse stays
    // within thumb reach in its own row, never covering video or keys.
    const inline=matchMedia('(min-width: 1040px), (min-width: 560px) and (max-height: 540px)');
    function fit() {
        const target=inline.matches && !document.fullscreenElement ?
            document.querySelector('#viewer .tools') : $('deck');
        if (panel.nextElementSibling!==target) {
            if (captures.size) return;
            target.before(panel);
        }
    }
    inline.addEventListener('change',fit);
    document.addEventListener('fullscreenchange',fit);
    function access(ready) {
        fit();
        enabled=ready;
        panel.hidden=!ready;
        if (!ready) clear();
        point(ready?pos[0]:.5,ready?pos[1]:.5);
    }
    for (const [i,b] of [...buttons,roller].entries()) {
        b.oncontextmenu=b.onauxclick=e=>e.preventDefault();
        b.onpointerdown=e=>{
            if (!canControl() || e.button!==0) return;
            e.preventDefault();
            surface.focus({preventScroll:true});
            capture(b,e.pointerId);
            const action = {which:i+1,start:e.clientY,y:e.clientY,scrolled:false};
            captures.set(e.pointerId,action);
            gesture.external();
            if (b===roller) roller.classList.add('rolling');
            else virtual(action.which,true,e.pointerId);
        };
        b.onpointermove=e=>{
            const action=captures.get(e.pointerId);
            if (!action || b!==roller || !canControl()) return;
            if (!action.scrolled && Math.abs(e.clientY-action.start)<3) return;
            action.scrolled=true;
            const pixels=action.y-e.clientY;
            action.y=e.clientY;
            wheel(0,pixels*6);
        };
        b.onpointerup=b.onpointercancel=b.onlostpointercapture=e=>{
            const action=captures.get(e.pointerId);
            if (!action) return;
            captures.delete(e.pointerId);
            fit();
            if (b!==roller) virtual(action.which,false,e.pointerId);
            else {
                roller.classList.remove('rolling');
                if (!action.scrolled && e.type==='pointerup') tap(3);
            }
        };
        // A real pointer was already handled synchronously on down/up.
        // detail=0 is keyboard or accessibility activation.
        b.onclick=e=>{
            if (!e.detail && canControl()) { gesture.external(); tap(i+1); }
        };
    }
    roller.addEventListener('wheel',e=>{
        e.preventDefault();
        gesture.external();
        const unit=e.deltaMode===1?40:e.deltaMode===2?surface.clientHeight:1;
        wheel(e.deltaX*unit*1.2,-e.deltaY*unit*1.2);
    },{passive:false});
    roller.onkeydown=e=>{
        if (!['ArrowUp','ArrowDown'].includes(e.code)) return;
        e.preventDefault();
        e.stopPropagation();
        gesture.external();
        wheel(0,e.code==='ArrowUp'?120:-120);
    };
    return {gesture,access,reset:clear,point,physical,locate,show:()=>point(...pos)};
}
