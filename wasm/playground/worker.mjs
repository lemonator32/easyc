// worker.mjs - runs EasyC off the page's main thread (see protocol.mjs).
import { EasyC } from './easyc.mjs';
import { createHandler } from './protocol.mjs';

const handler = createHandler(EasyC, (msg) => self.postMessage(msg));
self.onmessage = (e) => { handler.handle(e.data); };
handler.start().catch((e) => {
    self.postMessage({ type: 'fatal', message: `cannot load EasyC: ${e && e.message ? e.message : e}` });
});
