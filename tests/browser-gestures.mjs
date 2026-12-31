// Deterministic multi-touch tests. Browsers may split one physical sample
// between two animation frames; exercise the timing without an OS device.
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {runInNewContext} from 'node:vm';

const source=readFileSync(new URL('../core/src/browser/client/gestures.js',import.meta.url),'utf8');
function setup() {
    const tasks=new Map(), actions=[];
    let clock=0, seq=0, allowed=true, busy=false;
    const cancel=i=>tasks.delete(i);
    const start=(fn,ms)=>{tasks.set(++seq,{fn,at:clock+ms});return seq;};
    const create=runInNewContext(source+'\nmakeGestures',{
        performance:{now:()=>clock}, setTimeout:start, clearTimeout:cancel,
        requestAnimationFrame:fn=>start(fn,16), cancelAnimationFrame:cancel
    });
    const log=label=>(...args)=>actions.push([label,...args]);
    const g=create({
        canControl:()=>allowed,occupied:()=>busy,moving:log('move'),press:log('button'),tap:log('tap'),
        wheel:log('scroll'),anchor:p=>p.span,zoom:log('zoom'),pan:log('pan')
    });
    function advance(ms) {
        const end=clock+ms;
        for (;;) {
            const [next]=Array.from(tasks).sort((a,b)=>a[1].at-b[1].at);
            if (!next || next[1].at>end) break;
            tasks.delete(next[0]);
            clock=next[1].at;
            next[1].fn();
        }
        clock=end;
    }
    const event=type=>(pointerId,clientX=50,clientY=50)=>g[type]({pointerId,clientX,clientY});
    return {g,advance,down:event('down'),up:event('up'),move:event('move'),actions,
        block:()=>{allowed=false;},hold:()=>{busy=true;g.external();},read:()=>actions.splice(0)};
}
{
    const {g,advance,down,up,move,read}=setup();
    down(1);up(1);advance(125);
    assert.deepEqual(read(),[]);
    down(2);up(2);advance(500);
    assert.deepEqual(read(),[['tap',2]]);
    down(1);up(1);advance(350);
    assert.deepEqual(read(),[['tap',1]]);
    down(1);up(1);advance(100);down(2);
    advance(400);move(2,80);up(2,80);advance(350);
    assert.deepEqual(read(),[['button',2,true],['move',30,0],['button',2,false]]);
    down(1);advance(400);down(2,120);
    up(2,120);move(1,200);up(1,200);advance(500);
    assert.deepEqual(read(),[['button',1,true],['button',1,false]]);
    down(1);up(1);g.reset();advance(500);
    down(1);g.reset();advance(500);
    assert.deepEqual(read(),[]);
}
for (const lift of [1,2]) {
    const {advance,down,up,move,read}=setup();
    down(1,50);down(2,150);advance(600);
    // First movement arrives well after the fingers land. Waiting starts
    // with the first displacement, not the original pointerdown.
    move(1,78);advance(17);
    move(2,178);advance(35);
    up(lift);advance(500);move(3-lift,30);up(3-lift);advance(350);
    assert.deepEqual(read(),[['scroll',-28,0]],'split-frame scroll turned into pinch or click');
}
{
    const {advance,down,up,move,read}=setup();
    down(1,50);down(2,150);
    move(1,30);move(2,170);advance(17);
    move(1,33,100);move(2,173,100);advance(17);
    up(1);up(2);advance(500);
    assert(read().every(([k])=>k==='zoom'));
    down(1,50);down(2,150);
    move(2,210);advance(90);up(2);up(1);
    assert.deepEqual(read(),[['zoom',100,1.6]],'fixed anchor pinch');
    down(1);down(2,150);down(3,240);advance(600);up(1);up(2);up(3);advance(500);
    assert.deepEqual(read(),[]);
}
{
    const {advance,g,hold,block,down,up,move,read}=setup();
    down(1);advance(60);hold();advance(500);move(1,60);up(1,60);advance(300);
    assert.deepEqual(read(),[['move',10,0]]);
    g.reset();block();down(1);up(1);advance(500);
    assert.deepEqual(read(),[]);
}
console.log('PASS deterministic single, double, both holds, split-frame scroll, staggered lifts, pinch, cancel and read-only');
