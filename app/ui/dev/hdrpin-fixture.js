// Dev only (not shipped): fixture models for the HDR calibration block (generic screen and profile names).
(() => {
  const keep = location.hash === '#keep', off = location.hash === '#off';   // #off: Off mode + the reset note
  const m = { mode: off ? 'off' : 'everywhere', error: off ? 'reset' : null, onChange: () => {},
    screens: [
      { id: 'mon', name: 'Monitor', edidMaxNits: 1015, chosen: 'Monitor profile', decision: 'pinned', windowsProfile: 'Monitor profile',
        profiles: [{ name: 'Monitor profile', peakNits: 1000 }, { name: 'TV profile', peakNits: 1400 }] },
      { id: 'tv', name: 'TV', edidMaxNits: 1450, chosen: 'TV profile', decision: keep ? 'askKeepMine' : 'pinned',
        windowsProfile: keep ? 'New calibration' : 'TV profile',
        profiles: [{ name: 'Monitor profile', peakNits: 1000 }, { name: 'TV profile', peakNits: 1400 }, { name: 'New calibration', peakNits: 1380 }] },
      { id: 'twin', name: 'Second TV', edidMaxNits: 1450, chosen: '', decision: 'none', windowsProfile: '', blocked: 'cloned', profiles: [] }],
    giveBack: keep ? { saved: true, state: 'partial', failedScreens: ['tv'] } : { saved: !off, state: 'idle', failedScreens: [] } };
  HdrPin.render(document.getElementById('hp'), m);
})();
