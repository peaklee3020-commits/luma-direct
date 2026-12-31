// Inject responses only in this throwaway tab. No secrets are read or logged.
import assert from 'node:assert/strict';

export async function checkSignaling(js,until) {
    for (const [status,mime,body,phase] of [
        [400,'text/html','Bad request','HTTPS'],
        [400,'application/json','{}','HTTPS'],
        [400,'application/json','{"error":"invalid_origin"}','请求来源'],
        [400,'application/json','{"error":"invalid_content_type"}','请求类型'],
        [400,'application/json','{"error":"invalid_request"}','请求格式'],
        [502,'text/html','Bad gateway','HTTPS'],
        [403,'text/html','Content filter','HTTPS'],
        [409,'text/html','Conflict','HTTPS'],
        [403,'application/json','{"error":"gateway"}','HTTPS'],
        [200,'application/json','{}','HTTPS'],
        [422,'application/json','{"error":"incompatible"}','WebRTC'],
    ]) {
        await js(`(()=>{
            const previous = window.fetch;
            window.received = false;
            window.fetch=(url,init)=>{
                if (url!=='/v1/offer') return previous(url,init);
                window.fetch=previous;
                window.received=true;
                return Promise.resolve(new Response(`+JSON.stringify(body)+`,{
                    status:`+status+`, headers:{'Content-Type':`+JSON.stringify(mime)+`}
                }));
            };
            document.querySelector('#connect').click();
        })()`);
        await until(()=>js('window.received && !document.querySelector("#home").hidden'),3000,
            'Did not return from rejected signaling request');
        const message=await js('document.querySelector("#message").textContent');
        assert(message.includes(phase), 'Wrong error category on '+status+' '+mime+' expected '+phase);
        if (phase==='HTTPS') assert(!message.includes('UDP') && !message.includes('已停用'));
        if (status===502) assert(message.includes('502'));
    }
    console.log('PASS foreign HTTPS errors are distinct from link and WebRTC errors');
}
