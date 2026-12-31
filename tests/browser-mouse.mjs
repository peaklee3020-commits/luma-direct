// Exercise native Chrome pointer dispatch in the loopback test profile. Only
// the test data channel is instrumented. No operating-system events are posted.
import assert from 'node:assert/strict';
import {setTimeout as delay} from 'node:timers/promises';

export async function checkPhysicalMouse({view,js,cdp,click}) {
    const position=()=>js(`(()=>{
        const v=document.querySelector('video').getBoundingClientRect();
        return [v.x+v.width/2,v.y+v.height/2,v.width,v.height];
    })()`);
    const pointer=(type,button,buttons,x,y)=>cdp('Input.dispatchMouseEvent',{
        type,x,y,button,buttons,clickCount:type==='mouseMoved'?0:1,pointerType:'mouse'
    });
    const move=(x,y,held=0)=>pointer('mouseMoved','none',held,x,y);
    const press=(x,y,b='left',mask=1)=>pointer('mousePressed',b,mask,x,y);
    const up=(x,y,b='left',mask=0)=>pointer('mouseReleased',b,mask,x,y);
    const read=()=>js('pointerLog.splice(0)');
    await js(`(()=>{
        window.pointerLog=[];
        window.originalMouseSend=testDC.send;
        const send=testDC.send.bind(testDC);
        testDC.send=b=>{
            if(b instanceof ArrayBuffer && b.byteLength===12 && new DataView(b).getUint32(0)<=8) {
                const v=new DataView(b);
                pointerLog.push([0,4,8].map(i=>v.getInt32(i)));
            } else send(b);
        };
    })()`);
    try {
        const [x,y]=await position();
        await move(x,y);
        if(view) {
            await press(x,y);
            await move(x+20,y+4,1);
            await up(x+20,y+4);
            assert.deepEqual(await read(),[]);
            console.log('PASS physical mouse cannot control a read-only view');
            return;
        }
        await read();
        for(const [button,mask,which] of [['left',1,1],['right',2,2],['middle',4,3]]) {
            await press(x,y,button,mask);
            await move(x,y,mask);
            await up(x,y,button);
            const events=await read();
            assert.equal(events[0][0],1);
            assert(Math.abs(events[0][1]-32768)<100 && Math.abs(events[0][2]-32768)<100);
            assert.deepEqual(events.slice(1),[[3,which,1],[3,which,0]]);
        }
        // Emulate a congested ordered channel in this disposable tab. A
        // click must flush its own endpoint before down, even while busy.
        const congested=await js(`(()=>{
            const surface=document.querySelector('#surface');
            const r=document.querySelector('video').getBoundingClientRect();
            const at=(type,step)=>surface.dispatchEvent(new PointerEvent(type,{
                pointerId:77,pointerType:'mouse',isPrimary:true,bubbles:true,
                button:type==='pointermove'?-1:0,buttons:type==='pointerdown'?1:0,
                clientX:r.x+r.width*(.25+step/2048),clientY:r.y+r.height*.5
            }));
            const flood=()=>{for(let i=1;i<=512;i++) at('pointermove',i);};
            const busy=()=>Object.defineProperty(testDC,'bufferedAmount',{value:300,configurable:true});
            const clear=()=>{
                delete testDC.bufferedAmount;
                testDC.dispatchEvent(new Event('bufferedamountlow'));
            };
            const drain=()=>pointerLog.splice(0);
            busy(); flood();
            const early=drain().length;
            at('pointerdown',256);
            at('pointerup',256);
            clear();
            const click=drain();
            busy(); flood(); clear();
            const final=drain();
            busy(); flood(); window.dispatchEvent(new Event('blur')); clear();
            return {early,click,final,cancelled:drain()};
        })()`);
        assert.equal(congested.early,0);
        assert.deepEqual(congested.click.slice(1),[[3,1,1],[3,1,0]]);
        assert.equal(congested.click[0][0],1);
        assert(Math.abs(congested.click[0][1]-65535*.375)<100);
        assert.equal(congested.final.length,1);
        assert(Math.abs(congested.final[0][1]-32768)<100);
        assert.deepEqual(congested.cancelled,[[6,0,0]]);
        console.log('PASS 512 queued mouse positions coalesced, click ordering and blur reset');
        // Moving the pointer must still produce a genuine drag. A release
        // outside the video must clamp the endpoint before releasing once.
        await press(x,y);
        await move(x+32,y+32,1);
        await move(x,1,1);
        await up(x,1);
        const drag=await read();
        assert.deepEqual(drag.filter(e=>e[0]===3),[[3,1,1],[3,1,0]]);
        assert(drag.some(([kind,dx,dy])=>kind===1 && dx>32800 && dy>32800));
        assert.equal(drag.at(-2)[0],1);
        assert.equal(drag.at(-2)[2],0);
        assert.equal(drag.at(-1)[0],3);

        // Scaled Windows displays use CSS pixels for the pointer and physical
        // pixels for 1:1 video. Use the yellow button and sidebar positions
        // from the synthetic 1920 x 1080 Mac home fixture.
        const viewport=await js('({width:innerWidth,height:innerHeight,deviceScaleFactor:devicePixelRatio})');
        const resize=async options=>{
            await cdp('Emulation.setDeviceMetricsOverride',{mobile:false,...options});
            await js('new Promise(done=>requestAnimationFrame(()=>requestAnimationFrame(()=>done(true))))');
        };
        try {
            for (const [width,height,deviceScaleFactor] of [[1234,798,1.25],[1366,768,1.5]]) {
                await resize({width,height,deviceScaleFactor});
                const [cx,cy,vw,vh]=await position();
                for (const [tx,ty] of [[39,275],[111.5,458.5]]) {
                    const nx=tx/1920,ny=ty/1080;
                    const px=cx+(nx-.5)*vw,py=cy+(ny-.5)*vh;
                    await move(px,py);
                    await read();
                    await press(px,py);
                    await up(px,py);
                    const [at,...edges]=await read();
                    assert.equal(at[0],1);
                    assert(Math.hypot((at[1]/65535-nx)*1920,(at[2]/65535-ny)*1080)<2);
                    assert.deepEqual(edges,[[3,1,1],[3,1,0]]);
                }
                await click('#zoom');
                assert(await js('(()=>{const v=document.querySelector("video");return Math.abs(v.getBoundingClientRect().width*devicePixelRatio-v.videoWidth)<1})()'));
                await click('#zoom');
            }
            console.log('PASS Windows 125/150% scaling, Mac home targets and physical 1:1 video width');
        } finally {
            await resize(viewport);
            await read();
        }

        // Pointer capture is a best-effort aid, including under 1:1 zoom.
        await click('#zoom');
        await delay(30);
        await js('document.querySelector("#surface").setPointerCapture=()=>{throw new Error("capture unavailable")}');
        const [u,v,w,h]=await position();
        const px=Math.round(u-w*.05), py=Math.round(v+h*.08);
        await move(px,py);
        await read();
        await press(px,py);
        await up(px,py);
        const zoom=await read();
        assert.equal(zoom[0][0],1);
        assert(Math.abs(zoom[0][1]-65535*.45)<100 && Math.abs(zoom[0][2]-65535*.58)<100);
        assert.deepEqual(zoom.slice(1),[[3,1,1],[3,1,0]]);
        await press(px,py);
        await up(px,2);
        const release=await read();
        assert.deepEqual(release.filter(e=>e[0]===3),[[3,1,1],[3,1,0]]);
        await press(px,py);
        await js('window.dispatchEvent(new Event("blur"))');
        await up(px,py);
        const blur=await read();
        assert.deepEqual(blur.filter(e=>e[0]!==1),[[3,1,1],[6,0,0]]);
        await click('#zoom');
        // Leaving the video restores the touch cursor before the mobile suite.
        await move(x,y);
        await move(2,1);
        console.log('PASS physical left/right/middle, no stationary drag, real drag, edge release, 1:1 scale, capture failure and focus loss');
    } finally {
        await js('delete document.querySelector("#surface").setPointerCapture; testDC.send=originalMouseSend; delete window.originalMouseSend; delete window.pointerLog');
    }
}
