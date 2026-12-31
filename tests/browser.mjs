// Node 22+, Chrome. A private temporary profile, connection via CDP pipe.
// No system desktop, live secrets, clipboard, or external network is needed.
import {spawn} from 'node:child_process';
import {existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync, mkdirSync} from 'node:fs';
import {once} from 'node:events';
import {createInterface} from 'node:readline';
import {setTimeout as delay} from 'node:timers/promises';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import assert from 'node:assert/strict';

const chrome = [process.env.CHROME,
    '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
    '/usr/bin/chromium','/usr/bin/google-chrome'].find(p=>p && existsSync(p));
assert(chrome && process.argv.length>=3, 'Provide CHROME and the loopback host command');
const testPaths=process.env.LUMA_BROWSER_PATHS==='1';
const mediaLoss=testPaths && process.env.LUMA_BROWSER_PATHS_LOSS==='1';
const soak=Number(process.env.LUMA_BROWSER_SOAK_SECONDS||0);
assert(Number.isInteger(soak) && soak>=0 && soak<=3600 && soak%5===0);
const prefix = mkdtempSync(join(tmpdir(),'luma-browser-'));
const child = spawn(chrome,['--headless=new','--user-data-dir='+prefix,'--no-first-run',
    '--no-default-browser-check','--disable-background-networking','--disable-sync','--disable-default-apps',
    '--disable-component-update','--disable-extensions','--disable-breakpad','--disable-features=MediaRouter,OptimizationHints,Translate',
    '--remote-debugging-pipe','--allow-insecure-localhost','--allow-loopback-in-peer-connection','--mute-audio',
    '--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.1','about:blank'],
    {stdio:['ignore','ignore','ignore','pipe','pipe']});
