// Private loopback only. The temporary link never leaves the two child processes.
import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {once} from 'node:events';
import {existsSync,mkdtempSync,rmSync} from 'node:fs';
import {createInterface} from 'node:readline';
import {setTimeout as sleep} from 'node:timers/promises';
import {join} from 'node:path';
import {tmpdir} from 'node:os';

const executable=[process.env.CHROME,'/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
    '/usr/bin/chromium','/usr/bin/google-chrome'].find(x=>x&&existsSync(x));
assert(executable,'Set CHROME to a local Chrome installation');
const edge=Number(process.env.LUMA_BROWSER_EDGE||2560);
assert([2560,3840].includes(edge));
const prefix=mkdtempSync(join(tmpdir(),'display-'));
const chrome=spawn(executable,['--use-mock-keychain','--disable-gpu','--disable-features=MediaRouter,OptimizationHints,Translate',
    '--headless=new','--user-data-dir='+prefix,'--no-first-run',
    '--disable-background-networking','--disable-sync','--disable-default-apps','--disable-component-update',
    '--disable-extensions','--disable-breakpad','--no-default-browser-check','--no-proxy-server',
    '--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.1','--remote-debugging-pipe',
    '--allow-insecure-localhost','--allow-loopback-in-peer-connection','--mute-audio','about:blank'],
    {stdio:['ignore','ignore','ignore','pipe','pipe']});
