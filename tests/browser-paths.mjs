// Two independently negotiated, strictly loopback WebRTC routes. Only the
// in-memory SDP of this synthetic test is changed. Never contact public STUN.
import assert from 'node:assert/strict';

export function pathsFixture(view,mediaLoss) {
    return '('+function(signalOnly,mediaLoss) {
        for (const type of ['loadeddata','playing']) window.addEventListener(type,e=>{
            if (window.pathTest?.blocked && e.target.classList?.contains('web-preview'))
                e.stopImmediatePropagation();
        },true);
        const fetchLocal=window.fetch.bind(window);
        const report=window.pathTest={offers:0, verified:0, paths:[], activations:[], probes:[], warmed:0,
            stale:0, sent:0, reset:0, retries:0, external:false, blocked:false, wrongKey:0, pongs:0};
        window.fetch=async (url,opts)=>{
            const res=await fetchLocal(url,opts);
            if (url==='/v1/info' && res.ok) {
                const info=await res.json();
                ++report.verified;
                if (info.paths!==0 || info.stun!==false) report.external=true;
                return new Response(JSON.stringify({...info,paths:1,stun:false}),
                    {headers:{'Content-Type':'application/json'}});
            }
            if (url==='/v1/offer') ++report.offers;
            return res;
        };
        const read=b=>b instanceof ArrayBuffer ? new Uint8Array(b) :
            ArrayBuffer.isView(b) ? new Uint8Array(b.buffer,b.byteOffset,b.byteLength) : new Uint8Array();
        const tag=b=>String.fromCharCode(...read(b).subarray(0,4));
        const Original=window.RTCPeerConnection;
        window.RTCPeerConnection=class extends Original {
            constructor(opts) {
                if (opts.iceServers?.length) {report.external=true;throw Error('STUN on loopback');}
                super(opts);
                this.which=report.paths.length;
                report.paths.push(this);
                report.probes.push(0);
            }
            async setRemoteDescription(answer) {
                if (this.which===0 && signalOnly)
                    answer={...answer,sdp:answer.sdp.replace(/^a=candidate:.*\r?\n/gm,'')};
                if (this.which===1 && !signalOnly)
                    await new Promise(done=>setTimeout(done,420));
                return super.setRemoteDescription(answer);
            }
            createDataChannel(...args) {
                const dc=super.createDataChannel(...args), index=this.which;
                this.input=dc;
                dc.addEventListener('message',e=>{
                    switch(tag(e.data)) {
                    case 'PONG': if (report.blocked && report.activations.length===3) ++report.pongs;break;
                    case 'LUE1': ++report.probes[index];break;
                    case 'LUW1': ++report.warmed;break;
                    case 'LUQ1': ++report.retries;break;
                    case 'LUA1':
                        report.activations.push([index,new DataView(e.data).getUint32(8)]);
                        window.testPeer=this;
                        window.testDC=dc;
                        break;
                    }
                });
                const send=dc.send.bind(dc);
                dc.send=b=>{
                    if(tag(b)==='LUE1' && index===(mediaLoss?1:0) && !signalOnly) {
                        return setTimeout(()=>{if(dc.readyState==='open')send(b);},40);
                    }
                    const data=read(b);
                    if(data.length===12 && data[0]===0) {
                        if (data[3]===5 && report.blocked) {++report.wrongKey;return;}
                        if (data[3]===6) ++report.reset;
                        if (data[3]===3) ++report.sent;
                        if (window.testDC!==dc) ++report.stale;
                    }
                    return send(b);
                };
                return dc;
            }
        };
    }.toString() + ')(' + JSON.stringify(view) + ','+JSON.stringify(mediaLoss)+')';
}
export async function checkPaths({view,js,until,cdp,loss}) {
    try {
        if (loss) {
            await until(()=>js('pathTest.probes.length===2 && pathTest.probes.every(n=>n>=3)'),4500,'Paths did not respond');
            assert.deepEqual(await js('pathTest.activations'),[[0,0]]);
            loss.loseVideo();
        }
        await until(()=>js('pathTest.activations.some(([i,kind])=>i===1 && kind===1)'),7500,'Full ICE path did not activate');
        assert.equal(await js('pathTest.external'),false);
        assert.equal(await js('pathTest.paths.length'),2);
        assert.equal(await js('pathTest.offers'),1);
        if (view) {
            assert.deepEqual(await js('pathTest.activations'),[[1,1]]);
            console.log('PASS HTTPS signaling alone can establish full ICE without any working VPN media path');
        } else {
            assert.deepEqual(await js('pathTest.activations.slice(0,2)'),[[0,0],[1,1]]);
            assert.equal(await js('pathTest.warmed'),1);
            assert(await js('pathTest.probes.every(n=>n>=3)'));
            await until(()=>js('document.getElementById("picture").videoWidth && document.querySelector("#hold").hidden && document.querySelectorAll("video").length===1'),2500,'Old rendering surface retained');
            if (loss) {
                assert.equal(await js('pathTest.stale'),0);
                console.log('PASS backup delivers a new picture after losing large video packets with healthy control heartbeats');
                return;
            }
            console.log('PASS faster independent UDP path activated only after echo and first-frame checks');
            await js('window.goodPicture=document.querySelector("#picture");pathTest.blocked=true;pathTest.paths[1].close()');
            await until(()=>js('pathTest.activations.length===3 && testPeer===pathTest.paths[0]'),5400,'No fallback to the authenticated path');
            assert.deepEqual(await js('pathTest.activations[2]'),[0,256]);
            await until(()=>js('pathTest.pongs>0 && document.querySelector(".web-preview")?.readyState>=2'),
                3900,'No response on live backup data channel');
            assert(await js('document.querySelector("#picture")===goodPicture'));
            for (const type of ['rawKeyDown','keyUp'])
                await cdp('Input.dispatchKeyEvent',{type,key:'b',code:'KeyB',windowsVirtualKeyCode:66});
            assert.equal(await js('pathTest.wrongKey'),0,'PONG re-enabled input before a new picture');
            await js('pathTest.blocked=false;document.querySelector(".web-preview").dispatchEvent(new Event("loadeddata"))');
            console.log('PASS live control heartbeat cannot enable input on a stale picture');
            await until(()=>js('testDC.readyState==="open" && window.goodPicture!==document.getElementById("picture") && document.getElementById("picture").videoWidth>0 && document.querySelector("#hold").hidden'),4200,'No video on fallback');
            assert.equal(await js('pathTest.offers'),1);
            assert.equal(await js('pathTest.stale'),0);
            console.log('PASS direct path loss returns to the original connection without another HTTPS offer');
            if (process.env.LUMA_BROWSER_PATHS_RETRY==='1') {
                await until(()=>js('pathTest.activations.length===4 && testPeer===pathTest.paths[2]'),
                    21300,'Full ICE did not recover on the original grant');
                assert.deepEqual(await js('pathTest.activations[3]'),[2,1]);
                assert.deepEqual(await js('[pathTest.offers,pathTest.retries,pathTest.external,pathTest.paths.filter(p=>p.connectionState!=="closed").length]'),[1,1,false,2]);
                console.log('PASS full ICE retry via active data channel without a third live connection or second HTTP offer');
            }
        }
    } catch(e) {
        console.error('Route test',await js('JSON.stringify({...pathTest,paths:pathTest.paths.map(p=>[p.connectionState,p.iceConnectionState,p.input.readyState])})'));
        throw e;
    }
}
