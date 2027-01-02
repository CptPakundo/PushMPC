// The options page: our switches, and for each site "always on", which is the browser's own question for access. Nothing waits for a Save button.
import { SITES } from './sites.js';
import { read } from './settings.js';
import { WORDS, fill } from './words.js';
const O = WORDS.options, rows = document.getElementById('rows');
function row(name, tip, on, change) {
  const l = document.createElement('label'), i = document.createElement('input'), b = document.createElement('b'), s = document.createElement('small'); i.type = 'checkbox'; i.checked = on; b.textContent = name; s.textContent = tip; l.append(i, b, s); rows.append(l);
  i.addEventListener('change', async () => { i.checked = await change(i.checked); }); return i;
}
document.title = document.querySelector('h1').textContent = fill(O.title);
const now = await read(chrome.storage), keep = k => async v => { await chrome.storage.local.set({ [k]: v }); return v; };
for (const k of Object.keys(now)) row(fill(O[k]), fill(O[k + 'Tip']), now[k], keep(k));
for (const s of SITES) {
  const at = { origins: [s.match] }, box = row(fill(O.always, { site: s.name }), fill(O.alwaysTip, { site: s.name }), await chrome.permissions.contains(at), async v => { try { await (v ? chrome.permissions.request(at) : chrome.permissions.remove(at)); } catch { /* the browser said no */ } return chrome.permissions.contains(at); });
  const again = async () => { box.checked = await chrome.permissions.contains(at); }; chrome.permissions.onAdded.addListener(again); chrome.permissions.onRemoved.addListener(again);
}
