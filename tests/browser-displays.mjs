// Node 22 + Chrome, no listener or real WebRTC peer. Exercise the bundled
// page (including CSS) and binary wire format in a private about:blank tab.
// Run with: node tests/browser.mjs --displays-only
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const read=name=>readFileSync(new URL('../core/src/browser/client/'+name, import.meta.url),'utf8');
const page=read('index.html').replace('<link rel="stylesheet" href="/app.css">',
    '<style>'+read('app.css')+read('controls.css')+'</style>').replace(/<script .*?<\/script>/,'');
const app=['gestures','mouse','controls','detail','paths','app'].map(name=>read(name+'.js')).join('\n');

// WebKit can reject capture for a pointer that has already been released.
// Retain ownership through an up/cancel delivered outside the original node.
async function rejectedCapture() {
    const surface=document.getElementById('surface'), right=document.getElementById('rightClick');
    const send=(target,type,id,second=false)=>target.dispatchEvent(new PointerEvent('pointer'+type,{
        pointerType:'touch', pointerId:id, isPrimary:!second, clientX:second?190:100, clientY:140, button:0,
        cancelable:true, bubbles:true
    }));
    for (const target of [surface,right]) target.setPointerCapture=()=>{throw new DOMException('inactive','NotFoundError');};
    try {
        send(surface,'down',41);
        send(window,'up',41);
        await new Promise(done=>setTimeout(done,310));
        send(right,'down',42);
        send(surface,'cancel',42);
        send(right,'down',43);
        send(window,'up',43);
        send(surface,'down',44);
        send(surface,'down',45,true);
        send(right,'up',44);
        send(window,'up',45,true);
        await new Promise(done=>setTimeout(done,310));
        const toggle=document.getElementById('keyboard');
        if (!toggle.hidden) {
            toggle.click();
            const key=document.querySelector('#keyRows [data-key="Backspace"]');
            key.setPointerCapture=surface.setPointerCapture;
            send(key,'down',46);
            send(window,'up',46);
            await new Promise(done=>setTimeout(done,545));
            toggle.click();
        }
        return readPackets().filter(([kind])=>kind===3 || kind===0x4c444b31);
    } finally {
        for (const target of [surface,right]) delete target.setPointerCapture;
    }
}

