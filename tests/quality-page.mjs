// Node 22+, Chrome. A private temporary profile, connection via CDP pipe.
// No system desktop, live secrets, clipboard, or external network is needed.
import {spawn} from 'node:child_process';
import {existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync, mkdirSync} from 'node:fs';
import {once} from 'node:events';
import {pathToFileURL} from 'node:url';
import {setTimeout as delay} from 'node:timers/promises';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import assert from 'node:assert/strict';

const chrome = [process.env.CHROME,
    '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
    '/usr/bin/chromium','/usr/bin/google-chrome'].find(p=>p && existsSync(p));
assert(chrome, 'Set CHROME to a local Chrome installation');
const version=readFileSync('Cargo.toml','utf8').match(/^version = "([^"]+)"/m)[1];
const report='dist/Luma-Direct-'+version+'-Quality.html';
assert(existsSync(report), 'Run scripts/test-quality.sh first');
const prefix = mkdtempSync(join(tmpdir(),'luma-browser-'));
const child = spawn(chrome,['--headless=new','--user-data-dir='+prefix,'--no-first-run',
    '--no-default-browser-check','--disable-background-networking','--disable-sync','--disable-default-apps',
    '--disable-component-update','--disable-extensions','--disable-breakpad','--disable-features=MediaRouter,OptimizationHints,Translate',
    '--remote-debugging-pipe','--mute-audio',
    '--host-resolver-rules=MAP * ~NOTFOUND','about:blank'],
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

try {
    const {targetId}=await request('Target.createTarget',{url:'about:blank'});
    const {sessionId}=await request('Target.attachToTarget',{targetId,flatten:true});
    const cdp=(method,params)=>request(method,params,sessionId);
    const run=async expression=>(await cdp('Runtime.evaluate',{expression,returnByValue:true,awaitPromise:true})).result.value;
    await cdp('Page.enable');
    await cdp('Network.enable');
    await cdp('Network.setBlockedURLs',{urls:['http://*','https://*']});
    const target=pathToFileURL(report).href;
    const out=await cdp('Page.navigate',{url:target});
    assert(!out.errorText);
    await until(()=>run('!!document.querySelector("output")?.innerText.includes("%") && typeof ready!=="undefined" && ready'),5000,'Sample data unavailable');
    assert(await run('imgs.every(im=>im.naturalWidth===2560&&im.naturalHeight===1440&&im.complete)'));
    assert(await run('document.body.textContent.includes("'+version+'")&&document.querySelectorAll("table tbody tr").length===2'));
    assert(await run('mode===3 && zoom===2 && base.complete && base.naturalWidth===1920'));
    for(const [width,height,dpr] of [[1360,850,1],[375,812,2],[320,720,1]]) {
        await cdp('Emulation.setDeviceMetricsOverride',{width,height,mobile:width<500,deviceScaleFactor:dpr});
        await run('el("#mode button:last-child").click();el("#zoom button:nth-child(2)").click();slider.value=48;paint()');
        await delay(180);
        const dims=await run('[document.documentElement.scrollWidth,innerWidth,cv.width,cv.height]');
        console.log('Quality page',width,dims);
        assert(dims[0]<=dims[1]+1);
        assert(await run('[...document.querySelectorAll("button,.group,.range")].every(n=>n.scrollWidth<=n.clientWidth+1)'));
        for(const i of [0,2,1]){
            await run('document.querySelectorAll("#profiles button")['+i+'].click()');
            await until(()=>run('ready&&profile==='+i),5000,'resolution switch');
            const edge=[1920,2560,3840][i], cap=[40,64,100][i];
            assert(await run('imgs.every(im=>im.complete&&im.naturalWidth==='+edge+'&&im.naturalHeight==='+edge+'*9/16)'));
            assert(await run('el("#settings").textContent.includes("'+cap+' Mbps")&&el("#size").textContent.startsWith("'+edge+'")'));
            assert(await run('el("#profiles button[aria-pressed=true]").textContent==='+JSON.stringify(["1080p","2K","4K"][i])));
            assert(await run('Number(el("tbody tr:nth-child(2) td:nth-child(4)").innerText)<Number(el("tbody tr td:nth-child(4)").innerText)'));
            assert(await run('["#source","#old","#new"].every(v=>el(v).href.startsWith("data:image/png;base64,")&&el(v).download.startsWith("'+edge+'-"))'));
        }
        // Holding the layout fixed, the base and the dense sample must
        // have distinct real pixels, not only different screen labels.
        assert(await run(`(() => {
            const columns=()=>ctx.getImageData(5,5,cv.width-10,cv.height-10).data;
            slider.value=0;paint();const dense=columns();
            slider.value=100;paint();const original=columns();
            slider.value=48;paint();
            return dense.some((px,i)=>px!==original[i]);
        })()`));
        if(process.argv.includes('--preview')) {
            const data=(await cdp("Page.captureScreenshot",{format:"png",captureBeyondViewport:false})).data;
            mkdirSync('target/quality-report',{recursive:true});
            writeFileSync('target/quality-report/comparison-'+width+'.png',Buffer.from(data,'base64'));
        }
        for(const m of [1,2,3,0]) {
            await run('document.querySelectorAll("#mode button")['+m+'].click()');
            assert.equal(await run('slider.disabled'),m!==0&&m!==3);
            for(const z of [0,1,2]) {
                await run('document.querySelectorAll("#zoom button")['+z+'].click()');
                assert.equal(await run('zoom'),[1,2,4][z]);
            }
        }
        for(const val of [0,43,100]) {
            const o=await run('slider.value='+val+';slider.dispatchEvent(new Event("input"));el("output").textContent');
            assert.equal(o,val+'%');
        }
    }
    console.log('PASS 1080p / 1440p / 4K offline samples, slider, original and enhanced views, 1/2/4x renders');
} finally {
    child.kill();
    await closing;
    rmSync(prefix,{recursive:true,force:true,maxRetries:5,retryDelay:150});
}
