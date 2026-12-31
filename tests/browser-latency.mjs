// Only used with the synthetic loopback Mac host. Its top-left patch changes
// after a complete left press/release reaches the host through WebRTC.
import assert from 'node:assert/strict';
import {setTimeout as delay} from 'node:timers/promises';

export async function measureClicks({js,cdp}) {
    const [x,y] = await js(`(()=>{
        const v=document.querySelector('video'), r=v.getBoundingClientRect();
        window.response={start:0,values:[],events:[]};
        const probe=document.createElement('canvas');
        probe.width=probe.height=1;
        const c=probe.getContext('2d',{willReadFrequently:true});
        const state=window.response;
        const frame=(when,meta)=>{
            if (state.start) {
                c.drawImage(v,20,20,1,1,0,0,1,1);
                const changed=c.getImageData(0,0,1,1).data[0]>128;
                if(changed!==!!(state.values.length%2)) {
                    state.values.push(Math.round(Math.max(when,meta.expectedDisplayTime)-state.start));
                    state.start=0;
                }
            }
            if(!state.done) v.requestVideoFrameCallback(frame);
        };
        const surface=document.querySelector('#surface');
        surface.addEventListener('pointerup',e=>{
            if(e.button===0 && e.isPrimary) state.start=performance.now();
        },true);
        const original=testDC.send.bind(testDC);
        testDC.send=b=>{
            if(b instanceof ArrayBuffer && b.byteLength===12) {
                const d=new DataView(b);
                state.events.push([0,4,8].map(i=>d.getInt32(i)));
            }
            original(b);
        };
        v.requestVideoFrameCallback(frame);
        return [r.x+r.width/2,r.y+r.height/2];
    })()`);
    const mouse=(type,buttons,dx=0,dy=0)=>cdp('Input.dispatchMouseEvent',{
        type,x:x+dx,y:y+dy,button:type==='mouseMoved'?'none':'left',buttons,
        clickCount:type==='mouseMoved'?0:1,pointerType:'mouse'
    });
    await delay(650);
    const count=16;
    for(let i=0;i<count;i++) {
        await mouse('mouseMoved',0,(i%3-1)*10);
        await mouse('mouseMoved',0);
        await mouse('mousePressed',1);
        await delay(34);
        await mouse('mouseReleased',0);
        const start=performance.now();
        while(await js('response.values.length')<=i) {
            assert(performance.now()-start<2500,'Missed visible click '+i);
            await delay(14);
        }
        await delay(60);
    }
    const {values,events}=await js('response.done=true;delete testDC.send; response');
    const metrics=await js(`(async()=>{
        for (const r of (await testPeer.getStats()).values()) {
            if (r.type!=='inbound-rtp' || r.kind!=='video') continue;
            const average=(s,n)=>Math.round((s||0)*10000/Math.max(1,n))/10;
            return {jitterMs:average(r.jitterBufferDelay,r.jitterBufferEmittedCount),
              decodingMs:average(r.totalDecodeTime,r.framesDecoded),
              processingMs:average(r.totalProcessingDelay,r.framesDecoded),
              dropped:r.framesDropped,freezes:r.freezeCount};
        }
    })()`);
    values.sort((a,b)=>a-b);
    console.log('Click to presented patch (ms)',JSON.stringify({n:count,median:(values[count/2-1]+values[count/2])/2,
        p90:values[Math.ceil(count*.9)-1],max:values[count-1],...metrics,values}));
    let downs=0,ups=0,held=false,drags=0;
    for(const [kind,button,down] of events) {
        if(kind===1 && held) drags++;
        if(kind!==3) continue;
        assert.equal(button,1);
        assert.equal(!!down,!held);
        held=!!down;
        if(held) downs++; else ups++;
    }
    assert.equal(downs,count);
    assert.equal(ups,count);
    assert.equal(drags,0,'Stationary physical clicks must not inject drags while held');
}
