// A local, deliberately rejecting gateway. Only test public home pages.
// Each route belongs to a temporary Chrome context and the stub never forwards.
import assert from 'node:assert/strict';
import {once} from 'node:events';
import {createServer} from 'node:http';
import {setTimeout as delay} from 'node:timers/promises';

export async function checkBrowserRoute(request,server) {
    assert.equal(server,'https://127.0.0.1:49329/');
    const address=new URL(server).host;
    let http=0,https=0;
    const reject=createServer((req,res)=>{
        if (req.headers.host===address) ++http;
        res.writeHead(502,{'Content-Length':0,Connection:'close'});
        res.end();
    });
    reject.on('connect',(req,socket)=>{
        socket.on('error',()=>{});
        if (req.url===address) ++https;
        socket.end('HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\nConnection: close\r\n\r\n');
    });
    reject.listen(0,'127.0.0.1');
    await once(reject,'listening');
    async function visit(direct) {
        const {browserContextId}=await request('Target.createBrowserContext',{
            proxyServer:'http://127.0.0.1:'+reject.address().port,
            proxyBypassList:direct?'127.0.0.1':'<-loopback>',disposeOnDetach:true
        });
        try {
            const {targetId}=await request('Target.createTarget',{browserContextId,url:'about:blank'});
            const {sessionId}=await request('Target.attachToTarget',{targetId,flatten:true});
            const cdp=(method,params)=>request(method,params,sessionId);
            await cdp('Page.enable');
            const nav=await cdp('Page.navigate',{url:server});
            if (!direct) {
                assert(https>0 && nav.errorText,'expected HTTPS tunnel rejection');
                const plain=await cdp('Page.navigate',{url:'http://'+address+'/'});
                assert(http>0 && plain.errorText,'expected HTTP 502 from the fixture gateway');
                console.log('Local gateway HTTP 502:',plain.errorText,'HTTPS:',nav.errorText);
                return;
            }
            assert(!nav.errorText,'direct HTTPS home request failed');
            for (let retry=0; retry<30; ++retry) {
                const r=await cdp('Runtime.evaluate',{
                    expression:'document.body?.innerText.includes("复制完整的 HTTPS 访问链接")',
                    returnByValue:true
                }).catch(()=>null);
                if (r?.result?.value===true) return;
                await delay(50);
            }
            throw Error('Expected the public page without an access token');
        } finally {
            await request('Target.disposeBrowserContext',{browserContextId});
        }
    }
    try {
        await visit(false);
        const requests=http+https;
        await visit(true);
        assert.equal(http+https,requests);
        console.log('PASS direct HTTPS page available without credentials, no request to local gateway');
    } finally {
        reject.closeAllConnections();
        reject.close();
    }
}