function mock(viewOnly, callbacks) {
    const $=id=>document.getElementById(id), video=$('picture');
    history.replaceState(null,'','#'+'a'.repeat(64));
    history.replaceState=()=>{};
    Object.defineProperty(window,'isSecureContext',{value:true});
    window.fetch=async (path,options)=>{
        const info={name:'Synthetic',platform:1,maxEdge:3840,maxFps:60,busy:false,
            viewOnly,audio:true,detail:true,sdp:'v=0\r\n'};
        if (path==='/v1/offer') window.offer=JSON.parse(options.body);
        else if (path==='/v1/info') {
            if (!callbacks) info.paths=1;
        } else throw Error('Unexpected route');
        return new Response(JSON.stringify(info),{headers:{'Content-Type':'application/json'}});
    };
    let frames=0, next;
    Object.defineProperties(video,{
        videoWidth:{value:1920},videoHeight:{value:1080},currentTime:{get:()=>frames/60},
        getVideoPlaybackQuality:{value:()=>({totalVideoFrames:frames,droppedVideoFrames:0})},
        requestVideoFrameCallback:{value:callbacks ? cb=>{next=cb;return 1;} : undefined},
        cancelVideoFrameCallback:{value:()=>{next=null;}}
    });
    window.advance=(presentationTime=performance.now())=>{
        ++frames;
        if (callbacks) next(performance.now(),{presentedFrames:frames,rtpTimestamp:frames*90,presentationTime});
        else video.dispatchEvent(new Event(frames===1?'playing':'timeupdate'));
    };
    let hidden=false;
    Object.defineProperty(document,'hidden',{get:()=>hidden});
    window.hide=value=>{
        hidden=value;
        document.dispatchEvent(new Event('visibilitychange'));
    };
    window.Worker=class {
        postMessage() {window.pendingDecode=this;}
        terminate() {this.ended=true;}
    };
    window.detailPacket=()=>{
        const data=new ArrayBuffer(21),d=new DataView(data);
        d.setUint32(0,0x4c445231);
        d.setUint32(4,frames*90);
        d.setUint16(8,1920);
        d.setUint16(10,1080);
        d.setUint32(12,1);
        dc.onmessage({data});
    };
    let sent=[];
    window.readPackets=()=>{const result=sent; sent=[]; return result;};
    // The original offer is answered by a single-path host even though the
    // earlier discovery response advertised a new one. Stall the optional
    // browser transport and the stats collector without blocking heartbeats.
    window.pathMock={created:0,closed:0,stats:0,pings:0};
    if (!callbacks) {
        const interval=window.setInterval;
        window.setInterval=(f,ms,...args)=>{
            if (ms===1000) {window.pathMock.tick=f;return 0;}
            return interval(f,ms,...args);
        };
    }
    window.RTCPeerConnection=class {
        constructor(){this.index=pathMock.created++;}
        addTransceiver(){}
        createDataChannel() {
            if (this.index) return {readyState:'connecting',close(){}};
            return window.dc={readyState:'open',close(){},send(b) {
                if (b instanceof Uint8Array && new TextDecoder().decode(b)==='PING') ++pathMock.pings;
                if (!(b instanceof ArrayBuffer)) return;
                const d=new DataView(b);
                sent.push(Array.from({length:b.byteLength/4},(_,i)=>d.getUint32(4*i)));
            }};
        }
        createOffer(){ return this.index ? new Promise(()=>{}) : {sdp:'v=0\r\n'}; }
        setLocalDescription(sdp){this.localDescription=sdp;}
        setRemoteDescription(){advance();}
        getStats(){++pathMock.stats;return callbacks ? new Map() : new Promise(()=>{});}
        close(){++pathMock.closed;}
    };
    window.directory=(revision, active, entries, count=entries.length)=>{
        const words=[0x4c445331,revision,active,count,...entries.flat()];
        const data=new ArrayBuffer(words.length*4), d=new DataView(data);
        words.forEach((word,i)=>d.setUint32(i*4,word));
        dc.onmessage({data});
    };
    window.fireKey=(type,repeat=false)=>$('surface').dispatchEvent(
        new KeyboardEvent(type,{code:'KeyA',repeat,bubbles:true,cancelable:true}));
    window.tab=id=>document.querySelector('#displayTabs [data-screen="'+id+'"]');
    window.showStats=()=>{
        $('stats').replaceChildren(...['3840 × 2160','120 FPS','1234 ms','100.5 Mbps'].map(value=>{
            const item=document.createElement('span');item.textContent=value;return item;
        }));
        $('viewer').classList.add('exact');
    };
    window.inspect=()=>{
        const surface=$('surface').getBoundingClientRect(), nav=document.querySelector('nav');
        const bounds=$('displayTabs').getBoundingClientRect();
        const outside=[];
        let last=-1;
        for (const item of nav.querySelectorAll('#displayTabs button,#displayPicker,#stats,#mousePanel,.tools')) {
            if (!item.getClientRects().length) continue;
            const r=item.getBoundingClientRect();
            if (r.left<-.5 || r.left<last-.5 || r.right>innerWidth+.5 || r.top<0 ||
                r.bottom>nav.getBoundingClientRect().bottom+.5) outside.push(item.id||item.textContent);
            if (item.matches('#displayTabs button') && item.scrollWidth>item.clientWidth+1)
                outside.push('clipped '+item.textContent);
            last=r.right;
        }
        return [surface.width,surface.height,nav.scrollWidth, bounds.width,outside];
    };
}

