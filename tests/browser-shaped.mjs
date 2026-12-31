// An isolated 127.0.0.1 test queue. Never reads or modifies the datagrams.
// Represents a constrained uplink, a bounded queue and the return delay.
import assert from 'node:assert/strict';
import {createSocket} from 'node:dgram';
const localhost='127.0.0.1';
export async function shapeMedia(blackout=false) {
    const budget=Number(process.env.LUMA_WEB_QUEUE_KIB||96)*1024;
    const rate=Number(process.env.LUMA_WEB_UPLINK_MBPS||72)*125;
    const base=Number(process.env.LUMA_WEB_ONE_WAY_MS||5);
    assert(budget>=8192 && budget<=2048*1024 && rate>=500 && rate<=125000 && base>=0 && base<=200);
    const link=createSocket('udp4');
    await new Promise((resolve,reject)=>{link.once('error',reject);link.bind(0,localhost,resolve);});
    const local=link.address().port;
    const direction=[[],[]];
    let client=0,ready=0,clock;
    let startLoss=false,largeLost=0;
    let total=0,lost=0,peak=0,bytes=0;
    function drain() {
        clock=undefined;
        const now=performance.now();
        let next=Infinity;
        for(const q of direction) {
            while(q.length && q[0].t<=now) {
                const {data,port}=q.shift();
                link.send(data,port,localhost);
            }
            if(q.length) next=Math.min(next,q[0].t);
        }
        if(Number.isFinite(next))clock=setTimeout(drain,1);
    }
    link.on('message',(data,peer)=>{
        if (peer.address!==localhost) return;
        if (!client&&peer.port!==49330) client=peer.port;
        if (!client || (peer.port!==49330&&peer.port!==client)) return;
        const now=performance.now(), media=peer.port===49330;
        let t=now+base;
        if(media) {
            const n=data.length+28;
            total++;
            bytes+=n;
            if (startLoss && data.length>1000) {++largeLost;return;}
            const used=Math.max(0,ready-now)*rate;
            if(used+n>budget) { ++lost;return; }
            peak=Math.max(used+n,peak);
            ready=Math.max(ready,now)+n/rate;
            t=ready+base;
        }
        const q=direction[+media];
        if(q.length>=2048) { if(media) ++lost; return; }
        q.push({data,t,port:media?client:49330});
        if(clock===undefined)clock=setTimeout(drain,1);
    });
    return {
        loseVideo(){startLoss=true;},
        script:'const originalAnswer=RTCPeerConnection.prototype.setRemoteDescription;'+
            'RTCPeerConnection.prototype.setRemoteDescription=function(d){'+
            (blackout ? 'if(this.which!==0)return originalAnswer.call(this,d);':'')+
            'const sdp=d.sdp.replaceAll("127.0.0.1 49330 typ host","127.0.0.1 '+local+' typ host");'+
            'if(sdp===d.sdp) throw Error("Missing loopback ICE candidate"); return originalAnswer.call(this,{type:d.type,sdp});};',
        verify(){
            assert(total>100 && bytes>65536, 'No WebRTC media crossed the simulated uplink');
            if (blackout) assert(largeLost>10,'No media loss was exercised');
            assert(lost / total < 0.20, 'More than 20% of media exceeded the queue budget');
        },
        close(){
            clearTimeout(clock);
            link.close();
            console.log('QUEUE',JSON.stringify({rate:rate/125,base,limitKiB:budget/1024,peakKiB:Math.round(peak/1024),total,bytes,lost,largeLost}));
        }
    };
}
