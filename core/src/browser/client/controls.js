'use strict';

// Only the physical keyboard identifies as the browser's platform. An on-screen
// chord already names the target's keys and travels together in one message.
function makeControls({$, codes, held, surface, capture, layout, input, release, flag, allowed}) {
    const deck=$('deck'), rows=$('keyRows'), tools=$('secondary'), more=$('more');
    const fullKeys=matchMedia('(min-width: 760px)');
    const mods=new Set();
    let mac=false, layer='abc', hold, repeat, pressing=null;
    const modifier={ControlLeft:1,ShiftLeft:2,AltLeft:4,MetaLeft:8};
    const common={
        Space:'空格', Escape:'Esc', Delete:'Del', ArrowLeft:'←',ArrowRight:'→',ArrowUp:'↑',ArrowDown:'↓',
        Home:'Home',End:'End',PageUp:'PgUp',PageDown:'PgDn',Insert:'Ins',PrintScreen:'PrtSc',
        ScrollLock:'ScrLk',Pause:'Pause',ContextMenu:'菜单',Tab:'Tab',CapsLock:'Caps',ShiftLeft:'Shift'
    };
    const names={Backspace:'退格',ArrowLeft:'向左',ArrowRight:'向右',ArrowUp:'向上',ArrowDown:'向下',
        PageUp:'向上翻页',PageDown:'向下翻页',CapsLock:'大写锁定',ShiftLeft:'Shift',ControlLeft:'Control',
        Delete:'向前删除',PrintScreen:'Print Screen',ScrollLock:'Scroll Lock',Insert:'Insert',Tab:'Tab'};
    const special={
        mac:{ControlLeft:'⌃',AltLeft:'⌥',MetaLeft:'⌘',ShiftLeft:'⇧',Tab:'⇥',CapsLock:'⇪',
             Backspace:'⌫',Enter:'↩',Delete:'⌦'},
        win:{ControlLeft:'Ctrl',AltLeft:'Alt',MetaLeft:'Win',Backspace:'退格',Enter:'Enter'}
    };
    const symbols={Minus:'-_',Equal:'=+',BracketLeft:'[{',BracketRight:']}',Backslash:'\\|',
        Semicolon:';:',Quote:"'\"",Backquote:'\x60~',Comma:',<',Period:'.>',Slash:'/?'};
    const digits=Array.from('1234567890',d=>'Digit'+d);
    for (const [i,d] of digits.entries()) symbols[d]=d.slice(-1)+'!@#$%^&*()'[i];
    const letters=word=>Array.from(word,c=>'Key'+c);
    const arrows=['ArrowLeft','ArrowUp','ArrowDown','ArrowRight'];
    const repeatable=new Set(['Backspace','Delete',...arrows]);
    const functions=Array.from({length:12},(_,i)=>'F'+(i+1));
    function pages() {
        const bottom=mac ? ['ControlLeft','AltLeft','MetaLeft','Space'] :
                           ['ControlLeft','MetaLeft','AltLeft','Space'];
        const navigation=[...bottom,...arrows];
        const compact=[digits, letters('QWERTYUIOP'), ['Tab',...letters('ASDFGHJKL')],
            ['ShiftLeft',...letters('ZXCVBNM'),'Backspace'], [...bottom,'Comma','Period','Enter']];
        const wide=[['Backquote',...digits,'Minus','Equal','Backspace'],
            ['Tab',...letters('QWERTYUIOP'),'BracketLeft','BracketRight','Backslash'],
            ['CapsLock',...letters('ASDFGHJKL'),'Semicolon','Quote','Enter'],
            ['ShiftLeft',...letters('ZXCVBNM'),'Comma','Period','Slash','ShiftLeft'],
            [...bottom,...(mac ? ['MetaLeft','AltLeft'] : ['AltLeft','ContextMenu','ControlLeft']),...arrows]];
        const fn=fullKeys.matches ? [['Escape',...functions]] :
            [['Escape',...functions.slice(0,6)],['Tab',...functions.slice(6)]];
        const commandRows=mac ?
            [['CapsLock','Tab','Home','PageUp','PageDown','End','Delete'],
             ['ShiftLeft','KeyZ','KeyX','KeyC','KeyV','Backspace','Enter']] :
            [['Insert','Delete','Home','End','PageUp','PageDown','ContextMenu'],
             ['ShiftLeft','CapsLock','PrintScreen','ScrollLock','Pause','Backspace','Enter']];
        return {
            abc:fullKeys.matches ? wide : compact,
            symbol:[digits,['Backquote','Minus','Equal','BracketLeft','BracketRight','Backslash','Semicolon','Quote','Slash'],
                ['ShiftLeft','Comma','Period','Space','Backspace','Enter'],navigation],
            fn:[...fn,...commandRows,navigation]
        };
    }
    function textFor(key) {
        const shifted=mods.has('ShiftLeft');
        if (symbols[key]) return symbols[key][Number(shifted)];
        if (key.startsWith('Key')) return shifted?key[3]:key[3].toLowerCase();
        if (fullKeys.matches && mac) {
            const labels={ControlLeft:'⌃ control',AltLeft:'⌥ option',MetaLeft:'⌘ command',
                ShiftLeft:'⇧ shift',Enter:'return ↩',Backspace:'delete ⌫',CapsLock:'caps lock',Tab:'tab ⇥'};
            if (labels[key]) return labels[key];
        }
        if (fullKeys.matches && !mac && key==='Backspace') return 'Backspace';
        return special[mac?'mac':'win'][key] || common[key] || key;
    }
    function labelsChanged() {
        for (const b of rows.querySelectorAll('button')) {
            const key=b.dataset.key;
            if (modifier[key]) flag(b,mods.has(key));
            const caption=textFor(key);
            if (b.textContent!==caption) b.textContent=caption;
        }
    }
    function type(key) {
        if (!allowed() || !codes.has(key)) return;
        if (modifier[key]) {
            if (mods.has(key)) mods.delete(key);
            else mods.add(key);
        } else {
            const code=codes.get(key);
            if (held.has(code)) return;
            const mask=[...mods].reduce((m,k)=>m|modifier[k],0);
            if (key==='F7' && !mask && ![...held].some(c=>c>=224 && c<=231)) input(7);
            else input(0x4c444b31,code,mask); // LDK1, validated by the host
            if (!mods.size) return;
            mods.clear();
        }
        labelsChanged();
    }
    function stopRepeat() {
        clearTimeout(hold);
        clearInterval(repeat);
        pressing=null;
    }
    function drawKeys(next) {
        stopRepeat();
        layer=next;
        rows.replaceChildren();
        for (const b of $('layers').querySelectorAll('button')) flag(b,b.dataset.layer===layer);
        const aria={...names,MetaLeft:mac?'Command':'Windows',AltLeft:mac?'Option':'Alt',
                    Enter:mac?'Return':'Enter'};
        for (const keys of pages()[layer]) {
            const row=document.createElement('div');
            row.className='key-row';
            for (const key of keys) {
                const b=document.createElement('button');
                b.dataset.key=key;
                if (common[key] || special[mac?'mac':'win'][key]) b.classList.add('cmd');
                if (key==='Space') b.classList.add('space');
                if (['Enter','ShiftLeft','Backspace','CapsLock'].includes(key)) b.classList.add('wide');
                if (key==='Enter') b.classList.add('primary');
                if (aria[key]) b.setAttribute('aria-label',aria[key]);
                b.onclick=e=>{ if (!e.detail || !repeatable.has(key)) type(key); };
                if (repeatable.has(key)) {
                    b.onpointerdown=e=>{
                        if (!e.isPrimary || e.button!==0 || !allowed()) return;
                        stopRepeat();
                        capture(b,e.pointerId);
                        pressing=e.pointerId;
                        type(key);
                        if (pressing===e.pointerId)
                            hold=setTimeout(()=>{repeat=setInterval(()=>type(key),70);},420);
                    };
                    b.onpointerup=b.onpointercancel=b.onlostpointercapture=e=>{
                        if (e.pointerId===pressing) stopRepeat();
                    };
                }
                row.appendChild(b);
            }
            rows.appendChild(row);
        }
        labelsChanged();
    }
    for (const b of $('layers').querySelectorAll('button')) b.onclick=()=>drawKeys(b.dataset.layer);
    $('deckIme').onclick=()=>{reset();input(7);};
    function reset() {
        stopRepeat();
        drag=null;
        mods.clear();
        labelsChanged();
    }
    function menu(open) {
        tools.classList.toggle('open',open);
        more.setAttribute('aria-expanded',String(open));
    }
    // Use fractions of the available travel so rotation, fullscreen and safe
    // area changes cannot strand the grip off screen. Moving is entirely local.
    const grip=$('moveDeck'), panel=deck.querySelector('.deck-inner');
    let dockX=.5, dockY=1, drag=null, placed=false, dragged=false;
    function dock(x,y) {
        dockX=Math.max(0,Math.min(1,x));
        dockY=Math.max(0,Math.min(1,y));
        deck.style.setProperty('--dock-x',dockX);
        deck.style.setProperty('--dock-y',dockY);
    }
    function flip() {
        placed=true;
        dock(dockX,dockY<.5?1:0);
    }
    grip.onpointerdown=e=>{
        if (drag || e.button!==0 || !e.isPrimary) return;
        e.preventDefault();
        dragged=false;
        capture(grip,e.pointerId);
        const style=getComputedStyle(deck);
        const w=deck.clientWidth-parseFloat(style.paddingLeft)-parseFloat(style.paddingRight);
        const h=deck.clientHeight-parseFloat(style.paddingTop)-parseFloat(style.paddingBottom);
        drag={id:e.pointerId, x:e.clientX, y:e.clientY, startX:dockX, startY:dockY,
            width:w-panel.offsetWidth, height:h-panel.offsetHeight};
    };
    grip.onpointermove=e=>{
        if (drag?.id!==e.pointerId) return;
        const dx=e.clientX-drag.x, dy=e.clientY-drag.y;
        if (!dragged && Math.hypot(dx,dy)<4) return;
        placed=dragged=true;
        dock(drag.startX+(drag.width>1?dx/drag.width:0),drag.startY+(drag.height>1?dy/drag.height:0));
    };
    grip.onpointerup=grip.onpointercancel=grip.onlostpointercapture=e=>{
        if (drag?.id!==e.pointerId) return;
        drag=null;
    };
    // A touch browser may hit-test the synthesized click after pointerup.
    // Flipping earlier can direct that click to a key under the old grip.
    grip.onclick=e=>{if (!dragged || !e.detail) flip();};
    function show(open) {
        menu(false);
        deck.hidden=!open;
        flag($('keyboard'),open);
        if (open) {
            drawKeys('abc');
            const cursor=$('pointer');
            if (!placed) dock(.5,!cursor.hidden && cursor.getBoundingClientRect().top >
                surface.getBoundingClientRect().top+surface.clientHeight/2 ? 0 : 1);
        }
        layout();
    }
    function toggle() {
        if (!allowed()) return;
        release();
        if (allowed()) show(deck.hidden);
        surface.focus({preventScroll:true});
    }
    function access(ready,isMac) {
        $('keyboard').hidden=!ready;
        if (ready) {
            mac=isMac;
            const name=mac?'macOS':'Windows';
            deck.dataset.platform=mac?'mac':'win';
            $('keyPlatform').textContent=name;
            rows.setAttribute('aria-label',name+' 屏幕键盘');
        } else {
            reset();
            placed=false;
            show(false);
        }
    }
    $('keyboard').onclick=$('hideDeck').onclick=toggle;
    more.onclick=()=>menu(!tools.classList.contains('open'));
    tools.onclick=()=>menu(false);
    document.addEventListener('pointerdown',e=>{
        if (!more.contains(e.target) && !tools.contains(e.target)) menu(false);
    });
    fullKeys.addEventListener('change',()=>{if (!deck.hidden) drawKeys(layer);});
    new ResizeObserver(()=>layout()).observe(surface);
    return {access,reset,menu};
}
