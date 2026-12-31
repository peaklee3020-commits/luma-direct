'use strict';

// Accept a lossless still only for the *currently presented* WebRTC picture.
// An old decode, a new frame, a reconnect, or a hidden page invalidates it.
function makeDetail(video,canvas,viewer) {
    let worker=null, current, chunk, inflight=false;
    const clear = ()=>{
        current=chunk=undefined;
        if (!canvas.hidden) {
            canvas.hidden=true;
            viewer.classList.remove('exact');
        }
    };
    function frame(stamp) {
        if (current===stamp) return;
        clear();
        current=stamp;
    }
    function close() {
        clear();
        worker?.terminate();
        worker=null;
        inflight=false;
        canvas.width=canvas.height=0;
    }
    function packet(buffer) {
        if (document.hidden || inflight || buffer.byteLength<=20 || buffer.byteLength>12288) return;
        const header=new DataView(buffer);
        const stamp=header.getUint32(4);
        if (header.getUint32(0)!==0x4c445231 || stamp!==current) return;
        const w=header.getUint16(8), h=header.getUint16(10);
        const total=header.getUint32(12), offset=header.getUint32(16);
        if (w!==video.videoWidth || h!==video.videoHeight || w*h>3840*2160 ||
            w<16 || h<16 || total>4194304 || offset+buffer.byteLength-20>total) return;
        if (!offset) chunk={packed:new Uint8Array(total),next:0};
        if (!chunk || chunk.next!==offset || chunk.packed.length!==total) return;
        chunk.packed.set(new Uint8Array(buffer,20),offset);
        chunk.next+=buffer.byteLength-20;
        if (chunk.next!==total) return;
        const {packed}=chunk;
        chunk=undefined;
        try {
            if (!worker) {
                const job=worker=new Worker('/pixels.js');
                job.onerror=()=>{if(worker===job) close();};
                job.onmessage=({data})=>{
                    if (worker!==job) return;
                    inflight=false;
                    if (!data.pixels || data.stamp!==current || document.hidden ||
                        data.w!==video.videoWidth || data.h!==video.videoHeight) return;
                    canvas.width=data.w;
                    canvas.height=data.h;
                    const ctx=canvas.getContext('2d',{alpha:false});
                    if (!ctx) return;
                    ctx.putImageData(new ImageData(data.pixels,data.w,data.h),0,0);
                    canvas.hidden=false;
                    viewer.classList.add('exact');
                };
            }
            inflight=true;
            worker.postMessage({packed,w,h,stamp},[packed.buffer]);
        } catch {close();}
    }
    return {packet,frame,clear,close};
}
