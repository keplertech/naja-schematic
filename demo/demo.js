// The demo's designs, and the one the viewer page loads: viewer.html?design=<id>
// names it, and this script, run before the viewer's, tells the viewer which
// files to fetch (Module.najaFiles) and how to load them (Module.najaDesign).
// The viewer reads gzip-compressed files as they are.
var NAJA_DEMO_DESIGNS = {
  tinyrocket: {
    title: 'tinyRocket',
    summary: 'A small RISC-V core: the Rocket core tile with its caches, ' +
             'about 20,000 cells.',
    verilog: 'designs/tinyrocket.v.gz',
    liberty: 'designs/sky130_fd_sc_hd__tt_025C_1v80.lib.gz'
  },
  black_parrot: {
    title: 'BlackParrot',
    summary: 'A 64-bit RISC-V core with its caches and coherence logic, ' +
             'about 147,000 cells.',
    verilog: 'designs/black_parrot.v.gz',
    liberty: 'designs/sky130_fd_sc_hd__tt_025C_1v80.lib.gz'
  }
};

(function () {
  if (typeof Module === 'undefined') return; // the landing page
  var id = new URLSearchParams(window.location.search).get('design') || 'tinyrocket';
  var design = NAJA_DEMO_DESIGNS[id];
  if (!design) {
    console.error('Unknown demo design "' + id + '"');
    return;
  }
  document.title = design.title + ' - naja-schematic';
  // Each file goes in the module's file system under its own name.
  var fsPath = function (url) { return '/demo/' + url.substring(url.lastIndexOf('/') + 1); };
  Module.najaFiles = {};
  Module.najaFiles[fsPath(design.verilog)] = design.verilog;
  Module.najaFiles[fsPath(design.liberty)] = design.liberty;
  Module.najaDesign = {
    verilog: [fsPath(design.verilog)],
    liberty: [fsPath(design.liberty)]
  };
})();
