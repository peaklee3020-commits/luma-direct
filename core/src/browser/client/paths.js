'use strict';

// The original address stays usable for signaling and as a media fallback.
// The second PeerConnection gets its own ICE credentials and DTLS handshake.
// No alternate grant, input session, capture or TURN service is created.
function makeWebPaths(session, withAudio, allowMapping, hooks) {
    const {current, present, prepare, ready, flush, send, message, lost} = hooks;
    const slots = [null,null];
    let owner, generation=0, request, trial, barrier, closed=false, failureTimer;
    const maximum=24*1024, fragment=244;
    const encoder=new TextEncoder(), decoder=new TextDecoder();
    function command(tag,id,value=0) {
        const b=new DataView(new ArrayBuffer(12));
        b.setUint32(0,tag); b.setUint32(4,id); b.setUint32(8,value);
        return b.buffer;
    }
    function deliver(link,data) {
        if (!link || link.dc.readyState!=='open' || link.dc.bufferedAmount>65536) return false;
        try { link.dc.send(data); return true; } catch { return false; }
    }
    function discard(link) {
        if (!link || slots[link.index]!==link) return;
        slots[link.index]=null;
        link.pc.ontrack=link.pc.onconnectionstatechange=null;
        link.dc.onopen=link.dc.onclose=link.dc.onbufferedamountlow=link.dc.onmessage=null;
        link.dc.close();
        link.pc.close();
    }
    function releaseTrial() {
        if (!trial) return;
        clearTimeout(trial.timer);
        trial.preview?.remove();
        trial=null;
    }
    function unblock(drop) {
        const block=barrier;
        barrier=null;
        if (!block) return;
        clearTimeout(block.timer);
        if (drop || !current() || closed) return;
        if (block.overflow || performance.now()-block.start>450) { hooks.release(); return; }
        for (const data of block.queue) if (current()) send(data);
    }
    function hold(data) {
        if (!barrier || session.closing) return false;
        if (barrier.queue.length<96) barrier.queue.push(data);
        else barrier.overflow=true;
        return true;
    }
    function warm(link,id,rescue) {
        if (link===owner || !owner || !link.video || trial || barrier || !hooks.canSwap(rescue)) {
            deliver(owner,command(0x4c555831,id)); // LUX1
            return;
        }
        const abort=()=>{
            if (trial?.id!==id || barrier) return;
            deliver(owner,command(0x4c555831,id));
            releaseTrial();
        };
        const t=trial={link,id,timer:setTimeout(abort,2200)};
        t.preview=prepare(link.video,()=>{
            if (!current() || trial!==t || barrier) return;
            if (!hooks.canSwap(rescue)) { abort();return; }
            flush();
            // Insert the transfer barrier *after* every previous user input
            // on the reliable, ordered channel. Queue a short handover only.
            if (!deliver(owner,command(0x4c555231,id))) { abort();return; } // LUR1
            clearTimeout(t.timer);
            barrier={start:performance.now(),queue:[],timer:setTimeout(()=>{
                if (current() && barrier) lost();
            },3000)};
        },abort);
    }
    function activate(link,seq,flags) {
        if (!current() || seq<=generation || ![0,1,3].includes(flags&255)) return;
        generation=seq;
        clearTimeout(failureTimer);
        const previous=owner;
        const forced=!!(flags&256);
        const preview=!forced && barrier && trial?.link===link ? trial.preview : null;
        if (preview) trial.preview=null;
        releaseTrial();
        owner=link;
        session.pc=link.pc;
        session.dc=link.dc;
        session.route=flags&255;
        present(link,preview,!!previous,forced);
        if (!current()) return;
        unblock(forced);
        if (previous && forced) discard(previous);
        ready();
    }
    function attach(pc,dc,index) {
        const link=slots[index]={pc,dc,index};
        dc.binaryType='arraybuffer';
        dc.bufferedAmountLowThreshold=128;
        dc.onbufferedamountlow=()=>{if (owner===link) flush();};
        pc.ontrack=e=>{
            if (!current() || slots[index]!==link) return;
            link[e.track.kind]=e;
            // Some engines deliver ontrack after the channel opens.
            if (link===owner) hooks.track(link,e);
            const r=e.receiver;
            try {if ('playoutDelayHint' in r) r.playoutDelayHint=0;} catch {}
            try {if ('jitterBufferTarget' in r) r.jitterBufferTarget=0;} catch {}
        };
        const failed=()=>{
            if (!current() || owner!==link || closed) return;
            // Let a live, authenticated fallback take ownership first.
            clearTimeout(failureTimer);
            failureTimer=setTimeout(()=>{if (current() && owner===link) lost();},4000);
        };
        pc.onconnectionstatechange=()=>{
            if (pc.connectionState==='failed' || pc.connectionState==='closed') failed();
            if (owner===link && pc.connectionState==='connected') clearTimeout(failureTimer);
        };
        dc.onopen=()=>{if (link===owner) ready();};
        dc.onclose=failed;
        dc.onmessage=e=>{
            if (closed || !current() || slots[index]!==link || !(e.data instanceof ArrayBuffer)) return;
            const d=new DataView(e.data);
            if (d.byteLength>=12 && d.getUint16(0)===0x4c55) {
                const type=d.getUint32(0), id=d.getUint32(4), value=d.getUint32(8);
                if (type===0x4c555331) { // LUS1
                    if (owner===link) answerPart(id,value,e.data);
                    return;
                }
                if (d.byteLength!==12 || !id) return;
                switch (type) {
                case 0x4c554531: // LUE1
                    if (owner===link) d.setUint32(8,hooks.frames());
                    deliver(link,e.data);
                    break;
                case 0x4c554831: // LUH1
                    if (owner===link && value===hooks.frames()) hooks.stalled();
                    break;
                case 0x4c554931: // LUI1
                    if (owner===link && [1,3].includes(value)) session.route=value;
                    break;
                case 0x4c554131: activate(link,id,value);break; // LUA1
                case 0x4c555731: warm(link,id,value===1);break; // LUW1
                case 0x4c555831: // LUX1
                    if (owner===link && trial?.id===id) {releaseTrial();unblock(false);}
                    break;
                case 0x4c555131: // LUQ1
                    if (owner===link && value===1-index) renew(id,value);
                    break;
                case 0x4c554e31: // LUN1
                    if (owner===link && request?.id===id) forget();
                    break;
                }
                return;
            }
            if (d.byteLength===8 && d.getUint32(0)===0x4c445431) {
                if (dc.bufferedAmount<1024) deliver(link,e.data);
                return;
            }
            if (link===owner) message(e);
        };
        return link;
    }
    function create(index) {
        // The server can only enable/disable the fixed address discovery
        // service. Never accept an arbitrary ICE server from a web response.
        const iceServers=index===1 && allowMapping ? [{urls:'stun:stun.cloudflare.com:3478'}] : [];
        const pc=new RTCPeerConnection({iceServers,bundlePolicy:'max-bundle'});
        try {
            pc.addTransceiver('video',{direction:'recvonly'});
            if (withAudio) pc.addTransceiver('audio',{direction:'recvonly'});
            return attach(pc,pc.createDataChannel('input',{ordered:true}),index);
        } catch (e) {pc.close();throw e;}
    }
    async function offer(link) {
        const pc=link.pc;
        await pc.setLocalDescription(await pc.createOffer());
        if (link.index===1 && pc.iceGatheringState!=='complete') {
            await new Promise(resolve=>{
                const done=()=>{
                    clearTimeout(timer);
                    pc.removeEventListener('icecandidate',candidate);
                    session.abort.signal.removeEventListener('abort',done);
                    resolve();
                };
                // The first mapped endpoint may be IPv6, or the slower
                // interface. Retain other candidates until the bounded
                // gathering window ends. The host filters each candidate.
                const candidate=e=>{if (!e.candidate) done();};
                const timer=setTimeout(done,allowMapping ? 650 : 150);
                pc.addEventListener('icecandidate',candidate);
                session.abort.signal.addEventListener('abort',done,{once:true});
            });
        }
        const sdp=pc.localDescription.sdp;
        if (!current() || slots[link.index]!==link || sdp.length>maximum || /[^\x00-\x7f]/.test(sdp))
            throw Error('WebRTC offer unavailable');
        return sdp;
    }
    function forget() {
        if (!request) return;
        clearTimeout(request.timer);
        if (request.link!==owner) discard(request.link);
        request=null;
    }
    async function renew(id,index) {
        if (closed || !current() || request || barrier || trial || !owner || owner.index===index) return;
        discard(slots[index]);
        const setup=request={id,offset:0,timer:setTimeout(forget,7800)};
        try {
            const link=setup.link=create(index);
            const bytes=encoder.encode(await offer(link));
            if (request!==setup || closed || !current()) return;
            for (let i=0;i<bytes.length;i+=fragment) {
                const part=bytes.subarray(i,i+fragment);
                const packet=new Uint8Array(12+part.length);
                packet.set(new Uint8Array(command(0x4c554f31,id,(i<<16)|bytes.length)));
                packet.set(part,12);
                if (!deliver(owner,packet.buffer)) throw Error('Control queue full');
            }
        } catch {
            if (request===setup) {deliver(owner,command(0x4c554e31,id));forget();}
        }
    }
    function answerPart(id,value,packet) {
        const n=request;
        if (!n || n.id!==id || !n.link) return;
        const start=value>>>16, size=value&65535;
        if (size>maximum || start!==n.offset || start>=size || (n.bytes && n.bytes.length!==size) ||
            packet.byteLength!==12+Math.min(fragment,size-start)) return;
        n.bytes??=new Uint8Array(size);
        n.bytes.set(new Uint8Array(packet,12),start);
        n.offset+=packet.byteLength-12;
        if (n.offset===size) {
            request=null;
            clearTimeout(n.timer);
            n.link.pc.setRemoteDescription({type:'answer',sdp:decoder.decode(n.bytes)})
                .catch(()=>discard(n.link));
        }
    }
    const {ontrack,onconnectionstatechange}=session.pc;
    const {onopen,onmessage,onclose,onbufferedamountlow}=session.dc;
    const base=attach(session.pc,session.dc,0);
    return {
        hold, blocked:()=>!!barrier,
        presented() { deliver(owner,command(0x4c555631,generation)); }, // LUV1
        async initial() {
            let link, timer;
            try {
                link=create(1);
                const bound=new Promise((_,reject)=>{timer=setTimeout(()=>reject(Error('ICE timeout')),1700);});
                return await Promise.race([offer(link),bound]);
            } catch { discard(link);return null; }
            finally {clearTimeout(timer);}
        },
        async answer(data) {
            const extra=slots[1];
            // A page can outlive a host upgrade or rollback. Legacy hosts
            // start media immediately and never send an ownership message.
            if (data.paths!==true) {
                discard(extra);
                Object.assign(base.pc,{ontrack,onconnectionstatechange});
                Object.assign(base.dc,{onopen,onmessage,onclose,onbufferedamountlow});
                session.routes=null;
                await base.pc.setRemoteDescription({type:'answer',sdp:data.sdp});
                return;
            }
            const baseReady=base.pc.setRemoteDescription({type:'answer',sdp:data.sdp});
            if (!extra || !data.direct) {discard(extra);await baseReady;return;}
            const directReady=extra.pc.setRemoteDescription({type:'answer',sdp:data.direct});
            const [a,b]=await Promise.allSettled([baseReady,directReady]);
            if (a.status==='rejected') discard(base);
            if (b.status==='rejected') discard(extra);
            if (a.status==='rejected' && b.status==='rejected') throw a.reason;
        },
        close() {
            closed=true;
            clearTimeout(failureTimer);
            releaseTrial();unblock(true);forget();
            for (const link of slots) if (link && link.dc!==session.dc) discard(link);
        }
    };
}
