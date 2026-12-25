// Natural daylight for Tides, on the fixed composition. Real skies fade from blue
// through near-white into a faint warm haze (never blue straight into yellow, which
// turns green), and land loses color and contrast with distance.
// Load after tides-clear.js, which renders and blends these.
(() => {
  const light = (sky, sea, inks, more = {}) => ({
    sky, sea, inks, glow: sky[3], glowA: .16, bandA: .3, swell: sea[3], swellA: .12, foot: .8, mirror: .5,
    disc: ['#fffefa', '#ffedc0'], halo: '#ffefcc', haloA: .46, core: '#fff8e8', coreA: .4,
    ripple: '#f8f2de', rippleK: 1.9, path: '#fff8e6', pathK: .9, ...more,
  });
  const days = {
    summer: light(['#3f7fb4', '#6fa5ca', '#b5d0da', '#ebe6d4', '#f9e9c8'], ['#c3cec6', '#639bb2', '#34718f', '#22536f'], ['#a9b9b0', '#76917d', '#4b6d51', '#2f4a37']),
    limestone: light(['#3a78b2', '#699fc7', '#b6cfdb', '#ede7da', '#f9eace'], ['#c6cdc8', '#5a93b0', '#30698e', '#204c6c'], ['#d6cebd', '#c0b196', '#978a6e', '#5f6348']),
    spruce: light(['#386f9f', '#6697b8', '#b0c8d1', '#e8e2d2', '#f6e6c8'], ['#b8c5c0', '#5a88a0', '#315f7a', '#1e435c'], ['#98aca8', '#61827a', '#395b51', '#213d37']),
    afternoon: light(['#4a7ba8', '#80a5c0', '#cdd0cc', '#f3dfc0', '#fbe0b4'], ['#dccdb2', '#7f9fae', '#456f88', '#2b4f68'], ['#c6b79c', '#9c9070', '#6c6a4a', '#454a33'], {disc: ['#fffcf0', '#ffe2a2'], halo: '#ffe0aa', haloA: .52}),
    seahaze: light(['#5b8db4', '#8db0c5', '#cdd5d3', '#efe2ca', '#f8e4c2'], ['#dbd5c2', '#93b0bb', '#5d879b', '#3d687f'], ['#c5c9bf', '#9baba0', '#70897d', '#4b675a'], {foot: .7}),
    spring: light(['#3d7db0', '#6ea4c8', '#b8d0d8', '#ede6d4', '#f9e8c6'], ['#c6cfc2', '#6a9db0', '#3a728c', '#25546c'], ['#b3bfa6', '#8b9f74', '#64804f', '#415a38']),
    drygrass: light(['#3b7bae', '#6ba0c3', '#b9ccd2', '#f0e3cc', '#fbe5c0'], ['#cdcab8', '#6196ac', '#366b89', '#224d67'], ['#d6c39c', '#bda470', '#917c4e', '#565434']),
    sandstone: light(['#3f7dac', '#72a4c2', '#bfccd0', '#f0dfca', '#fae1c2'], ['#d2c8b8', '#6b97a9', '#3c6d86', '#264e66'], ['#d2b9a2', '#b48f74', '#8a6853', '#584a3d']),
  };
  for (const [name, state] of Object.entries(days)) TidesClear.define(name, state);
  window.TidesNatural = Object.keys(days);
})();
