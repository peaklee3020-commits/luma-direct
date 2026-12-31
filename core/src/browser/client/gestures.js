'use strict';

// Pointer events arrive one contact at a time. A pair is classified from
// both trajectories before it can zoom OR scroll. A remaining finger can
// never turn the tail of a two-finger gesture into a click.
function makeGestures({canControl, moving, press, tap, wheel, anchor, zoom, pan, occupied}) {
    const contacts = new Map();
    const tapDelay = 245, holdDelay = 345, slop = 5;
    let single, pair, pending, timer, frame, multi = false;
    const distance = (a,b) => Math.hypot(a.x-b.x,a.y-b.y);
    const coords = e => ({x:e.clientX,y:e.clientY});
    function cancelTap() {
        if (pending) clearTimeout(pending.timer);
        pending = null;
    }
    function stopPair() {
        if (frame) cancelAnimationFrame(frame);
        frame = pair = null;
    }
    function stopSingle() {
        clearTimeout(timer);
        const held = single?.held;
        single = null;
        if (held) press(held,false);
    }
    function reset() {
        contacts.clear();
        multi = false;
        cancelTap();
        stopPair();
        stopSingle();
    }
    function measure() {
        const [a,b] = contacts.values();
        return {a,b,x:(a.x+b.x)/2,y:(a.y+b.y)/2,span:Math.max(1,distance(a,b))};
    }
    function updatePair(final = false) {
        frame = null;
        if (!pair || contacts.size!==2) return;
        const p = measure(), {start,prev} = pair;
        if (!pair.kind) {
            const da = distance(p.a,start.a), db = distance(p.b,start.b);
            // Chrome and Safari can deliver the second pointermove a frame
            // later. Allow a stationary finger to anchor a real pinch too.
            if (Math.max(da,db)<slop) return;
            pair.since ??= performance.now();
            if (!final && Math.min(da,db)<2 && performance.now()-pair.since<45) {
                frame = requestAnimationFrame(()=>updatePair());
                return;
            }
            const change = Math.abs(p.span-start.span), shift = distance(p,start);
            const dot = (p.a.x-start.a.x)*(p.b.x-start.b.x)+(p.a.y-start.a.y)*(p.b.y-start.b.y);
            const parallel = Math.min(da,db)>1 && dot>da*db*.55;
            if (parallel && shift>=slop) {
                pair.kind = 'scroll';
            } else if (!parallel && change>=Math.max(6,start.span*.035) && change>shift*.80) {
                pair.kind = 'zoom';
            } else if (shift>9 && Math.min(da,db)>2 && change<shift*.6) {
                pair.kind = 'scroll';
            } else return;
        }
        const current = pair;
        current.prev = p;
        if (current.kind==='zoom') {
            zoom(current.anchor,p.span/start.span);
        } else if (canControl()) {
            wheel(prev.x-p.x,p.y-prev.y);
        } else {
            pan(p.x-prev.x,p.y-prev.y);
        }
    }
    function down(e) {
        const p = coords(e);
        if (contacts.has(e.pointerId)) return;
        contacts.set(e.pointerId,p);
        if (contacts.size>1 || multi) {
            multi = true;
            cancelTap();
            stopSingle();
            stopPair();
            if (contacts.size===2) {
                const start = measure();
                pair = {start,prev:start,anchor:anchor(start)};
            }
            return;
        }
        const second = pending && performance.now()-pending.at<=tapDelay && distance(p,pending.p)<=36;
        // Two distant taps are independent. No mouse event is emitted when
        // the second contact arrives while the first is still down.
        const separate = pending && !second;
        cancelTap();
        if (separate && canControl()) tap(1);
        const current = single = {start:p,button:second?2:1,slide:false,held:0,
                                  quiet:occupied() || !canControl()};
        if (!current.quiet) timer=setTimeout(()=>{
            if (single!==current || current.slide || !canControl() || occupied()) return;
            current.held = current.button;
            press(current.button,true);
        },holdDelay);
    }
    function move(e) {
        let old = contacts.get(e.pointerId);
        if (!old) return;
        const p = coords(e);
        contacts.set(e.pointerId,p);
        if (multi) {
            if (pair && !frame) frame=requestAnimationFrame(()=>updatePair());
            return;
        }
        if (!single) return;
        if (!single.slide) {
            if (distance(p,single.start)<slop) return;
            old = single.start;
            single.slide = true;
            clearTimeout(timer);
        }
        const dx = p.x-old.x, dy = p.y-old.y;
        if (dx || dy) (canControl() ? moving : pan)(dx,dy);
    }
    function up(e) {
        if (!contacts.has(e.pointerId)) return;
        if (multi) {
            // Flush queued motion using the last two known positions. A
            // pointerup can report synthetic coordinates on some devices.
            if (frame) {
                cancelAnimationFrame(frame);
                updatePair(true);
            }
            stopPair();
            contacts.delete(e.pointerId);
            if (!contacts.size) multi=false;
            return;
        }
        if (single && distance(coords(e),contacts.get(e.pointerId))>0) move(e);
        contacts.delete(e.pointerId);
        const action = single;
        stopSingle();
        if (!action || action.held || action.slide || action.quiet || !canControl() || occupied()) return;
        if (action.button===2) {
            tap(2);
        } else {
            const wait = pending = {p:action.start,at:performance.now()};
            wait.timer=setTimeout(()=>{
                if (pending!==wait) return;
                pending=null;
                if (canControl() && !contacts.size && !occupied()) tap(1);
            },tapDelay);
        }
    }
    // A mouse button may be held with one finger while another finger
    // moves the pointer on the picture. That movement must not add a tap.
    function external() {
        cancelTap();
        if (single) {
            single.quiet = true;
            clearTimeout(timer);
        }
    }
    return {down,move,up,reset,external,has:id=>contacts.has(id)};
}
