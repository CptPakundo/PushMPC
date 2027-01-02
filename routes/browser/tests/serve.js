// The test page for a real browser, on 127.0.0.1 alone: the extension's own files as pack.js lays them out, with nothing installed. Its small clips are drawn by ffmpeg, films may be added.
//   node routes/browser/pack.js; node routes/browser/tests/serve.js [--films <folder with .mp4 or .webm>] [--out <folder for results>] [--port 18744] [--minutes 30]
// Open http://127.0.0.1:18744/ and run `await run()` in the page, or click its button. Stop: /stop, or the time is over.
'use strict';
const http = require('http'), fs = require('fs'), path = require('path'), { spawnSync } = require('child_process'), root = path.resolve(__dirname, '../../..'), opt = (n, d) => { const i = process.argv.indexOf('--' + n); return i < 0 ? d : process.argv[i + 1]; };
const PORT = +opt('port', 18744), ME = `127.0.0.1:${PORT}`, OUT = path.resolve(opt('out', path.join(root, 'build/browser/test'))), DIRS = { ext: path.join(root, 'build/browser/extension'), films: opt('films', ''), clips: path.join(OUT, 'clips') };
const TYPES = { '.html': 'text/html; charset=utf-8', '.js': 'text/javascript', '.json': 'application/json', '.wasm': 'application/wasm', '.mp4': 'video/mp4', '.webm': 'video/webm', '.png': 'image/png', '.vtt': 'text/vtt' };
// a bar that crosses the picture in 4 s over a moving ground; cuts: a warm shot and a cold one by turns, every second
const light = (pixels, primaries, curve, matrix) => `,scale=out_color_matrix=${primaries}:out_range=tv,format=${pixels},setparams=color_primaries=${primaries}:color_trc=${curve}:colorspace=${matrix}:range=tv`, SDR = light('yuv420p', 'bt709', 'bt709', 'bt709');
const bar = (w, h, r, s) => `testsrc2=s=${w}x${h}:r=${r}:d=${s},hue=s=0.4[g];color=white:s=${w >> 5}x${h}:r=${r}:d=${s}[b];[g][b]overlay=x='mod(t,4)/4*W':y=0${SDR}[v]`, h264 = ['-c:v', 'libx264', '-preset', 'veryfast', '-crf', '18', '-g', '48'];
const CLIPS = { 'bar-25.mp4': [bar(1280, 720, 25, 24), h264], 'bar-30.mp4': [bar(720, 1280, 30, 24), h264], 'bar-60.mp4': [bar(1920, 1080, 60, 30), h264], 'small-24.mp4': [bar(640, 360, 24, 24), h264],
  'beep-24.mp4': [`${bar(1280, 720, 24, 60)};aevalsrc='0.5*sin(2*PI*1000*t)*lt(mod(t,1),0.1)':s=48000:d=60[s]`, [...h264, '-map', '[v]', '-map', '[s]', '-c:a', 'aac', '-b:a', '128k']],
  'cuts-24.mp4': [`color=0xc03010:s=1280x720:r=24:d=16[a];color=0x1030c0:s=1280x720:r=24:d=16[c];color=0xf0a020:s=200x200:r=24:d=16[p];color=0x20c0f0:s=200x200:r=24:d=16[q];[a][p]overlay=x='mod(t*300,1080)':y=100[x];[c][q]overlay=x='1080-mod(t*300,1080)':y=420[y];[x][y]overlay=enable='mod(floor(t+0.0001),2)'${SDR}[v]`, h264],
  'hdr-24.mp4': [`testsrc2=s=1280x720:r=24:d=12${light('yuv420p10le', 'bt2020', 'smpte2084', 'bt2020nc')}[v]`, ['-c:v', 'libsvtav1', '-preset', '10', '-crf', '35']] };
fs.mkdirSync(DIRS.clips, { recursive: true });
for (const [f, [graph, code]] of Object.entries(CLIPS)) { const to = path.join(DIRS.clips, f); if (fs.existsSync(to)) continue; const r = spawnSync('ffmpeg', ['-hide_banner', '-loglevel', 'error', '-y', '-threads', '2', '-filter_complex_threads', '1', '-filter_complex', graph, ...(code.includes('-map') ? [] : ['-map', '[v]']), ...code, '-movflags', '+faststart', to], { windowsHide: true, encoding: 'utf8' }); if (r.status !== 0) { fs.rmSync(to, { force: true }); console.error(`${f}: ${r.stderr || r.error}`); process.exit(1); } }
if (!fs.existsSync(path.join(DIRS.ext, 'manifest.json'))) { console.error('no extension there: node routes/browser/pack.js'); process.exit(1); }
const server = http.createServer((q, a) => {
  const u = new URL(q.url, 'http://' + ME), end = (c, t = '') => { a.writeHead(c, { 'content-type': 'text/plain' }); a.end(t); }; if (q.headers.host !== ME || (q.headers.origin && q.headers.origin !== 'http://' + ME)) return end(403);
  if (u.pathname === '/stop') { end(200, 'stopping'); return quit(); }
  if (u.pathname === '/save' && q.method === 'POST') { const n = path.basename(u.searchParams.get('name') || ''), parts = []; if (!/^[\w-]+\.(json|png)$/.test(n)) return end(400); q.on('data', d => parts.push(d)); q.on('end', () => { fs.writeFileSync(path.join(OUT, n), Buffer.concat(parts)); end(200); }); return; }
  if (u.pathname === '/films.json') return end(200, JSON.stringify(DIRS.films ? fs.readdirSync(DIRS.films).filter(f => /\.(mp4|webm)$/.test(f)) : []));
  const m = u.pathname.match(/^\/(ext|films|clips)\/((?:engine\/)?[\w.-]+)$/), f = u.pathname === '/' ? path.join(__dirname, 'page.html') : u.pathname === '/run.js' ? path.join(__dirname, 'run.js') : m && DIRS[m[1]] ? path.join(DIRS[m[1]], m[2]) : null; if (q.method !== 'GET' || !f || !fs.existsSync(f)) return end(404);
  const size = fs.statSync(f).size, r = (q.headers.range || '').match(/^bytes=(\d+)-(\d*)$/), from = r ? +r[1] : 0, to = r && r[2] ? Math.min(+r[2], size - 1) : size - 1; if (from > to) return end(416);
  a.writeHead(r ? 206 : 200, { 'content-type': TYPES[path.extname(f)] || 'application/octet-stream', 'content-length': to - from + 1, 'accept-ranges': 'bytes', 'cache-control': 'no-store', ...(r ? { 'content-range': `bytes ${from}-${to}/${size}` } : {}), 'content-security-policy': "default-src 'none'; script-src 'self' 'wasm-unsafe-eval'; style-src 'unsafe-inline'; connect-src 'self'; media-src 'self'; img-src 'self' blob:" });
  fs.createReadStream(f, { start: from, end: to }).on('error', () => a.destroy()).pipe(a);
});
const quit = () => { server.close(); server.closeAllConnections?.(); setTimeout(() => process.exit(0), 200); };
server.on('error', e => { console.error(String(e)); process.exit(1); }); server.listen(PORT, '127.0.0.1', () => console.log(`http://${ME}/`)); setTimeout(quit, +opt('minutes', 30) * 60000).unref();
