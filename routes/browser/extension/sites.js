// The sites we work on: the ONE table, and the only file that knows anything of a site. pack.js takes the manifest's addresses from here.
//   match     the addresses (a match pattern of the browser's), player: the box that holds the video and what the site draws over it
//   advert    the player while an advert plays (left exactly as it is), controls: the bar our button stands in, leave: videos that are not the one being watched
// Read in the page's own markup (YouTube: Framegen's notes of December 2026, the preview's name from memory); a name that no longer fits costs the button or that one rule, never the picture
export const SITES = [
  { id: 'youtube', name: 'YouTube', match: 'https://www.youtube.com/*', player: '.html5-video-player', advert: '.ad-showing, .ad-interrupting', controls: '.ytp-right-controls', leave: '#inline-preview-player' },
];
export const siteOf = url => SITES.find(s => String(url || '').startsWith(s.match.slice(0, -1))) || null;