const closing=once(chrome,'exit');
const app=spawn(process.argv[2],[],{stdio:['ignore','pipe','inherit']});
const done=once(app,'exit');
const calls=new Map();
let seq=0,buffer='',sessionId;
chrome.stdio[4].setEncoding('utf8');
chrome.stdio[4].on('data',chunk=>{
    buffer+=chunk;
    for(let n;(n=buffer.indexOf('\0'))!==-1;){
        const value=JSON.parse(buffer.slice(0,n));
        buffer=buffer.slice(n+1);
        calls.get(value.id)?.(value);
        calls.delete(value.id);
    }
});
function request(method,params={}) {
    const id=++seq;
    return new Promise((resolve,reject)=>{
        const timer=setTimeout(()=>reject(Error(method+' timed out')),5000);
        calls.set(id,msg=>{
            clearTimeout(timer);
            if(msg.error) reject(Error(method+' failed'));
            else resolve(msg.result);
        });
        chrome.stdio[3].write(JSON.stringify({id,method,params,sessionId})+'\0');
    });
}
async function js(expression) {
    const r=await request('Runtime.evaluate',{expression,returnByValue:true,userGesture:true});
    if(r.exceptionDetails)throw Error('Unexpected page error');
    return r.result.value;
}
async function until(expression,stage) {
    const start=performance.now();
    while(performance.now()-start<5200) {
        if(await js(expression))return;
        await sleep(50);
    }
    throw Error('Timeout waiting for '+stage);
}
try {
    const lines=createInterface({input:app.stdout});
    const line=await Promise.race([once(lines,'line').then(x=>x[0]),done.then(()=>''),sleep(4000,'',{ref:false})]);
    if(!/^TOKEN [a-f0-9]{64}$/i.test(line)) throw Error('No private loopback listener, status '+(app.exitCode??app.signalCode??'pending'));
    const {targetId}=await request('Target.createTarget',{url:'about:blank'});
    ({sessionId}=await request('Target.attachToTarget',{targetId,flatten:true}));
    await request('Page.enable');
    await request('Emulation.setDeviceMetricsOverride',{width:1700,height:950,mobile:false,deviceScaleFactor:1});
    await request('Page.addScriptToEvaluateOnNewDocument',{source:`
        Object.defineProperty(navigator, 'platform', {value:'Win32'});
        window.revisions=[];
        const send=RTCDataChannel.prototype.send;
        RTCDataChannel.prototype.send=function(bytes){
            if(bytes instanceof ArrayBuffer && bytes.byteLength===8) {
                const d=new DataView(bytes);
                if(d.getUint32(0)===0x4c444131) revisions.push(d.getUint32(4));
            }
            return send.call(this,bytes);
        };`});
    assert(app.exitCode===null);
    const page=await request('Page.navigate',{url:'https://127.0.0.1:49329/#'+line.slice(6)});
    assert(!page.errorText);
    await until('document.querySelector("#indicator")?.className==="ok"','link verification');
    await js(`document.querySelector("#qualitySelect").value="${edge}";
        document.querySelector("#systemAudio").checked=false;
        document.querySelector("#connect").click()`);
    await until('document.querySelector("#hold")?.hidden && document.querySelector("video").videoWidth>0','first frame');
    if (process.env.LUMA_TEST_DISPLAY_SLEEP) {
        assert.equal(await js('document.querySelector("video").videoWidth'),960);
        await sleep(18500);
        assert.equal(await js('document.querySelector("video").videoWidth'),960);
        await until(`document.querySelector('video').videoWidth===${edge}`,'full-resolution wake');
        console.log('PASS WebRTC stayed up through 21 s of display sleep and decoded the requested desktop');
    }
    for(const [index,id] of [1,2,1,2].entries()){
        const selector='#displayTabs button[data-screen="'+id+'"]';
        if(index)await js('document.querySelector('+JSON.stringify(selector)+').click()');
        await until(`document.querySelector('${selector}')?.disabled && document.querySelector('#displayTabs').getAttribute('aria-busy')==='false' && revisions.at(-1)===${index+1}`,'screen '+id);
        await until(`(()=>{const v=document.querySelector('video'),c=document.createElement('canvas').getContext('2d');
            c.drawImage(v,0,0,1,1);
            return v.videoWidth===${id===1?edge:1920} && v.videoHeight===${id===1?edge*9/16:1080} && c.getImageData(0,0,1,1).data[${id===1?2:1}]>175;})()`,'decoded color '+id);
        assert.deepEqual(await js("Array.from(document.querySelectorAll('#displayTabs button[data-screen]'),x=>x.textContent)"),['主屏','副屏']);
        const point=await js('(()=>{const r=document.querySelector("video").getBoundingClientRect();return {x:r.x+r.width/2,y:r.y+r.height/2};})()');
        for (const type of ['mouseMoved','mousePressed','mouseReleased']) {
            await request('Input.dispatchMouseEvent',{...point,type,button:type==='mouseMoved'?'none':'left',buttons:type==='mousePressed'?1:0,clickCount:1});
        }
        if(index===0 || index===3){
            const ctrl={key:'Control',code:index ? 'ControlRight' : 'ControlLeft',
                        location:index ? 2 : 1,windowsVirtualKeyCode:17};
            const space={key:' ',code:'Space',windowsVirtualKeyCode:32};
            const c={key:'c',code:'KeyC',windowsVirtualKeyCode:67};
            const v={key:'v',code:'KeyV',windowsVirtualKeyCode:86};
            for(const [type,key,modifiers] of [['rawKeyDown',ctrl,2],['rawKeyDown',space,2],
                ['keyUp',space,2],['keyUp',ctrl,0],['rawKeyDown',ctrl,2],['rawKeyDown',c,2],
                ['keyUp',c,2],['rawKeyDown',v,2],['keyUp',v,2],['keyUp',ctrl,0]]) {
                await request('Input.dispatchKeyEvent',{type,...key,modifiers});
            }
        }
        await sleep(140);
    }
    assert.deepEqual(await js('revisions'),[1,2,3,4]);
    await js('document.querySelector("#leave").click()');
    const [exit]=await Promise.race([done,sleep(3500,[-1],{ref:false})]);
    assert.equal(exit,0);
    console.log(`PASS Chrome WebRTC ${edge} × ${edge*9/16}, four decoded frames on two screens, ordered acknowledgements and clicks`);
} finally {
    if(app.exitCode===null && !app.signalCode)app.kill();
    chrome.kill();
    await Promise.all([closing,done]);
    rmSync(prefix,{recursive:true,force:true,maxRetries:5,retryDelay:150});
}
