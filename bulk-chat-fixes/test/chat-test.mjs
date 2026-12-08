// Drives /chat in headless Chromium over the DevTools protocol and reports
// one line per check: the result, and whether the stage should pass it.
// Usage: node chat-test.mjs DEVTOOLS-PORT BASE-URL STAGE
const [, , devPort, base, stageArg] = process.argv;
const stage = Number(stageArg);
const chatUrl = base + '/chat';

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

async function connect() {
  let target;
  for (let i = 0; i < 100 && !target; ++i) {
    try {
      const r = await fetch(`http://127.0.0.1:${devPort}/json/new?about:blank`,
                            { method: 'PUT' });
      target = await r.json();
    } catch (e) {
      await sleep(100);
    }
  }
  if (!target) throw new Error('no DevTools endpoint');
  const ws = new WebSocket(target.webSocketDebuggerUrl);
  await new Promise((res, rej) => { ws.onopen = res; ws.onerror = rej; });
  let id = 0;
  const pending = new Map();
  const exceptions = [];
  ws.onmessage = (m) => {
    const d = JSON.parse(m.data);
    if (d.id && pending.has(d.id)) {
      const { res, rej } = pending.get(d.id);
      pending.delete(d.id);
      if (d.error) rej(new Error(d.error.message)); else res(d.result);
    } else if (d.method === 'Runtime.exceptionThrown') {
      const x = d.params.exceptionDetails;
      exceptions.push((x.exception && x.exception.description) || x.text);
    }
  };
  const send = (method, params = {}) => new Promise((res, rej) => {
    pending.set(++id, { res, rej });
    ws.send(JSON.stringify({ id, method, params }));
  });
  return { send, exceptions, close: () => ws.close() };
}

const cdp = await connect();
await cdp.send('Page.enable');
await cdp.send('Runtime.enable');
await cdp.send('Network.enable');
await cdp.send('Emulation.setFocusEmulationEnabled', { enabled: true });

async function ev(expression) {
  const r = await cdp.send('Runtime.evaluate',
    { expression, awaitPromise: true, returnByValue: true });
  if (r.exceptionDetails) {
    throw new Error(r.exceptionDetails.exception?.description
                    || r.exceptionDetails.text);
  }
  return r.result.value;
}
async function waitFor(expression, timeout = 6000) {
  const end = Date.now() + timeout;
  while (Date.now() < end) {
    try { if (await ev(expression)) return true; } catch (e) { /* retry */ }
    await sleep(50);
  }
  return false;
}
const READY = `document.readyState==='complete' && !!window.fossil?.page?.chat`;
async function goto(url) {
  await cdp.send('Page.navigate', { url });
  if (url === chatUrl) {
    if (!await waitFor(`location.pathname.endsWith('/chat') && ${READY}`)) {
      throw new Error('chat did not load');
    }
  } else {
    await waitFor(`location.href===${JSON.stringify(url)}`);
  }
}
async function reload() {
  await ev('window.__old = 1');
  await cdp.send('Page.reload');
  if (!await waitFor(`!window.__old && ${READY}`)) {
    throw new Error('chat did not reload');
  }
}
// A new /chat page with no stored draft, whose Back entry is about:blank.
async function fresh() {
  await goto(chatUrl);
  await ev('sessionStorage.clear()');
  await goto('about:blank');
  await goto(chatUrl);
}
const INPUT = `document.querySelector('.chat-input-field:not(.hidden)')`;
const inputText = () => ev(
  `(()=>{const e=${INPUT}; return (e.isContentEditable ? e.innerText : e.value).trim();})()`);
const focused = () => ev(`document.activeElement===${INPUT}`);
const blur = () => ev(`document.activeElement.blur()`);
const click = (sel) => ev(`document.querySelector(${JSON.stringify(sel)}).click()`);
const shown = (sel) => ev(
  `!document.querySelector(${JSON.stringify(sel)}).classList.contains('hidden')`);
