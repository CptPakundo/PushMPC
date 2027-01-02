// The switches of the options page, kept by the browser on this PC; which there are and what they are at first says schema/settings.json (browser). `always` is no setting of ours: it is the browser's own record of the access the viewer gave (options.js).
import { SWITCHES } from './switches.js';
export const read = async storage => { const s = await storage.local.get(SWITCHES); return Object.fromEntries(Object.entries(SWITCHES).map(([k, v]) => [k, typeof s[k] === 'boolean' ? s[k] : v])); };
