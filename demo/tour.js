// The viewer page's guided tour: a card over the schematic, one step at a
// time, saying what to look at and what to try. It only explains: the
// viewer is a canvas, so the card can't point at what's drawn, and the
// reader does each step with the mouse.
//
// It opens by itself on a first visit, once the design is drawn (the
// footer's Tour button reopens it; ?tour=1 forces it). On a device with no
// mouse the viewer can't be used (wheel zoom, right-click menus), so the
// page says so instead and points at the video, and the viewer's wasm (the
// bulk of the download) is only fetched if the reader goes on anyway. Run
// after demo.js, before the viewer's script.
(function () {
  if (typeof Module === 'undefined' || typeof NAJA_DEMO_DESIGNS === 'undefined') return;
  var params = new URLSearchParams(window.location.search);
  var id = params.get('design') || 'tinyrocket';
  var design = NAJA_DEMO_DESIGNS[id];
  if (!design) return;
  if (window.parent !== window && window.parent.najaViewerStarting) return;  // the waveform page
  var SEEN_KEY = 'naja-schematic-tour-seen';

  // The RTL's language, or null for a gate-level netlist.
  var rtl = design.systemverilog ? 'SystemVerilog' : design.vhdl ? 'VHDL' : null;
  var steps = [
    {
      title: 'Welcome to ' + design.title,
      text: (rtl ? 'naja elaborated this ' + rtl : 'naja read this netlist') +
            ' in your browser: nothing leaves this page. ' +
            'On screen: ' + design.shown + '. ' +
            'Left, the design hierarchy and the selected instance\'s signals; ' +
            'right, the schematic, with tabs under it.'
    },
    {
      title: 'Move around',
      text: 'Wheel to zoom about the cursor, right- or middle-drag to pan. ' +
            'With the mouse over the schematic, press 0 to fit it all.'
    },
    {
      title: 'Read the drawing',
      text: 'The translucent frames are the modules the logic sits in. ' +
            (rtl ? 'Boxes are what the RTL elaborates to: word-level operators, ' +
                   'multiplexers and flip-flops.'
                 : 'Gates are drawn from what their cell library says they ' +
                   'compute: and, or, mux, flip-flop.') +
            ' A dashed wire leads to a stacked box gathering many sinks: ' +
            'click it to spread them.'
    },
    {
      title: 'Follow a net',
      text: 'A hollow circle at the end of a pin means its net isn\'t drawn ' +
            'yet. Click it: the net is added, and the pin stays under your ' +
            'cursor. Hover a pin to see what a click will do.'
    },
    {
      title: 'Trace to the driver',
      text: 'Right-click a pin, Trace to Driver: its whole combinational ' +
            'fan-in cone, back to flip-flops and inputs, in a color of its ' +
            'own. Wires two traces share are striped. The Traces tab under ' +
            'the schematic hides, recolors or removes each one.',
      top: true
    },
    {
      title: 'Open a module',
      text: 'Click the + on a box to draw its contents in place; the - on ' +
            'its frame closes it. Click a box to select it: the tree opens ' +
            'to it, and the list under the tree shows its pins and nets ' +
            '(right-click one there to draw or trace it).'
    },
    {
      title: 'Where is it written?',
      text: 'Right-click a box, Show Sources: the Source tab opens ' +
            (rtl ? 'the ' + rtl + ' line it was elaborated from.'
                 : 'the netlist line that declares it.') +
            ' Show Properties lists its details in the Properties tab.',
      top: true
    },
    {
      title: 'Your turn',
      text: 'Ctrl K clears the schematic, to start from a pin of your own. ' +
            'Help > Keyboard Shortcuts lists every control. The Tour button ' +
            'at the bottom right brings this back.',
      // An optional link, drawn after the text.
      link: {href: 'https://github.com/keplertech/naja-schematic',
             before: 'The source, the desktop app and the Python package ' +
                     '(pip install naja-schematic) are on ',
             text: 'GitHub', after: '.'}
    }
  ];

  var touchOnly = window.matchMedia && window.matchMedia('(hover: none) and (pointer: coarse)').matches;

  // On a touch-only device, hold the viewer back until "Try anyway":
  // Emscripten calls this instead of fetching the wasm itself.
  var startViewer = null;
  if (touchOnly) {
    Module.instantiateWasm = function (imports, receive) {
      startViewer = function () {
        var fetched = fetch('naja-schematic.wasm', {credentials: 'same-origin'});
        WebAssembly.instantiateStreaming(fetched, imports).then(function (result) {
          receive(result.instance, result.module);
        }, function (error) {
          console.error('naja-schematic.wasm: ' + error);
        });
      };
      return {}; // instantiated later
    };
  }

  function seen() {
    try { return window.localStorage.getItem(SEEN_KEY) === '1'; } catch (e) { return false; }
  }
  function markSeen() {
    try { window.localStorage.setItem(SEEN_KEY, '1'); } catch (e) { /* private mode */ }
  }

  function addStyle() {
    var style = document.createElement('style');
    style.textContent =
      '#naja-tour { position: absolute; right: 16px; bottom: 16px; z-index: 10; width: 340px; ' +
      '  max-width: calc(100% - 32px); box-sizing: border-box; padding: 14px 16px 12px; ' +
      '  background: #1f2430; color: #e6e6e6; border: 1px solid #4a5570; border-radius: 8px; ' +
      '  box-shadow: 0 6px 24px rgba(0, 0, 0, .5); font: 14px/1.45 system-ui, sans-serif; }' +
      '#naja-tour.top { top: 40px; bottom: auto; }' +
      '#naja-tour h3 { margin: 0 24px 6px 0; font-size: 15px; color: #8cb4ff; }' +
      '#naja-tour p { margin: 0 0 12px; }' +
      '#naja-tour a { color: #8cb4ff; }' +
      '#naja-tour .row { display: flex; align-items: center; gap: 8px; }' +
      '#naja-tour .count { flex: 1; color: #8a93a6; font-size: 12px; }' +
      '#naja-tour button { font: inherit; font-size: 13px; padding: 3px 12px; border-radius: 4px; ' +
      '  border: 1px solid #4a5570; background: #2a3142; color: #e6e6e6; cursor: pointer; }' +
      '#naja-tour button.primary { background: #2f6fde; border-color: #2f6fde; color: #fff; }' +
      '#naja-tour button.close { position: absolute; top: 8px; right: 8px; padding: 0 6px; ' +
      '  border: 0; background: none; color: #8a93a6; font-size: 18px; line-height: 1; }' +
      'html.naja-touch #canvas-wrap { min-width: 0; min-height: 0; }' +
      'html.naja-touch #footer, html.naja-touch #loading { display: none !important; }' +
      '#naja-touch { position: fixed; inset: 0; z-index: 20; display: flex; align-items: center; ' +
      '  justify-content: center; padding: 24px; background: rgba(10, 12, 18, .92); ' +
      '  font: 16px/1.5 system-ui, sans-serif; color: #e6e6e6; text-align: center; }' +
      '#naja-touch div { max-width: 420px; }' +
      '#naja-touch a { color: #8cb4ff; }' +
      '#naja-touch button { font: inherit; margin-top: 12px; padding: 6px 16px; border-radius: 4px; ' +
      '  border: 1px solid #4a5570; background: #2a3142; color: #e6e6e6; }';
    document.head.appendChild(style);
  }

  function button(label, className, onClick) {
    var b = document.createElement('button');
    b.type = 'button';
    b.textContent = label;
    if (className) b.className = className;
    b.addEventListener('click', onClick);
    return b;
  }

  var card = null;
  var index = 0;

  function close() {
    if (card) card.remove();
    card = null;
    markSeen();
  }

  function show(i) {
    index = i;
    var wrap = document.getElementById('canvas-wrap');
    if (!wrap) return;
    if (!card) {
      card = document.createElement('div');
      card.id = 'naja-tour';
      card.setAttribute('role', 'dialog');
      card.setAttribute('aria-label', 'Tour');
      // The canvas must not see the card's clicks or wheel.
      ['mousedown', 'wheel', 'contextmenu'].forEach(function (type) {
        card.addEventListener(type, function (e) { e.stopPropagation(); });
      });
      wrap.appendChild(card);
    }
    var step = steps[index];
    card.className = step.top ? 'top' : '';
    card.replaceChildren();
    card.appendChild(button('×', 'close', close));
    var title = document.createElement('h3');
    title.textContent = step.title;
    var text = document.createElement('p');
    text.textContent = step.text;
    if (step.link) {
      var more = document.createElement('p');
      more.appendChild(document.createTextNode(step.link.before));
      var a = document.createElement('a');
      a.href = step.link.href;
      a.target = '_blank';
      a.rel = 'noopener';
      a.textContent = step.link.text;
      more.appendChild(a);
      more.appendChild(document.createTextNode(step.link.after));
      text = [text, more];
    }
    var row = document.createElement('div');
    row.className = 'row';
    var count = document.createElement('span');
    count.className = 'count';
    count.textContent = (index + 1) + ' / ' + steps.length;
    row.appendChild(count);
    if (index > 0) row.appendChild(button('Back', '', function () { show(index - 1); }));
    var last = index === steps.length - 1;
    row.appendChild(button(last ? 'Done' : 'Next', 'primary', function () {
      if (last) close(); else show(index + 1);
    }));
    card.appendChild(title);
    [].concat(text).forEach(function (p) { card.appendChild(p); });
    card.appendChild(row);
  }

  function addTourButton() {
    var footer = document.getElementById('footer');
    if (!footer) return;
    var b = document.createElement('input');
    b.type = 'button';
    b.value = 'Tour';
    b.style.marginRight = '6px';
    b.addEventListener('click', function () { show(0); });
    footer.insertBefore(b, footer.querySelector('input[type=button]'));
  }

  // Once the loading overlay is gone the design is drawn: the viewer loads
  // it before its first frame.
  function whenDrawn(callback) {
    var timer = setInterval(function () {
      var loading = document.getElementById('loading');
      if (loading && !loading.hidden) return;
      clearInterval(timer);
      setTimeout(callback, 800);
    }, 250);
  }

  function showTouchNotice() {
    var wrap = document.getElementById('canvas-wrap');
    if (!wrap) return;
    // The viewer's page has no viewport tag and a desktop's minimum width:
    // a phone would draw this zoomed out, too small to read. Both only
    // while the notice is up.
    var viewport = document.createElement('meta');
    viewport.name = 'viewport';
    viewport.content = 'width=device-width, initial-scale=1';
    document.head.appendChild(viewport);
    document.documentElement.classList.add('naja-touch');
    var notice = document.createElement('div');
    notice.id = 'naja-touch';
    var box = document.createElement('div');
    box.innerHTML =
      '<p>The viewer needs a mouse: wheel to zoom, right-click for its menus. ' +
      'On a phone or tablet it can\'t be used.</p>' +
      '<p><a href="./#video">Watch what it does</a> instead, or open this page ' +
      'on a computer.</p>';
    box.appendChild(button('Try anyway', '', function () {
      notice.remove();
      viewport.remove();
      document.documentElement.classList.remove('naja-touch');
      if (startViewer) startViewer();
    }));
    notice.appendChild(box);
    wrap.appendChild(notice);
  }

  function start() {
    addStyle();
    if (touchOnly) {
      showTouchNotice();
      return;
    }
    addTourButton();
    if (params.get('tour') === '1' || !seen()) whenDrawn(function () { if (!card) show(0); });
  }

  if (document.readyState === 'loading') {
    document.addEventListener('DOMContentLoaded', start);
  } else {
    start();
  }
})();