// history.back() can leave the page before the evaluate call returns.
const back = async () => { try { await ev('history.back()'); } catch (e) { /* navigated */ } };
const LEFT = `!location.pathname.endsWith('/chat')`;
const onChat = () => ev(`location.pathname.endsWith('/chat')`);
async function type(text) {
  await ev(`${INPUT}.focus()`);
  await cdp.send('Input.insertText', { text });
}
const PREVIEW = `document.querySelector('#chat-preview-content').innerText`;
const SEARCH = '#chat-search';
const BTN_SEARCH = '#chat-button-search';
const BTN_PREVIEW = '#chat-button-preview';

// One message, for the search checks to find.
await goto(chatUrl);
await type('alpha first message');
await click('#chat-button-submit');
await waitFor(`!!document.querySelector('#chat-messages-wrapper .message-widget[data-msgid]')`);

const from = (n) => (s) => s >= n;
const always = () => true;
const checks = [
  ['01', 'search button puts focus in the input field', from(1), async () => {
    await fresh(); await blur(); await click(BTN_SEARCH);
    return await shown(SEARCH) && await focused();
  }],
  ['01', '"Close Search" puts focus in the input field', from(1), async () => {
    await fresh(); await click(BTN_SEARCH); await blur();
    await click(SEARCH + ' .action-close');
    return !await shown(SEARCH) && await focused();
  }],
  ['01', '"Clear results" puts focus in the input field', from(1), async () => {
    await fresh(); await click(BTN_SEARCH); await blur();
    await click(SEARCH + ' .action-clear');
    return !await shown(SEARCH) && await focused();
  }],
  ['01', '"Close Preview" puts focus in the input field', from(1), async () => {
    await fresh(); await type('hi'); await click(BTN_PREVIEW);
    await waitFor(`${PREVIEW}.includes('hi')`);
    await blur(); await click('#chat-preview .action-close');
    return !await shown('#chat-preview') && await focused();
  }],
  ['02', 'Back closes the search view and stays on /chat', from(2), async () => {
    await fresh(); await click(BTN_SEARCH);
    await back(); await sleep(1500);
    return await onChat() && !await shown(SEARCH);
  }],
  ['02', 'Forward after that Back reopens the search view', from(2), async () => {
    await fresh(); await click(BTN_SEARCH);
    await back(); await sleep(1500);
    await ev('history.forward()'); await sleep(1500);
    return await onChat() && await shown(SEARCH);
  }],
  ['02', '"Close Search" then Back leaves /chat', always, async () => {
    await fresh(); await click(BTN_SEARCH);
    await click(SEARCH + ' .action-close'); await sleep(400);
    await back();
    return await waitFor(LEFT, 5000);
  }],
  ['02', '"Clear results" then Back leaves /chat', always, async () => {
    await fresh(); await click(BTN_SEARCH);
    await click(SEARCH + ' .action-clear'); await sleep(400);
    await back();
    return await waitFor(LEFT, 5000);
  }],
  ['02', 'search opened and closed twice, then Back leaves /chat', always, async () => {
    await fresh();
    for (let i = 0; i < 2; ++i) {
      await click(BTN_SEARCH); await sleep(200);
      await click(SEARCH + ' .action-close'); await sleep(400);
    }
    await back();
    return await waitFor(LEFT, 5000);
  }],
  ['03', 'unsent text is in the input field after a reload', from(3), async () => {
    await fresh(); await type('draft one'); await reload();
    return await inputText() === 'draft one';
  }],
  ['03', 'text used as a search term is in the input field after a reload', from(3), async () => {
    await fresh(); await type('lost text'); await click(BTN_SEARCH);
    await sleep(300); await reload();
    return await inputText() === 'lost text';
  }],
  ['03', 'a sent message is not in the input field after a reload', always, async () => {
    await fresh(); await type('sent message'); await click('#chat-button-submit');
    await waitFor(`${INPUT}.innerText.trim()===''`); await sleep(300);
    await reload();
    return await inputText() === '';
  }],
  ['03', 'a term typed in the search view is not there after a reload', always, async () => {
    await fresh(); await click(BTN_SEARCH); await type('term');
    await reload();
    return await inputText() === '';
  }],
  ['04', '"Restore to input" returns the text and closes the search view', from(4), async () => {
    await fresh(); await type('keep me'); await click(BTN_SEARCH);
    if (!await shown(SEARCH + ' .action-restore')) return false;
    await blur(); await click(SEARCH + ' .action-restore');
    return !await shown(SEARCH) && await inputText() === 'keep me'
      && await focused() && !await shown(SEARCH + ' .action-restore');
  }],
  ['04', 'the restored text is in the input field after a reload', from(4), async () => {
    await fresh(); await type('keep me'); await click(BTN_SEARCH);
    await click(SEARCH + ' .action-restore'); await sleep(400); await reload();
    return await inputText() === 'keep me';
  }],
  ['04', 'no restore button when search opens with an empty input field', from(4), async () => {
    await fresh(); await click(BTN_SEARCH);
    return !await shown(SEARCH + ' .action-restore');
  }],
  ['04', 'after "Clear results" a reload leaves the input field empty',
    (s) => s !== 3, async () => {
    await fresh(); await type('drop me'); await click(BTN_SEARCH);
    await click(SEARCH + ' .action-clear'); await sleep(400); await reload();
    return await inputText() === '';
  }],
  ['05', 'the Preview button closes a preview of unchanged text', from(5), async () => {
    await fresh(); await type('same'); await click(BTN_PREVIEW);
    await waitFor(`${PREVIEW}.includes('same')`); await sleep(200);
    await click(BTN_PREVIEW); await sleep(400);
    return !await shown('#chat-preview');
  }],
  ['05', 'the Preview button renders changed text again', always, async () => {
    await fresh(); await type('aaa'); await click(BTN_PREVIEW);
    await waitFor(`${PREVIEW}.includes('aaa')`); await sleep(200);
    await type('bbb'); await click(BTN_PREVIEW);
    return await waitFor(`${PREVIEW}.includes('aaabbb')`) && await shown('#chat-preview');
  }],
  ['05', 'the Preview button retries after a failed request', always, async () => {
    await fresh(); await type('retry');
    await cdp.send('Network.setBlockedURLs', { urls: ['*preview-text*'] });
    await click(BTN_PREVIEW);
    const failed = await waitFor(`${PREVIEW}.includes('ERROR')`);
    await cdp.send('Network.setBlockedURLs', { urls: [] });
    if (!failed) return false;
    await sleep(200); await click(BTN_PREVIEW);
    return await waitFor(`${PREVIEW}.includes('retry') && !${PREVIEW}.includes('ERROR')`)
      && await shown('#chat-preview');
  }],
];

let unexpected = 0;
for (const [patch, name, expect, fn] of checks) {
  let got, threw;
  try { got = !!(await fn()); } catch (e) { got = false; threw = e.message; }
  await cdp.send('Network.setBlockedURLs', { urls: [] });
  const ok = got === expect(stage);
  if (!ok) {
    ++unexpected;
    if (threw) console.log('  threw: ' + threw);
    const h = await cdp.send('Page.getNavigationHistory');
    console.log('  at entry ' + h.currentIndex + ' of: '
                + h.entries.map((e) => e.url).join(' | '));
    try { console.log('  ' + await ev('location.href + " " + history.length')); }
    catch (e) { console.log('  evaluate failed: ' + e.message); }
  }
  console.log(`stage ${stage} patch ${patch} ${got ? 'pass' : 'fail'} ` +
              `${ok ? 'expected  ' : 'UNEXPECTED'} ${name}`);
}
console.log(`stage ${stage}: ${unexpected} unexpected, ` +
            `${cdp.exceptions.length} uncaught exceptions`);
for (const x of cdp.exceptions) console.log('  exception: ' + x);
cdp.close();
process.exit(unexpected || cdp.exceptions.length ? 1 : 0);