const closing = once(child,'exit');
const calls = new Map();
let nextId=0, inbox='';
child.stdio[4].setEncoding('utf8');
child.stdio[4].on('data',data=>{
    inbox+=data;
    for (let n; (n=inbox.indexOf('\0'))!==-1; ) {
        const msg=JSON.parse(inbox.slice(0,n));
        inbox=inbox.slice(n+1);
        calls.get(msg.id)?.(msg);
        calls.delete(msg.id);
    }
});
function request(method,params={},sessionId) {
    const id=++nextId;
    return new Promise((resolve,reject)=>{
        const timer=setTimeout(()=>reject(Error('Timed out '+method)),9000);
        calls.set(id,msg=>{
            clearTimeout(timer);
            if(msg.error) reject(Error('Failed '+method));
            else resolve(msg.result);
        });
        child.stdio[3].write(JSON.stringify({method,id,params,sessionId})+'\0');
    });
}
async function until(check,ms,message) {
    const start=performance.now();
    do {
        if(await check()) return;
        await delay(60);
    }while(performance.now()-start<ms);
    throw Error(message);
}
const server = 'https://127.0.0.1:49329/';
const edge=Number(process.env.LUMA_BROWSER_EDGE||1920);
const latency=process.env.LUMA_BROWSER_LATENCY==='1';
assert([1920,2560,3840].includes(edge));
const snapshots=process.env.LUMA_SCREENSHOTS;
if (snapshots) mkdirSync(snapshots,{recursive:true});
// Check the real HTTPS endpoint, using the same temporary grant, while
// another tab is rendering. A second viewer must never take over.
async function checkOccupied(token) {
    const {targetId}=await request('Target.createTarget',{url:'about:blank',background:true});
    try {
        const {sessionId}=await request('Target.attachToTarget',{targetId,flatten:true});
        const cdp=(method,params)=>request(method,params,sessionId);
        const read=async expression=>(await cdp('Runtime.evaluate',{expression,returnByValue:true})).result.value;
        await cdp('Page.enable');
        await cdp('Emulation.setDeviceMetricsOverride',{width:1280,height:800,mobile:false,deviceScaleFactor:1});
        await cdp('Page.addScriptToEvaluateOnNewDocument',{source:
            'window.offers=0;const originalFetch=window.fetch;window.fetch=(p,...args)=>{if(String(p).includes("/offer")) ++window.offers;return originalFetch(p,...args);};'});
        const nav=await cdp('Page.navigate',{url:server+'#'+token});
        if(nav.errorText) throw Error('A live session closed its HTTPS entry point: '+nav.errorText);
        await until(()=>read('document.querySelector("#indicator")?.classList.contains("busy")'),5000,'No busy state for occupied browser');
        assert(await read('document.querySelector("#connect").disabled && !location.hash && document.querySelector("#viewer").hidden'));
        assert.equal(await read('window.offers'),0);
        if (snapshots) {
            const {data}=await cdp('Page.captureScreenshot',{format:'png'});
            writeFileSync(join(snapshots,'browser-busy.png'),Buffer.from(data,'base64'));
        }
        console.log('PASS second browser can load HTTPS and see occupied status, no attempt to take control');
    } finally {
        await request('Target.closeTarget',{targetId}).catch(()=>{});
    }
}
// Keep the original browser transport open across temporary-code rotation.
// Input assertions run afterwards so an otherwise frozen viewer cannot pass.
async function exerciseStream(js,seconds) {
    if (!seconds) return;
    await js('window.soakPeer=testPeer');
    const snapshot=()=>js(`(async()=>{
        const v=document.querySelector("video");
        const quality=v.getVideoPlaybackQuality();
        const stats=Array.from((await testPeer.getStats()).values());
        const inbound=stats.find(x=>x.type==="inbound-rtp" && x.kind==="video");
        const audio=stats.find(x=>x.type==="inbound-rtp" && x.kind==="audio");
        return {
            t:performance.now(),remote:testPeer===soakPeer&&testPeer.connectionState==="connected",
            controls:testDC.readyState==="open",play:v.currentTime,
            shown:quality.totalVideoFrames-quality.droppedVideoFrames,missed:quality.droppedVideoFrames,
            decoded:inbound?.framesDecoded||0,audio:audio?.packetsReceived||0,
            freeze:inbound?.freezeCount,nack:inbound?.nackCount,pli:inbound?.pliCount
        };
    })()`);
    const start=await snapshot();
    let before=start;
    const end=start.t+1000*seconds;
    for (let i=0; i<seconds/5; ++i) {
        await delay(Math.max(0,Math.min(end,start.t+(i+1)*5000)-before.t));
        const now=await snapshot();
        assert(now.remote && now.controls,'Original control connection did not survive the interval');
        assert(now.decoded>before.decoded && now.shown>before.shown && now.play>before.play,
            'Video did not progress');
        assert(now.audio>before.audio,'Audio did not progress');
        console.log('Stream',Math.round((now.t-start.t)/1000),'seconds, decoded',now.decoded,
            'shown',now.shown,'dropped',now.missed,'audio',now.audio,
            'freeze',now.freeze,'NACK',now.nack,'PLI',now.pli);
        before=now;
    }
    console.log('PASS uninterrupted browser session, mean video FPS',
        ((before.shown-start.shown)*1000/(before.t-start.t)).toFixed(2));
}
async function scenario(mode) {
    const view=mode==='view';
    const [bin,...args]=process.argv.slice(2);
    const refresh=view && process.env.LUMA_BROWSER_REFRESH==='1';
    const proc=spawn(bin,[...args,mode],{stdio:[refresh?'pipe':'ignore','pipe','inherit']});
    const done=once(proc,'exit');
    const lines=createInterface({input:proc.stdout});
    let targetId, uplink;
    try {
        const line=await Promise.race([
            once(lines,'line').then(([s])=>s),done.then(()=>''),delay(30000,'',{ref:false})]);
        if(!/^TOKEN [a-f0-9]{64}$/i.test(line)) throw Error('No temporary web grant');
        if (mode==='view' && process.env.LUMA_BROWSER_ROUTE==='1') {
            const {checkBrowserRoute}=await import('./browser-route.mjs');
            await checkBrowserRoute(request,server);
        }
        const token=line.slice(6);
        ({targetId}=await request('Target.createTarget',{url:'about:blank'}));
        const {sessionId}=await request('Target.attachToTarget',{targetId,flatten:true});
        const cdp=(method,params)=>request(method,params,sessionId);
        const js=async(expression)=>{
            const r=await cdp('Runtime.evaluate',{expression,awaitPromise:true,returnByValue:true,userGesture:true});
            if(r.exceptionDetails) throw Error('Browser runtime exception on line '+r.exceptionDetails.lineNumber);
            return r.result.value;
        };
        const snapshot=async(name)=>{
            if (!snapshots) return;
            const {data}=await cdp('Page.captureScreenshot',{format:'png'});
            writeFileSync(join(snapshots,name+'.png'),Buffer.from(data,'base64'));
        };
        const size=(width,height)=>cdp('Emulation.setDeviceMetricsOverride',{width,height,mobile:false,deviceScaleFactor:1});
        await size(1280,800);
        await cdp('Page.enable');
        if(latency || process.env.LUMA_BROWSER_CONTROLS==='1') {
            // Always exercise a cross-system browser. Only this disposable
            // target changes its reported platform, before app.js starts.
            const client=[bin,...args].some(x=>/browser-win\.exe$/i.test(x))?'MacIntel':'Win32';
            await cdp('Page.addScriptToEvaluateOnNewDocument',{source:
                'Object.defineProperty(navigator,"platform",{value:'+JSON.stringify(client)+'})'});
        }
        // Observe the actual RTCPeerConnection, including the received RTP
        // counters. Only the opt-in queue redirects the loopback ICE port.
        if (testPaths) {
            // The multi-path fixture updates testPeer only at the actual
            // handover. A pending retry is not the visible media source.
            const {pathsFixture}=await import('./browser-paths.mjs');
            await cdp('Page.addScriptToEvaluateOnNewDocument',{source:pathsFixture(view,mediaLoss)});
        } else {
            await cdp('Page.addScriptToEvaluateOnNewDocument',{source:
                'window.RTCPeerConnection=class extends RTCPeerConnection { constructor(c){super(c); window.testPeer=this;} createDataChannel(...args){return window.testDC=super.createDataChannel(...args);} };'});
        }
        if (!view && (mediaLoss || process.env.LUMA_BROWSER_SHAPED==='1')) {
            assert(!process.env.LUMA_BROWSER_RECOVER, 'Use a fresh loopback queue per WebRTC peer');
            const {shapeMedia}=await import('./browser-shaped.mjs');
            uplink=await shapeMedia(mediaLoss);
            await cdp('Page.addScriptToEvaluateOnNewDocument',{source:uplink.script});
        }
        // A bare IP visit followed by pasting a link only changes the fragment.
        // Chrome can retain the original document and run no startup scripts.
        const invalid='0'.repeat(64);
        if (view) {
            const landing=await cdp('Page.navigate',{url:server});
            assert(!landing.errorText);
            await until(()=>js('document.body?.innerText.includes("复制完整的 HTTPS 访问链接")'),
                4000,'Missing public landing page');
            await js('window.sameTab=true');
        }
        const nav=await cdp('Page.navigate',{url:server+'#'+token});
        if(nav.errorText) throw Error('Loopback navigation '+nav.errorText);
        await until(()=>js('document.querySelector("#indicator")?.className==="ok"'),5000,'Link verification failed');
        assert.equal(await js('location.href'),server);
        assert(await js('!document.body.innerText.includes('+JSON.stringify(token)+')'));
        if (view) {
            assert(await js('window.sameTab===true'));
            await cdp('Page.navigate',{url:server+'#'+invalid});
            await until(()=>js('!location.hash && document.querySelector("#grant").hidden && document.querySelector("#indicator").className==="error"'),
                4000,'Invalid replacement did not clear the previous grant');
            assert(await js('!window.testPeer && document.querySelector("#options").hidden'));
            await cdp('Page.navigate',{url:server+'#'+token.toUpperCase()});
            await until(()=>js('!location.hash && document.querySelector("#indicator").className==="ok"'),
                4000,'A valid replacement must be verified in the same tab');
            assert(await js('!sessionStorage.length && !localStorage.length'));
            console.log('PASS same-tab public page, valid link, rejected replacement and restored access');
        }
        assert.equal(await js('document.querySelector("#grant").textContent'),view?'仅查看':'可控制');
        assert(await js('!window.testPeer'));
        await js('document.querySelector("#systemAudio").checked='+!view);
        await js('document.querySelector("#qualitySelect").value='+edge);
        if(!view) {
            await snapshot('browser-home');
            await size(390,844);
            assert(await js('document.documentElement.scrollWidth<=innerWidth'));
            await snapshot('browser-mobile');
            await size(1280,800);
        }
        if (view && process.env.LUMA_BROWSER_ROUTE==='1') {
            const {checkSignaling}=await import('./browser-signaling.mjs');
            await checkSignaling(js,until);
        }
        const click=async(selector)=>js('document.querySelector('+JSON.stringify(selector)+').click()');
        await click('#connect');
        try {
            await until(()=>js('document.querySelector("#hold")?.hidden && !document.querySelector("#viewer").hidden && document.querySelector("video").videoWidth>0'),
                9000,'No decoded video');
        } catch(e) {
            console.error(await js('JSON.stringify([document.querySelector("#message")?.textContent,document.querySelector("#hold")?.textContent,window.testPeer?.connectionState,window.testPeer?.iceConnectionState])'));
            throw e;
        }
        if (testPaths) {
            const {checkPaths}=await import('./browser-paths.mjs');
            await checkPaths({view,js,until,cdp,loss:mediaLoss?uplink:null});
        }
        assert(await js('!testPeer.getConfiguration().iceServers.length'));
        assert.equal(await js('document.querySelector("#ime").hidden'),view);
        assert.equal(await js('document.querySelector("#mute").hidden'),view);
        if (!view) {
            await js('window.activeBeforeHash=testPeer');
            await cdp('Page.navigate',{url:server+'#'+invalid});
            await until(()=>js('!location.hash'),1200,'Fragment remained visible in active tab');
            assert(await js('testPeer===activeBeforeHash && testPeer.connectionState==="connected" && testDC.readyState==="open"'));
            console.log('PASS fragment navigation cannot replace a playing session');
            if (snapshots && process.env.LUMA_BROWSER_CONTROLS==='1')
                await until(()=>js('document.querySelector("#notice").hidden && document.querySelector("#stats").children.length>0'),4200,'Toolbar not ready');
            await exerciseStream(js,soak);
        }
        if (view && process.env.LUMA_BROWSER_DETAIL==='1') {
            const {checkDetail}=await import('./browser-detail.mjs');
            await checkDetail(js,until,snapshot);
        }
        if (process.env.LUMA_BROWSER_CONTROLS==='1') {
            const {checkPhysicalMouse}=await import('./browser-mouse.mjs');
            await checkPhysicalMouse({view,js,cdp,click});
            const {checkControls}=await import('./browser-controls.mjs');
            await checkControls({view,js,cdp,size,snapshot,click});
        } else {
            if (latency && !view) {
                const {measureClicks}=await import('./browser-latency.mjs');
                await measureClicks({js,cdp});
            }
            const [x,y]=await js('(()=>{let r=document.querySelector("video").getBoundingClientRect();return [r.x+r.width/2,r.y+r.height/2]})()');
            for (const type of ['mouseMoved','mousePressed','mouseReleased'])
                await cdp('Input.dispatchMouseEvent',{type,x,y,button:type==='mouseMoved'?'none':'left',clickCount:1});
            for (const [key,code,n] of [['a','KeyA',65],['F7','F7',118]]) {
                for (const type of ['rawKeyDown','keyUp'])
                    await cdp('Input.dispatchKeyEvent',{type,key,code,windowsVirtualKeyCode:n});
            }
        }
        await click('#zoom');
        assert.equal(await js('document.querySelector("video").clientWidth'),edge);
        await click('#zoom');
        // Query real receiver metrics after two one-second LDP1 windows.
        await delay(Number(process.env.LUMA_TEST_BROWSER_MS||3800));
        const stats=await js(String.raw`(async()=>{
            const result={};
            for(const s of (await testPeer.getStats()).values()){
                if(s.type==='inbound-rtp'&&s.kind==='video') {
                    result.decoded=s.framesDecoded;
                    result.dropped=s.framesDropped;
                    result.width=s.frameWidth;
                    result.height=s.frameHeight;
                    result.bytes=s.bytesReceived;
                    result.fps=s.framesPerSecond;
                }
                if(s.type==='inbound-rtp'&&s.kind==='audio') result.audio=s.packetsReceived;
                if(s.type==='candidate-pair'&&s.nominated) result.rtt=s.currentRoundTripTime*1000;
            }
            result.toolbar=document.getElementById('stats').innerText.replaceAll('\n',' ');
            return result;
        })()`);
        console.log('Chrome WebRTC',mode,stats);
        assert.equal(stats.width,edge);
        assert.equal(stats.height,edge*9/16);
        assert(stats.decoded>=50 && stats.bytes>0);
        assert(view?stats.audio===undefined:stats.audio>30);
        assert.match(stats.toolbar,/[1-9]\d* FPS/);
        if (latency) {
            const label=await js('document.querySelector("#stats span:nth-child(3)").title');
            assert.match(label,/网络往返/);
            assert.match(label,/接收至解码 [0-9.]+ ms/);
            assert.match(label,/解码用时 [0-9.]+ ms/);
        }
        if(process.env.LUMA_BROWSER_SAMPLE){
            // Synthetic text only. Measure decoder pixels, not a scaled screenshot.
            const rgba = Buffer.from(await js(`(()=>{
                const c=document.createElement('canvas');
                c.width=760;c.height=230;
                const ctx=c.getContext('2d');
                ctx.drawImage(document.getElementById('picture'),230,25,760,230,0,0,760,230);
                const data=ctx.getImageData(0,0,760,230).data;
                let s='';
                for(let i=0;i<data.length;i+=16384) s+=String.fromCharCode(...data.subarray(i,i+16384));
                return btoa(s);
            })()`),'base64');
            const src = readFileSync('target/browser-reference.bgra');
            let error=0,gray=0,grayN=0,n=0;
            for(let y=0;y<230;y++)for(let x=0;x<760;x++){
                const i=(y*760+x)*4,j=((y+25)*1920+x+230)*4;
                if(Math.max(src[j],src[j+1],src[j+2])<30) continue;
                const mono = Math.abs(src[j]-src[j+2])<4;
                for(let c=0;c<3;c++){
                    const d=Math.abs(src[j+2-c]-rgba[i+c]);
                    error+=d;n++;
                    if(mono){gray+=d;grayN++;}
                }
            }
            assert(n>1000 && grayN>100);
            console.log('WebRTC text MAE', (error/n).toFixed(3), 'gray', (gray/grayN).toFixed(3));
        }
        if(!view) {
            await snapshot('browser-session');
            await checkOccupied(token);
            assert(await js('testPeer.connectionState === "connected" && testDC.readyState === "open"'));
        }
        if (!view && process.env.LUMA_BROWSER_RECOVER) {
            await js('window.oldPeer=testPeer;testDC.close()');
            try {
                await until(()=>js('window.testPeer!==window.oldPeer && window.testPeer.connectionState==="connected" && document.getElementById("hold").hidden && document.querySelector("video").videoWidth==='+edge),
                    13500,'Browser did not automatically reconnect');
            } catch(e) {
                console.error('Rejoin state',await js('JSON.stringify([testPeer===oldPeer,testPeer.connectionState,testDC.readyState,document.visibilityState,document.querySelector("#indicator").textContent,document.querySelector("#hold").textContent,document.querySelector("#message").textContent])'));
                throw e;
            }
            await delay(3200);
            assert.match(await js('document.querySelector("#stats").innerText'),/[1-9]\d* FPS/);
            console.log('PASS regenerated WebRTC transport with the same grant, no user action');
        }
        if (!view) {
            // The last release and BYE can encounter congestion too. A click
            // on Disconnect must win over the normal automatic recovery path.
            await js(`(()=>{
                const original=window.fetch;
                window.afterLeave=0;
                window.fetch=(url,...args)=>{
                    if (/\\/(info|offer)$/.test(String(url))) ++window.afterLeave;
                    return original(url,...args);
                };
                Object.defineProperty(testDC,'bufferedAmount',{value:65537});
                document.querySelector('#leave').click();
            })()`);
            await delay(1550);
            assert.equal(await js('window.afterLeave'),0,'Disconnect restarted link verification');
            assert(await js('testPeer.connectionState==="closed"'));
            console.log('PASS deliberate disconnect prevents retry even with a congested input queue');
        } else if (refresh) {
            await js('window.beforeEdit=testPeer;window.editTime=document.querySelector("video").currentTime');
            const edited=once(lines,'line');
            proc.stdin.write('m');
            const [status]=await Promise.race([edited,done,delay(3800,['timeout'],{ref:false})]);
            assert(status==='EDITED','Host did not apply the access changes');
            await checkOccupied(token);
            await until(()=>js('beforeEdit===testPeer && testPeer.connectionState==="connected" && testDC.readyState==="open" && document.querySelector("video").currentTime>editTime+0.7'),
                3400,'Changing other grants interrupted the active stream');
            proc.stdin.end('r');
            await until(()=>js('document.querySelector("#viewer").hidden && document.querySelector("#message").textContent.includes("共享端已结束会话")'),
                3300,'Revoking this grant did not close the active stream');
            console.log('PASS enabled first link after native READY, edited unrelated grants and password in-place, revoked the current WebRTC session');
        } else await click('#leave');
        assert(await js('document.querySelector("#viewer").hidden'));
        const [code]=await Promise.race([done,delay(4200,[-1],{ref:false})]);
        assert.equal(code,0,'Host input, transport, or clean shutdown assertion failed');
        uplink?.verify();
    } finally {
        uplink?.close();
        lines.close();
        if(proc.exitCode===null && proc.signalCode===null) {
            proc.kill('SIGKILL');
            await done;
        }
        if(targetId) await request('Target.closeTarget',{targetId}).catch(()=>{});
    }
}
try {
    if (process.argv[2]==='--displays-only') {
        const {checkDisplays}=await import('./browser-displays.mjs');
        await checkDisplays(request);
    } else for (const mode of (latency || mediaLoss ? ['control'] : ['view','control'])) await scenario(mode);
} finally {
    child.kill();
    await closing;
    rmSync(prefix,{recursive:true,force:true,maxRetries:5,retryDelay:150});
}
