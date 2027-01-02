// Our button in the browser's bar, and "always on this site". Sleeps until one of them is used.
import { SITES, siteOf } from './sites.js';
import { WORDS, fill } from './words.js';

const mark = (tabId, text, badge) => { chrome.action.setBadgeText({ tabId, text: badge }).catch(() => {}); chrome.action.setTitle({ tabId, title: text }).catch(() => {}); };
chrome.action.onClicked.addListener(async tab => {
  if (!siteOf(tab.url)) return mark(tab.id, fill(WORDS.elsewhere), '–');
  try { await chrome.scripting.executeScript({ target: { tabId: tab.id }, files: ['start.js'] }); } catch (e) { mark(tab.id, String(e.message || e), '!'); }
});
chrome.runtime.onMessage.addListener((m, from) => { if (from.id === chrome.runtime.id && from.tab && typeof m.text === 'string') mark(from.tab.id, m.text, m.on ? 'on' : ''); });

// the access the viewer gave or took back, here or in the browser's own list, is the one truth; our entry follows it
const follow = async () => {
  const have = new Set((await chrome.scripting.getRegisteredContentScripts()).map(s => s.id));
  for (const s of SITES) { const may = await chrome.permissions.contains({ origins: [s.match] }); if (may && !have.has(s.id)) await chrome.scripting.registerContentScripts([{ id: s.id, matches: [s.match], js: ['start.js'], runAt: 'document_idle' }]); else if (!may && have.has(s.id)) await chrome.scripting.unregisterContentScripts({ ids: [s.id] }); }
};
let line = Promise.resolve(); const soon = () => { line = line.then(follow).catch(() => {}); };   // one after the other: two at once would enter it twice
chrome.permissions.onAdded.addListener(soon); chrome.permissions.onRemoved.addListener(soon); chrome.runtime.onInstalled.addListener(soon); chrome.runtime.onStartup.addListener(soon);
