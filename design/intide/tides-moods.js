// Warm day moods for Tides. The composition is fixed: each entry only recolors the
// shipped scene (sky and sea from the top down, headlands from far to near).
// Load after tides-clear.js, which renders and blends them.
(() => {
  const mood = (sky, sea, inks, more = {}) => ({
    sky, sea, inks, glow: sky[4], glowA: .3, bandA: .45, swell: sea[3], swellA: .13, foot: .86,
    disc: ['#fffbe8', '#ffd26a'], halo: '#ffd488', haloA: .6, core: '#ffeaa8', coreA: .6,
    ripple: '#ffeabc', rippleK: 2.1, path: '#fff0b0', pathK: 1, ...more,
  });
  const moods = {
    // Blue stays, but shares the picture with warm land and a golden horizon.
    warmblue: mood(['#357fb0', '#6fa9c0', '#bccdb0', '#f3d088', '#ffdf94'], ['#d8bf82', '#4d98a4', '#246c86', '#164c66'], ['#cba873', '#aa7f49', '#7d5a33', '#533b26']),
    terracotta: mood(['#3d8bae', '#7fb5b8', '#dccd9f', '#f8b87c', '#ffcb8e'], ['#d39a70', '#3f9196', '#1d6673', '#134857'], ['#df966b', '#c56d47', '#9b472b', '#6b2d1f']),
    desert: mood(['#428699', '#84ac9f', '#ead9a4', '#fbd08c', '#ffdc9c'], ['#e0c08c', '#7db5a4', '#46908a', '#2b6a70'], ['#e2c08a', '#cfa063', '#a97a45', '#7a5632']),
    coral: mood(['#2f939c', '#76bdb0', '#eecb9b', '#ffa67e', '#ffbf90'], ['#f4a17f', '#45aaa0', '#1a7c83', '#105765'], ['#ea977f', '#cc6b62', '#98454e', '#642c3c'], {disc: ['#fff8ea', '#ffc878']}),
    // Gold and green.
    goldnoon: mood(['#35838f', '#73b0a2', '#c9cc8c', '#f8ca66', '#ffd97c'], ['#dfb65c', '#4e9a88', '#226c70', '#154d56'], ['#b0ac6c', '#808a49', '#566735', '#344627']),
    olive: mood(['#4a8a90', '#86b299', '#cad28f', '#eed67e', '#f8e08e'], ['#bcbe70', '#5e9870', '#326f56', '#1e4c3e'], ['#abb06c', '#7d8d43', '#566a2c', '#36481e']),
    jade: mood(['#1f7f78', '#5dac90', '#b4d093', '#f3d579', '#ffe088'], ['#b0c47c', '#3a9f84', '#1a726a', '#0f5050'], ['#80b088', '#478b66', '#26674a', '#154836']),
    meadow: mood(['#2f8a92', '#6fb394', '#cbd97f', '#fae078', '#ffea8c'], ['#c2d678', '#53b083', '#26856f', '#145f58'], ['#aaca62', '#77aa3d', '#4b832d', '#2d5d24']),
    // The sky itself turns warm.
    apricot: mood(['#cc7a50', '#e69c68', '#f7c07c', '#ffd488', '#ffe09a'], ['#f3bd86', '#dd9a74', '#b57a6c', '#85596a'], ['#dfa07c', '#c07c62', '#965a54', '#693f49']),
    saffron: mood(['#bd7a22', '#dd9c36', '#f5c04c', '#ffd668', '#ffe284'], ['#f0c04e', '#cf9a40', '#a07434', '#6f5030'], ['#c48b3a', '#97642b', '#6a4521', '#432d1a']),
    peachteal: mood(['#c97556', '#e4946d', '#fac38e', '#ffd69c', '#ffe0a8'], ['#dcbd90', '#48a49a', '#1d797c', '#115662'], ['#8db09a', '#4f9086', '#2a6c6c', '#184c54']),
    mango: mood(['#cf6a4c', '#ec8f54', '#fcb85c', '#ffd26a', '#ffe082'], ['#f6b35c', '#dd8f62', '#4f8f8c', '#235f6c'], ['#d9884c', '#a86c4c', '#5f6257', '#2f4c50']),
    // Quieter, softer light.
    rose: mood(['#7d78a8', '#b98fac', '#eba89f', '#fdbd92', '#ffd29e'], ['#e5a192', '#a77990', '#6a5b80', '#404466'], ['#c98a98', '#9e657c', '#704662', '#482e4a']),
    lilac: mood(['#6d7db0', '#a49abf', '#e4b9ae', '#fcd092', '#ffde9c'], ['#e2b598', '#8f92ae', '#576b94', '#384b72'], ['#ae98b4', '#827098', '#5b4d77', '#3b3356']),
    autumn: mood(['#568d96', '#96b092', '#dcc57c', '#f7b058', '#ffc56c'], ['#d7964e', '#5f8f80', '#2f6a68', '#1d4a50'], ['#d88f40', '#bb6328', '#8a401a', '#582916']),
    amber: mood(['#ae7d3d', '#cba056', '#efcc82', '#fde09a', '#ffeaa8'], ['#e6c27a', '#8fa88a', '#567f78', '#365a5c'], ['#c9a468', '#a07a45', '#755632', '#4f3a26']),
  };
  for (const [name, state] of Object.entries(moods)) TidesClear.define(name, state);
  window.TidesMoods = Object.keys(moods);
})();
