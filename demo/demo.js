// The demo's designs, and the one the viewer page loads: viewer.html?design=<id>
// names it, and this script, run before the viewer's, tells the viewer which
// files to fetch (Module.najaFiles), how to load them and what to draw first
// (Module.najaDesign), and says in the page's footer what that is.
// The viewer reads gzip-compressed files as they are.
//
// trace: the pins whose fan-in cones are drawn at start, as the viewer's
// Trace to Driver draws them ({path: instance names, terminal, bit}).
var NAJA_DEMO_DESIGNS = {
  tinyrocket: {
    title: 'tinyRocket',
    summary: 'A small RISC-V core: the Rocket core tile with its caches, ' +
             'about 20,000 cells.',
    verilog: 'designs/tinyrocket.v.gz',
    liberty: 'designs/sky130_fd_sc_hd__tt_025C_1v80.lib.gz',
    trace: [{path: ['dcache'], terminal: 'auto_out_a_ready'}],
    shown: 'the logic deciding when the data cache may send a memory request ' +
           '(dcache.auto_out_a_ready), traced back to its flip-flops ' +
           'across three modules'
  },
  black_parrot: {
    title: 'BlackParrot',
    summary: 'A 64-bit RISC-V core with its caches and coherence logic, ' +
             'about 147,000 cells.',
    verilog: 'designs/black_parrot.v.gz',
    liberty: 'designs/sky130_fd_sc_hd__tt_025C_1v80.lib.gz',
    trace: [{path: ['multi_top', 'me', 'genblk1_0__bp_cce_top', 'bp_cce', 'directory'],
             terminal: 'pending_v_o'}],
    shown: 'the coherence directory\'s pending flag (directory.pending_v_o), ' +
           'traced back through the instruction decoder to the coherence ' +
           'engine\'s microcode memory'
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
  if (design.trace) Module.najaDesign.trace = design.trace;
  // Room for the drawing: the tabs under it start small.
  Module.najaLayout = {schematic_share: 0.8};
  showCaption(design);
})();

// What the viewer shows first and what to try, left of the footer's button.
function showCaption(design) {
  var footer = document.getElementById('footer');
  if (!footer) return;
  footer.style.cssText = 'display: flex; align-items: center; gap: 12px;';
  var caption = document.createElement('span');
  caption.style.cssText = 'flex: 1; text-align: left; color: #bbb;';
  var back = document.createElement('a');
  back.href = './';
  back.textContent = '\u2190 Designs';
  back.style.cssText = 'color: #8cb4ff; margin-right: 14px;';
  caption.appendChild(back);
  var text = design.shown ? 'Shown: ' + design.shown + '. ' : '';
  text += 'Click a hollow pin to follow its net; right-click a pin for ' +
          'Trace to Driver; wheel to zoom, right-drag to pan.';
  caption.appendChild(document.createTextNode(text));
  footer.insertBefore(caption, footer.firstChild);
}
