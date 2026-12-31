'use strict';

// One raw LZ4 block, bounded by the negotiated desktop dimensions. Expand it
// off the page thread so a full-resolution still cannot block pointer events.
function decodeBlock(input,length) {
    if (!Number.isSafeInteger(length) || length<=0 || length>3840*2160*4 || input.length>4194304)
        return null;
    const out = new Uint8ClampedArray(length);
    let ip=0, op=0;
    const readLength = initial => {
        let n=initial;
        if (n===15) {
            let byte;
            do {
                if (ip>=input.length) return -1;
                byte=input[ip++];
                n+=byte;
            } while (byte===255);
        }
        return n;
    };
    while (ip<input.length) {
        const token=input[ip++];
        const count=readLength(token>>4);
        if (count<0 || ip+count>input.length || op+count>length) return null;
        out.set(input.subarray(ip,ip+count),op);
        ip+=count;
        op+=count;
        if (ip===input.length) return op===length ? out : null;
        if (ip+2>input.length) return null;
        const distance=input[ip++] | (input[ip++]<<8);
        if (!distance || distance>op) return null;
        const match=readLength(token&15);
        if (match<0 || op+match+4>length) return null;
        // Matches may overlap their own source (constant areas of a UI).
        for (let end=op+match+4;op<end;++op) out[op]=out[op-distance];
    }
    return null;
}
self.onmessage = ({data}) => {
    const {packed,w,h,stamp}=data;
    const pixels=decodeBlock(packed,w*h*4);
    if (!pixels) { self.postMessage({stamp}); return; }
    for (let i=0;i<pixels.length;i+=4) {
        const b=pixels[i];
        pixels[i]=pixels[i+2];
        pixels[i+2]=b;
        pixels[i+3]=255;
    }
    self.postMessage({pixels,w,h,stamp},[pixels.buffer]);
};
