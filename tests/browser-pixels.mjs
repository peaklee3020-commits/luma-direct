// Run the actual worker without a window, a display, or an active connection.
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {runInNewContext} from 'node:vm';

let message;
const scope={self:{postMessage(value){message=value;}}};
runInNewContext(readFileSync(new URL('../core/src/browser/client/pixels.js',import.meta.url),'utf8'),scope);
const decode=(values,size)=>scope.decodeBlock(Uint8Array.from(values),size);

// Repeated pattern whose expansion catches up to its original input.
assert.deepEqual([...decode([0x24,1,2,2,0,0x50,3,4,5,6,7],15)],
    [1,2,1,2,1,2,1,2,1,2,3,4,5,6,7]);
const literal = Array.from({length:300},(_,i)=>i&255);
assert.deepEqual([...decode([0xf0,255,30,...literal],300)],literal);
assert.deepEqual([...decode([0x1f,7,1,0,255,1,0x50,1,2,3,4,5],281)],
    [...Array(276).fill(7),1,2,3,4,5]);
for (const [bytes,size] of [
    [[],1], [[0xf0,255],270], [[0x30,1,2],3], [[0x20,1,2],1], [[0x10,1],2],
    [[0x10,1,1],5], [[0x10,1,0,0,0],5], [[0x10,1,2,0,0],5], [[0x1f,1,1,0],20],
    [[0x10,1,1,0,0],4], [[0x10,1,1,0],5], [[0],0], [[0],1.2], [[0],3840*2160*4+1]
]) assert.equal(decode(bytes,size),null);
assert.equal(scope.decodeBlock(new Uint8Array(4194305),8),null);
scope.self.onmessage({data:{packed:Uint8Array.from([0x40,77,88,99,12]),w:1,h:1,stamp:123}});
assert.deepEqual([...message.pixels],[99,88,77,255]);
assert.equal(message.stamp,123);
scope.self.onmessage({data:{packed:Uint8Array.from([0]),w:1,h:1,stamp:124}});
assert.equal(message.pixels,undefined);
assert.equal(message.stamp,124);
console.log('PASS WebRTC desktop worker, overlapping copies, lengths, offsets, BGRA and damaged data');
