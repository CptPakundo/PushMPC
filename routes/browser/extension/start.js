// Put into the page by our button in the browser's bar (background.js), or by the browser itself where the viewer chose "always": the one file here that is no module, since the browser takes none. The first time it starts us, each further click is off or on.
(() => {
  const KEY = '__smoother_motion__', mine = globalThis[KEY]; if (mine) return mine.click?.();
  const safe = f => { try { const p = f(); p?.catch?.(() => {}); return p; } catch { return null; } };   // after an update of the extension the old page has no one to talk to
  globalThis[KEY] = {};
  (async () => {
    const [{ begin }, { siteOf }, { read }] = await Promise.all(['page.js', 'sites.js', 'settings.js'].map(f => import(chrome.runtime.getURL(f)))), site = siteOf(location.href); if (!site) { delete globalThis[KEY]; return; }
    const open = async () => begin({ site, settings: await read(chrome.storage), tell: t => safe(() => chrome.runtime.sendMessage(t)) }); let page = await open();
    safe(() => chrome.storage.onChanged.addListener(async () => page?.set(await read(chrome.storage))));
    globalThis[KEY].click = async () => { if (page?.on) { page.close(); page = null; } else if (page) page.click(); else page = await open(); };
  })().catch(() => { delete globalThis[KEY]; });
})();