export async function checkDisplays(request) {
    for (const [view,callbacks] of [[false,true],[true,true],[false,false]]) {
        const {targetId}=await request('Target.createTarget',{url:'about:blank'});
        try {
            const {sessionId}=await request('Target.attachToTarget',{targetId,flatten:true});
            const cdp=(method,params)=>request(method,params,sessionId);
            const js=async expression=>{
                const {result,exceptionDetails}=await cdp('Runtime.evaluate',
                    {expression,returnByValue:true,awaitPromise:true});
                assert(!exceptionDetails,exceptionDetails?.exception?.description || 'Page exception');
                return result.value;
            };
            const settle=()=>js('new Promise(done=>requestAnimationFrame(()=>requestAnimationFrame(()=>done(true))))');
            const send=async (revision,active,entries,count=entries.length)=>{
                await js('directory('+[revision,active,JSON.stringify(entries),count].join(',')+')');
            };
            const packets=()=>js('readPackets()');
            const ack=rev=>[0x4c444131,rev], change=(rev,id)=>[0x4c444331,rev,id];
            const main=[791,1920,1080,1], virtual=[1234,1920,1080,2], extra=[51,1280,1024,0];
            const two=[main,virtual], many=[...two,extra,...Array.from({length:13},(_,i)=>[56+i,1280,1024,0])];
            await js('document.open();document.write('+JSON.stringify(page)+');document.close()');
            await js('('+mock.toString()+')('+[view,callbacks].join(',')+')');
            await js(app);
            await settle();
            const edge=view?3840:2560;
            await js('const quality=document.getElementById("qualitySelect");quality.value="'+edge+'"; quality.dispatchEvent(new Event("change")); document.getElementById("connect").click()');
            if (!callbacks) {
                await js('new Promise(done=>setTimeout(done,2100))');
                assert.deepEqual(await js('[pathMock.created,pathMock.closed,window.offer?.paths,window.offer?.direct]'),[2,1,1,null]);
                assert.deepEqual(await js('pathMock.tick();pathMock.tick();[pathMock.stats,pathMock.pings]'),[1,2]);
                console.log('PASS bounded alternate offer, legacy primary callbacks and heartbeats with stalled getStats');
            }
            await settle();
            assert.deepEqual(await js('[offer.edge,offer.displays]'),[edge,true]);
            assert(await js('!document.getElementById("qualityNote").hidden'));
            assert(await js('!document.getElementById("qualitySelect").options[2].textContent.includes("2048") && document.getElementById("qualitySelect").options[2].textContent.includes("2K")'));
            await send(1,791,[main]);
            assert.deepEqual(await packets(),[ack(1)]);
            assert(await js('document.getElementById("displayTabs").hidden'));
            if (callbacks) {
                assert.deepEqual(await js('('+rejectedCapture.toString()+')()'),view ? [] :
                    [[3,1,1],[3,1,0],[3,2,1],[3,2,0],[3,2,1],[3,2,0],[0x4c444b31,42,0]]);
                console.log('PASS rejected pointer capture, '+(view?'read-only':'tap, two fingers, off-target button and repeat key release'));
            }
            for (const bad of [[1,791,two,3],[0,791,two],[1,0,two],[1,791,[main,main]],[1,23,two],
                [1,791,[]],[1,791,[...many,extra]],[1,791,[main,[11,0,80,2]]]]) await send(...bad);
            assert.deepEqual(await packets(),[]);
            await send(1,791,two);
            await send(1,791,two);
            await settle();
            assert.deepEqual(await packets(),[ack(1),ack(1)]);
            assert(await js('tab(791).getAttribute("aria-pressed")==="true" && tab(1234).textContent.includes("虚拟屏")'));
            if (callbacks) assert(await js('detailPacket(); !!window.pendingDecode'));
            if (!view) {
                await js('document.getElementById("keyboard").click();readPackets();fireKey("keydown")');
                assert.deepEqual(await packets(),[[5,4,1]]);
            }
            await js('tab(1234).click();tab(1234).click();fireKey("keydown");document.getElementById("ime").click()');
            if (callbacks) assert(await js('detailPacket(); pendingDecode.ended && document.getElementById("detailFrame").hidden'));
            assert.deepEqual(await packets(),view ? [change(1,1234)] : [[6,0,0],change(1,1234)]);
            assert(await js('tab(1234).disabled && tab(1234).getAttribute("aria-label").includes("切换中")'));
            await js('advance(); fireKey("keydown")');
            assert.deepEqual(await packets(),[]);
            await send(1,791,two); // reannouncement does not unlock the old picture
            assert.deepEqual(await packets(),[ack(1)]);
            await send(2,1234,two);
            await js('fireKey("keydown");document.getElementById("deckIme").click()');
            assert.deepEqual(await packets(),[]);
            if (callbacks) await js('advance(0)');
            else await js('document.querySelector("video").dispatchEvent(new Event("timeupdate"))');
            await send(2,1234,two);
            assert.deepEqual(await packets(),[ack(2)]);
            assert(await js('tab(791).disabled && tab(1234).disabled'));
            await js('advance();fireKey("keydown",true); fireKey("keyup")');
            assert.deepEqual(await packets(),[ack(2)]);
            assert(await js('tab(1234).getAttribute("aria-pressed")==="true" && !tab(791).disabled'));
            await js('fireKey("keydown");fireKey("keyup")');
            assert.deepEqual(await packets(),view ? [] : [[5,4,1],[5,4,0]]);
            await js('tab(791).click();readPackets()');
            await send(2,1234,[virtual,extra]); // unplugged during selection
            assert.deepEqual(await packets(),[ack(2)]);
            assert(await js('!tab(51).disabled && tab(51).textContent.includes("副屏")'));
            await js('showStats()');
            for (const [width,height,notch=0] of [[320,568],[375,812],[390,844],[540,810],[560,320],
                [568,320,30],[720,360,44],[844,390,47],[1024,768],[1040,800],[1180,800],[1440,900]]) {
                await cdp('Emulation.setDeviceMetricsOverride',{width,height,mobile:!!notch,deviceScaleFactor:notch?3:1});
                await cdp('Emulation.setSafeAreaInsetsOverride',{insets:{left:notch,right:notch,bottom:notch?21:0,top:0}});
                await send(2,1234,[virtual]);
                await settle();
                const single=await js('inspect()');
                for (const list of [two,many]) {
                    await send(2,1234,list);
                    await settle();
                    const [w,h,sw,buttons,overflow]=await js('inspect()');
                    assert.deepEqual([w,h],single.slice(0,2),'Viewport changed at '+width);
                    assert(sw<=width && buttons>=44,'Navigation overflow at '+width+' '+[sw,buttons]);
                    assert.deepEqual(overflow,[],'Overlapping or clipped at '+width+' '+overflow);
                    if (list===many)
                        assert(await js('document.querySelector("#displayPicker select").options.length===16'));
                }
            }
            await js('readPackets();const picker=document.querySelector("#displayPicker select");picker.value="68";picker.dispatchEvent(new Event("change"));');
            assert.deepEqual(await packets(),view ? [change(2,68)] : [[6,0,0],change(2,68)]);
            await js('hide(true)');
            await send(3,68,many);
            assert.deepEqual(await packets(),[ack(3)]);
            await js('advance(); hide(false);fireKey("keydown")');
            assert.deepEqual(await packets(),[]);
            assert(await js('tab(68).disabled && tab(68).getAttribute("aria-label").includes("切换中")'));
            await js('advance();fireKey("keydown");fireKey("keyup")');
            assert.deepEqual(await packets(),view ? [] : [[5,4,1],[5,4,0]]);
            assert(await js('tab(68).getAttribute("aria-pressed")==="true"'));
            await js('document.getElementById("leave").click()');
            assert(await js('document.getElementById("displayTabs").hidden'));
            console.log('PASS browser displays, '+(view?'read-only':'control')+', '+
                (callbacks?'video callbacks':'video progress fallback')+', 320-1440 px, 1 to 16 screens');
        } finally {
            await request('Target.closeTarget',{targetId}).catch(()=>{});
        }
    }
}
