// Compare the unscaled decoded surface and the exact desktop update. The
// sources are in-memory CoreText or a generated Windows color chart.
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

export async function checkDetail(js,until,snapshot) {
    const observed=await js(`(()=>{
        const layer=document.querySelector('#detailFrame');
        window.detailLog={frames:0,bytes:0,first:null,last:null};
        testDC.addEventListener('message',e=>{
            if(e.data.byteLength<=16)return;
            const d=new DataView(e.data);
            if(!detailLog.first)detailLog.first=performance.now();
            detailLog.bytes+=e.data.byteLength;
            detailLog.last=d.getUint32(4);
        });
        function watch(t,m){
            ++detailLog.frames;
            detailLog.rtp=m.rtpTimestamp;
            document.querySelector('video').requestVideoFrameCallback(watch);
        }
        document.querySelector('video').requestVideoFrameCallback(watch);
        return !!layer;
    })()`);
    assert(observed,'Missing color correction canvas');
    try {
        await until(()=>js('!document.querySelector("#detailFrame").hidden'),4300,'No stationary color correction');
    } catch(e) {
        console.error('Detail state',await js('JSON.stringify(detailLog)'));
        throw e;
    }
    const quality=await js(`(()=>{
        const v=document.querySelector('#picture'), d=document.querySelector('#detailFrame');
        const canvas=document.createElement('canvas');
        canvas.width=760;
        canvas.height=230;
        const ctx=canvas.getContext('2d',{willReadFrequently:true});
        function crop(source){
            ctx.drawImage(source,230,25,760,230,0,0,760,230);
            const data=ctx.getImageData(0,0,760,230).data;
            let s='';
            for(let i=0;i<data.length;i+=16384) s+=String.fromCharCode(...data.subarray(i,i+16384));
            return btoa(s);
        }
        const vbox=v.getBoundingClientRect(),dbox=d.getBoundingClientRect();
        return {age:Math.round(performance.now()-detailLog.first),bytes:detailLog.bytes,rtp:detailLog.rtp,
            packet:detailLog.last,aligned:['x','y','width','height'].every(k=>vbox[k]===dbox[k]),
            original:crop(v),detail:crop(d)};
    })()`);
    assert.equal(quality.rtp,quality.packet);
    assert(quality.aligned);
    const src=readFileSync('target/browser-reference.bgra');
    const error=part=>{
        const pixels=Buffer.from(part,'base64');
        let total=0,n=0,max=0;
        for(let y=0;y<230;++y)for(let x=0;x<760;++x){
            const j=((y+25)*1920+x+230)*4;
            if(Math.max(src[j],src[j+1],src[j+2])<30)continue;
            for(let c=0;c<3;++c){
                const diff=Math.abs(src[j+2-c]-pixels[(y*760+x)*4+c]);
                total+=diff;
                max=Math.max(max,diff);
                ++n;
            }
        }
        assert(n>1000);
        return [Number((total/n).toFixed(4)),max,n];
    };
    const encoded=error(quality.original), exact=error(quality.detail);
    assert(encoded[0]>0 && exact[1]===0,'Incorrect retained desktop pixels');
    console.log('PASS stationary detail MAE/max/channels',encoded,'to',exact,'payload',quality.bytes,
        'ms from first data',quality.age);
    await snapshot('browser-detail');
    await until(()=>js('document.querySelector("#detailFrame").hidden && detailLog.rtp!==detailLog.last'),
        5500,'An exact frame obscured resumed motion');
    console.log('PASS subsequent moving frames clear the stationary image');
}
