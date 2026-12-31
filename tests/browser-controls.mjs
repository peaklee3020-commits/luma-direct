// Real Chrome, actual WebRTC data channel, synthetic host. No OS-level input.
import assert from 'node:assert/strict';
import {setTimeout as delay} from 'node:timers/promises';

export async function checkControls({view,js,cdp,size,snapshot,click}) {
    const visible=selector=>js('!!document.querySelector('+JSON.stringify(selector)+')?.getClientRects().length');
    for (const selector of ['#mousePanel','#pointer','#keyboard','#leftClick','#rightClick','#mouseWheel']) {
        assert.equal(await visible(selector),!view,selector+' must follow remote control permission');
    }
    assert(!(await visible('#deck')));
    assert(await js('!document.querySelector("#trackpad,#dragLock,#mouse")'));
    const resize=async(w,h,keepMetrics=false)=>{
        if (!keepMetrics) await size(w,h);
        await js('new Promise(done=>requestAnimationFrame(()=>requestAnimationFrame(()=>done(true))))');
        const errors=await js('('+function(){
            const outside=[];
            const rect=s=>document.querySelector(s).getBoundingClientRect();
            for(const b of document.querySelectorAll('#viewer button,#stats,nav,#deck,#surface,#mousePanel,#keyPlatform')) {
                if(!b.getClientRects().length) continue;
                const r=b.getBoundingClientRect();
                if (r.left<-.6 || r.top<-.6 || r.right>innerWidth+.6 || r.bottom>innerHeight+.6)
                    outside.push(b.id||b.textContent);
                if(b.matches('#keyRows button') && b.scrollWidth>b.clientWidth+1)
                    outside.push('key '+b.dataset.key+' '+b.scrollWidth+'/'+b.clientWidth);
            }
            const screen=rect('#surface');
            for(const s of ['#deck','#mousePanel']) {
                if (s==='#deck' && innerWidth>innerHeight) {
                    const keys=rect('.deck-inner');
                    if (keys.height && (keys.top<screen.top-.6 || keys.bottom>screen.bottom+.6))
                        outside.push('keyboard covers tools');
                    continue;
                }
                const area=rect(s);
                if(area.height && area.bottom>screen.top+.6 && screen.bottom>area.top+.6)
                    outside.push('overlap '+s);
            }
            if(screen.height<Math.min(88,innerHeight*.24)) outside.push('screen too short');
            if(document.querySelector('nav').scrollWidth>innerWidth) outside.push('nav overflow');
            return outside;
        }.toString()+')()');
        assert.deepEqual(errors,[],'Layout at '+w+'x'+h+' clipped '+errors.join(', '));
    };
    const center=async s=>js('(()=>{const r=document.querySelector('+JSON.stringify(s)+').getBoundingClientRect();return [r.x+r.width/2,r.y+r.height/2]})()');
    const touch=async(type,points=[])=>cdp('Input.dispatchTouchEvent',{type,
        touchPoints:points.map(([x,y,id],i)=>({x,y,id:id??i,radiusX:2,radiusY:2}))});
    const start=(...p)=>touch('touchStart',p), move=(...p)=>touch('touchMove',p), up=()=>touch('touchEnd');
    const tap=async s=>{
        await start(typeof s==='string'?await center(s):s);
        await up();
        await delay(24);
    };
    const intercept=()=>js('('+function(){
        window.packets=[];
        window.originalControlsSend=testDC.send;
        const send=testDC.send.bind(testDC);
        testDC.send=b=>{
            if(b instanceof ArrayBuffer && b.byteLength===12){
                const d=new DataView(b);
                if(d.getUint32(0)>8 && d.getUint32(0)!==0x4c444b31) return send(b);
                packets.push([0,4,8].map(i=>d.getInt32(i)));
            } else send(b);
        };
    }.toString()+')()');
    const read=()=>js('packets.splice(0).filter(p=>p[0]!==6)');
    const buttons=async()=>(await read()).filter(e=>e[0]===3);
    const close=async()=>{
        await resize(1280,800);
        await js('testDC.send=originalControlsSend; delete window.originalControlsSend');
        await cdp('Emulation.setTouchEmulationEnabled',{enabled:false});
    };
    await cdp('Emulation.setTouchEmulationEnabled',{enabled:true,maxTouchPoints:5});
    await resize(390,844);
    if (view) {
        await intercept();
        for(const selector of ['#keyboard','#leftClick','#rightClick','#mouseWheel']) await click(selector);
        assert(!(await visible('#deck')),'Read-only page opened a keyboard');
        await tap('#surface');
        const [x,y]=await center('#picture');
        await start([x-30,y],[x+30,y]);
        await move([x-85,y],[x+85,y]);
        await up();
        await delay(290);
        assert(await js('document.querySelector("#picture").clientWidth>innerWidth*1.6'));
        assert.deepEqual(await read(),[]);
        await click('#zoom');
        await close();
        console.log('PASS read-only hides all controls, permits local zoom, sends no inputs');
        return;
    }
    const mac=await js('document.querySelector("#host").textContent.includes("macOS")');
    // These reach the real Rust gateway and must arrive once on the host.
    await snapshot('browser-mouse');
    await tap('#leftClick');
    const [mx,my]=await center('#picture');
    await tap([mx+55,my]); await tap([mx+55,my]);
    await start([mx-38,my],[mx+38,my]);
    await move([mx-38,my+22],[mx+38,my+22]);
    await up();
    await tap('#keyboard');
    assert(await visible('#keyRows'));
    assert(await visible('#mousePanel'));
    assert.equal(await js('document.querySelector("#deck").dataset.platform'),mac?'mac':'win');
    const bottom=()=>js('Array.from(document.querySelector(".key-row:last-child").children,b=>b.dataset.key)');
    const order=mac?['ControlLeft','AltLeft','MetaLeft','Space']:['ControlLeft','MetaLeft','AltLeft','Space'];
    assert.deepEqual((await bottom()).slice(0,4),order);
    await tap('[data-key=KeyA]');
    await tap('#deckIme');
    await tap(mac?'[data-key=MetaLeft]':'[data-key=ControlLeft]');
    await tap('[data-key=KeyC]');
    await snapshot('browser-keyboard');
    // Inspect the remainder of the gestures at the data channel boundary.
    await intercept();
    const chord=0x4c444b31;
    await tap(mac?'[data-key=MetaLeft]':'[data-key=ControlLeft]');
    await tap('[data-key=KeyC]');
    assert.deepEqual(await read(),[[chord,6,mac?8:1]]);
    await tap('[data-key=ShiftLeft]');
    await tap('[data-key=KeyB]');
    assert.deepEqual(await read(),[[chord,5,2]]);
    const sizes=[[320,568],[360,640],[390,844],[430,932],[760,1024],[768,1024],[568,320],[667,375],
                 [806,372],[844,390],[932,430],[1024,768],[1040,640],[1151,720],[1280,800]];
    for(const [w,h] of sizes) {
        await resize(w,h);
        if(w===1280) await snapshot('browser-keyboard-wide');
        if(w===844) await snapshot('browser-keyboard-landscape');
    }
    assert.deepEqual((await bottom()).slice(0,4),order);
    await click('[data-layer=fn]');
    assert.equal(await visible('[data-key=Insert]'),!mac);
    assert.equal(await visible('[data-key=PrintScreen]'),!mac);
    await tap('[data-key=F7]');
    assert.deepEqual(await read(),[[7,0,0]]);
    await tap('[data-key=ShiftLeft]');
    await tap('[data-key=F7]');
    assert.deepEqual(await read(),[[chord,64,2]]);
    await resize(320,568);
    await click('[data-layer=symbol]');
    await resize(320,568);
    await tap('#hideDeck');
    assert(!(await visible('#deck')));
    for(const [w,h] of sizes) await resize(w,h);
    await resize(390,844);
    // A floating keyboard must never resize, recenter or reset the video, even
    // while the user is inspecting text at 1:1 or zoomed in around a finger.
    const viewport=()=>js(`['#surface','#picture','#pointer','#detailFrame','#mousePanel'].map(s=>{
        const r=document.querySelector(s).getBoundingClientRect();
        return [r.x,r.y,r.width,r.height];
    })`);
    const keyBox=()=>js(`(()=>{const r=document.querySelector('.deck-inner').getBoundingClientRect();
        return [r.left,r.top,r.right,r.bottom]})()`);
    const checkFloating=async(label)=>{
        const before=await viewport();
        if (label==='fit') await snapshot('browser-landscape-closed');
        await tap('#keyboard');
        if (label==='fit') {
            await snapshot('browser-landscape-open');
            const [l,t,r]=await keyBox();
            const y=t>120?t-60:t+before[0][3]-50;
            const x=(l+r)/2;
            assert(await js('document.elementFromPoint('+x+','+y+').id==="surface"'));
            await start([x-40,y],[x+40,y]);
            await move([x-40,y+16],[x+40,y+16]);
            await up();
            const pageScroll=await read();
            assert(pageScroll.some(p=>p[0]===4&&p[2]>0) && !pageScroll.some(p=>p[0]===3));
            await tap('[data-key=KeyA]');
            assert.deepEqual(await read(),[[chord,4,0]],'Floating letter key must still work');
        }
        assert.deepEqual(await viewport(),before,label+' opening the keyboard changed the remote viewport');
        assert(await visible('#moveDeck'));
        assert.deepEqual(await read(),[],label+' keyboard toggle emitted remote input');
        const first=await keyBox();
        await tap('#moveDeck');
        assert.deepEqual(await read(),[],label+' switching keyboard edges emitted remote input');
        const other=await keyBox();
        if (label==='fit') await snapshot('browser-landscape-flipped');
        assert(Math.abs(other[1]-first[1])>40,'Tap on the grip must switch edges');
        const [x,y]=await center('#moveDeck');
        const dir=other[1]>first[1] ? -1 : 1;
        await start([x,y]);
        await move([x+14,y+dir*48]);
        await up();
        const dragged=await keyBox();
        if (label==='fit') assert(Math.abs(dragged[0]-other[0]-14)<2,'Horizontal movement must track the grip');
        assert(Math.abs(dragged[1]-other[1]-dir*48)<2, 'Drag must follow the finger without a trailing click');
        assert.deepEqual(await viewport(),before,label+' moving the keyboard shifted the remote viewport');
        await tap('#hideDeck');
        assert.deepEqual(await viewport(),before,label+' closing the keyboard changed the remote viewport');
        assert.deepEqual(await read(),[],label+' grip input leaked to the remote host');
    };
    await resize(806,372);
    await checkFloating('fit');
    await tap('#zoom');
    await checkFloating('1:1');
    await tap('#zoom');
    await start([320,160],[410,160]);
    await move([260,156],[490,156]);
    await up();
    assert(await js('document.querySelector("#picture").clientWidth>innerWidth'));
    await checkFloating('pinch');
    await tap('#zoom');
    await resize(390,844);
    console.log('PASS floating keyboard keeps landscape fit, 1:1, zoom, remote pointer and mouse bar unchanged');
    // Phone display with a cut-out and bottom home indicator. Exercise true
    // fullscreen as it places the permanent mouse bar outside of the toolbar.
    const phone=async(w,h,notch)=>{
        await cdp('Emulation.setDeviceMetricsOverride',{width:w,height:h,mobile:true,deviceScaleFactor:3});
        await cdp('Emulation.setSafeAreaInsetsOverride',{insets:{left:notch,right:notch,bottom:21,top:0}});
        await resize(w,h,true);
        const before=await viewport();
        await tap('#keyboard');
        await resize(w,h,true);
        assert.deepEqual(await viewport(),before,'phone display changed on opening the keyboard');
        const [l,t,r,b]=await keyBox();
        assert(l>=notch-.6 && r<=w-notch+.6 && b<=h-20 && t>0,'keys under display cutout');
        if(w===844) await snapshot('browser-keyboard-phone');
        await tap('#hideDeck');
        assert.deepEqual(await viewport(),before);
    };
    await phone(844,390,47);
    await phone(780,360,48);
    await phone(667,375,32);
    await cdp('Emulation.setSafeAreaInsetsOverride',{insets:{}});
    await resize(844,390);
    await js('document.querySelector("#viewer").requestFullscreen()');
    await resize(844,390);
    assert(await js('!!document.fullscreenElement'));
    await checkFloating('fullscreen');
    await js('document.exitFullscreen()');
    await resize(390,844);
    console.log('PASS fullscreen, phone at DPR 3 and safe areas');
    const [cx,cy]=await center('#picture');
    const startWidth=await js('document.querySelector("#picture").clientWidth');
    const at=[cx-102,cy+60];
    await start(at);
    await move([at[0]+35,at[1]-12]);
    await up();
    const moved=await read();
    const cursor=moved.filter(p=>p[0]===1).at(-1);
    assert(cursor && Math.abs(cursor[1]/65535-.5-35/startWidth)<.01 && cursor[2]<32768,
           'The screen must move the mouse by the relative distance, not to the finger');
    assert(!moved.some(p=>p[0]===3),'move became a click');
    await tap([cx+94,cy+35]);
    await delay(280);
    assert.deepEqual(await read(),[cursor,[3,1,1],[3,1,0]],'single tap must click at the current cursor');
    await tap(at); await tap(at);
    await delay(280);
    assert.deepEqual(await read(),[cursor,[3,2,1],[3,2,0]],'double tap leaked a left click');
    for (const which of [1,2]) {
        if (which===2) await tap(at);
        await start(at);
        await delay(400);
        assert.deepEqual(await buttons(),[[3,which,1]]);
        await move([at[0]+43,at[1]]);
        await up();
        const dragged=await read();
        assert(dragged.some(([k])=>k===1));
        assert.deepEqual(dragged.filter(([k])=>k===3),[[3,which,0]]);
    }
    const width=()=>js('document.querySelector("#picture").getBoundingClientRect().width');
    const before=await width();
    const two=[[cx-65,cy],[cx+65,cy]];
    await start(...two);
    await move([cx-65,cy+25],[cx+65,cy+25]);
    await move([cx-65,cy+39],[cx+65,cy+39]);
    await up();
    const scroll=await read();
    assert(scroll.some(([k,a,b])=>k===4&&b>0)&&!scroll.some(([k])=>k===3),'parallel fingers should scroll');
    assert.equal(await width(),before);
    assert(scroll.filter(e=>e[0]===1).every(p=>p[1]>cursor[1] && p[2]===cursor[2]),'wheel changed cursor position');
    await start(...two);
    await up();
    await delay(280);
    assert.deepEqual(await read(),[],'two fingers tapped a button');
    await start([cx-35,cy],[cx+35,cy]);
    await move([cx-112,cy],[cx+112,cy]);
    await up();
    assert(await width()>before*1.8,'pinch did not enlarge the picture');
    assert.deepEqual(await read(),[],'zoom leaked mouse or wheel input');
    const after=await width();
    await start(...two);
    await move([cx-65,cy-26],[cx+65,cy-26]);
    await up();
    assert.equal(await width(),after);
    const zoomScroll=await read();
    assert(zoomScroll.some(p=>p[0]===4&&p[2]<0)&&!zoomScroll.some(p=>p[0]===3));
    await start([cx-87,cy],[cx+87,cy]);
    await move([cx-48,cy],[cx+48,cy]);
    await up();
    assert(await width()<after);
    assert.deepEqual(await read(),[]);
    await click('#zoom');
    assert.equal(await width(),before);
    await tap('#rightClick');
    assert.deepEqual(await buttons(),[[3,2,1],[3,2,0]]);
    const [wx,wy]=await center('#mouseWheel');
    await start([wx,wy+10]); await move([wx,wy-8]); await up();
    const wheel=await read();
    assert(wheel.some(p=>p[0]===4&&p[2]>0)&&!wheel.some(p=>p[0]===3));
    await tap('#mouseWheel');
    assert.deepEqual(await buttons(),[[3,3,1],[3,3,0]]);
    const left=await center('#leftClick');
    await start(left);
    assert.deepEqual(await buttons(),[[3,1,1]]);
    await start(left,[cx,cy]);
    await move(left,[cx-30,cy+16]);
    await up();
    const combined=await read();
    assert(combined.some(p=>p[0]===1),'button+surface drag did not move');
    assert.deepEqual(combined.filter(p=>p[0]===3),[[3,1,0]],'button+surface drag added a tap');
    await start(at);
    await delay(410);
    assert.deepEqual(await buttons(),[[3,1,1]]);
    await js("window.dispatchEvent(new Event('blur'))");
    await up();
    assert(await js('packets.some(([k])=>k===6)&&document.querySelector("#leftClick").getAttribute("aria-pressed")==="false"'));
    await read();
    await tap(at);
    await js("window.dispatchEvent(new Event('blur'))");
    await delay(290);
    assert.deepEqual(await read(),[],'delayed click survived blur');
    await close();
    console.log('PASS',mac?'macOS':'Windows','host keyboard and shortcuts, always-on virtual mouse, relative moves, taps/holds, drags, scroll vs pinch, blur, responsive sizes');
}
