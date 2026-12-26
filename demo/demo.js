// The demo's designs, and the one the viewer page loads: viewer.html?design=<id>
// names it, and this script, run before the viewer's, tells the viewer which
// files to fetch (Module.najaFiles), how to load them and what to draw first
// (Module.najaDesign), and says in the page's footer what that is.
// The viewer reads gzip-compressed files as they are.
//
// verilog / systemverilog / vhdl / liberty: the files to load, by kind; with dir,
// relative to it, and files: any other file under dir to fetch (an RTL
// design's sources and headers, which its file list names), by subdirectory.
// top: the top module or entity, when the design's kind takes one
// (SystemVerilog, VHDL).
// trace: the pins whose fan-in cones are drawn at start, as the viewer's
// Trace to Driver draws them ({path: instance names, terminal, bit}).
// shown: what that first view is, said in the footer and the tour (tour.js);
// hint: a design's own suggestion, in the footer.
// kind: 'netlist' (read as it is) or 'rtl' (elaborated by naja's newer
// SystemVerilog/VHDL frontends), labeled on the landing page's card.
// waves: a design with a waveform page (waves/), which its card opens.
// source: where the design comes from, linked from its card ({url, label,
// what}); for a fetched design, its repository at the commit
// demo/designs.toml pins.
var NAJA_DEMO_DESIGNS = {
  tinyrocket: {
    title: 'tinyRocket',
    kind: 'netlist',
    // Synthesized from this RTL; the netlist itself is kept in this repository.
    source: {url: 'https://github.com/chipsalliance/rocket-chip',
             label: 'chipsalliance/rocket-chip', what: 'RTL synthesized from'},
    summary: 'A small RISC-V core: the Rocket core tile with its caches, ' +
             'about 20,000 cells.',
    verilog: ['designs/tinyrocket.v.gz'],
    liberty: ['designs/sky130_fd_sc_hd__tt_025C_1v80.lib.gz'],
    trace: [{path: ['dcache'], terminal: 'auto_out_a_ready'}],
    shown: 'the logic deciding when the data cache may send a memory request ' +
           '(dcache.auto_out_a_ready), traced back to its flip-flops ' +
           'across three modules'
  },
  ibex: {
    title: 'Ibex',
    kind: 'rtl',
    // The commit demo/designs.toml fetches it at (assemble_site.py checks).
    source: {url: 'https://github.com/lowRISC/ibex/tree/743aa1ac58a274d569e91814fc1b53e54ff804dd',
             label: 'lowRISC/ibex @ 743aa1a', what: 'Source'},
    summary: 'A 32-bit RISC-V core from lowRISC, as SystemVerilog RTL: ' +
             'naja elaborates it in your browser.',
    // Its RTL, by directory under designs/ibex/, and the file list that
    // names it (with the include directories and SYNTHESIS defined).
    dir: 'designs/ibex/',
    files: {
      '': ['ibex.f'],
      'rtl/': ['ibex_alu.sv', 'ibex_branch_predict.sv', 'ibex_cheriot_ex.sv',
        'ibex_cheriot_pkg.sv', 'ibex_compressed_decoder.sv', 'ibex_controller.sv',
        'ibex_core.sv', 'ibex_counter.sv', 'ibex_cs_registers.sv', 'ibex_csr.sv',
        'ibex_decoder.sv', 'ibex_dummy_instr.sv', 'ibex_ex_block.sv',
        'ibex_fetch_fifo.sv', 'ibex_icache.sv', 'ibex_id_stage.sv',
        'ibex_if_stage.sv', 'ibex_load_store_unit.sv', 'ibex_lockstep.sv',
        'ibex_multdiv_fast.sv', 'ibex_multdiv_slow.sv', 'ibex_pkg.sv', 'ibex_pmp.sv',
        'ibex_prefetch_buffer.sv', 'ibex_register_file_ff.sv',
        'ibex_register_file_fpga.sv', 'ibex_register_file_latch.sv', 'ibex_top.sv',
        'ibex_trvk.sv', 'ibex_wb_stage.sv'],
      'vendor/lowrisc_ip/dv/sv/dv_utils/': ['dv_fcov_macros.svh'],
      'vendor/lowrisc_ip/ip/prim/rtl/': ['prim_assert.sv',
        'prim_assert_dummy_macros.svh', 'prim_assert_sec_cm.svh',
        'prim_assert_standard_macros.svh', 'prim_assert_yosys_macros.svh',
        'prim_cipher_pkg.sv', 'prim_count.sv', 'prim_count_pkg.sv',
        'prim_fifo_assert.svh', 'prim_fifo_sync.sv', 'prim_fifo_sync_cnt.sv',
        'prim_flop_macros.sv', 'prim_lfsr.sv', 'prim_mubi_pkg.sv',
        'prim_onehot_check.sv', 'prim_prince.sv', 'prim_ram_1p_adv.sv',
        'prim_ram_1p_scr.sv', 'prim_secded_inv_28_22_dec.sv',
        'prim_secded_inv_28_22_enc.sv', 'prim_secded_inv_39_32_dec.sv',
        'prim_secded_inv_39_32_enc.sv', 'prim_secded_inv_64_57_dec.sv',
        'prim_secded_inv_64_57_enc.sv', 'prim_secded_pkg.sv', 'prim_subst_perm.sv',
        'prim_util_get_scramble_params.svh', 'prim_util_memload.svh',
        'prim_util_pkg.sv'],
      'vendor/lowrisc_ip/ip/prim_generic/rtl/': ['prim_and2.sv', 'prim_buf.sv',
        'prim_clock_gating.sv', 'prim_clock_mux2.sv', 'prim_flop.sv',
        'prim_ram_1p.sv', 'prim_ram_1p_pkg.sv'],
      'vendor/pulp_common_cells/rtl/': ['stream_fork.sv', 'stream_join_dynamic.sv']
    },
    systemverilog: ['ibex.f'],
    top: 'ibex_top',
    trace: [{terminal: 'core_sleep_o'}],
    shown: 'what wakes the core up: its sleep output (core_sleep_o) traced ' +
           'back through the pending-interrupt logic of the CSRs to the ' +
           'interrupt inputs and the interrupt-enable register',
    hint: 'Right-click a box and choose Show Sources to read its RTL.'
  },
  microwatt: {
    title: 'Microwatt',
    kind: 'rtl',
    source: {url: 'https://github.com/antonblanchard/microwatt/tree/0a93a0562b752b9b7fad30fad94106a0478bd6ef',
             label: 'antonblanchard/microwatt @ 0a93a05', what: 'Source'},
    summary: 'A 64-bit POWER core, as VHDL RTL: naja elaborates it in your ' +
             'browser, about 100,000 cells (allow 15 seconds or more).',
    dir: 'designs/microwatt/',
    // Its VHDL, every file the core entity needs (in any order).
    vhdl: [
      'decode_types.vhdl', 'utils.vhdl', 'common.vhdl', 'wishbone_types.vhdl',
      'fetch1.vhdl', 'plrufn.vhdl', 'cache_ram.vhdl', 'insn_helpers.vhdl',
      'predecode.vhdl', 'icache.vhdl', 'decode1.vhdl', 'helpers.vhdl',
      'control.vhdl', 'decode2.vhdl', 'register_file.vhdl', 'cr_file.vhdl',
      'crhelpers.vhdl', 'ppc_fx_insns.vhdl', 'rotator.vhdl', 'logical.vhdl',
      'countbits.vhdl', 'multiply.vhdl', 'multiply-32s.vhdl', 'divider.vhdl',
      'bitsort.vhdl', 'nonrandom.vhdl', 'pmu.vhdl', 'execute1.vhdl',
      'loadstore1.vhdl', 'mmu.vhdl', 'dcache.vhdl', 'writeback.vhdl',
      'core_debug.vhdl', 'fpu.vhdl', 'core.vhdl'],
    // The core entity, with its generics' defaults: no FPGA wrapper.
    top: 'core',
    trace: [{terminal: 'dmi_ack'}],
    shown: 'how the debug interface acknowledges a request: its ' +
           'acknowledge output (dmi_ack) traced back through the address ' +
           'decode of the debug module to the acknowledges of the ' +
           'register file, the execute and the load/store units',
    hint: 'Right-click a box and choose Show Sources to read its VHDL.'
  },
  cvfpu: {
    title: 'FPnew FMA',
    kind: 'rtl',
    source: {url: 'https://github.com/pulp-platform/cvfpu/tree/841b19b9fc0148ee7cbf91c295e801c6bf21a421',
             label: 'pulp-platform/cvfpu @ 841b19b', what: 'Source'},
    summary: 'The fused multiply-add unit of an open floating-point unit, ' +
             'single precision, as SystemVerilog RTL: a datapath of ' +
             'comparators, multiplexers, a multiplier, adders and shifters.',
    // Its RTL and the common cells it uses, at their place under designs/
    // (common_cells: https://github.com/pulp-platform/common_cells/tree/1281545696eb3fcba50ec5b4275993476a3c710e),
    // and the file list naming them.
    dir: 'designs/',
    files: {
      'cvfpu/src/': ['fpnew_pkg.sv', 'fpnew_classifier.sv', 'lfsr_sr.sv',
        'fpnew_rounding.sv', 'fpnew_fma.sv'],
      'common_cells/src/': ['cf_math_pkg.sv', 'lzc.sv'],
      'common_cells/include/common_cells/': ['registers.svh', 'assertions.svh']
    },
    systemverilog: ['cvfpu/cvfpu.f'],
    // The FMA unit alone, with its parameters' defaults: single precision,
    // no pipeline registers, so the whole unit is combinational.
    top: 'fpnew_fma',
    // Its operators are anonymous: the start pin is the 77-bit adder's
    // input A (term 0), by ids, bit 5.
    trace: [{id_path: [591], term_id: 0, bit: 5}],
    shown: 'how the product reaches the adder: one bit of the adder\'s ' +
           'input traced back through the 48-bit multiplier and the ' +
           'operand selection to the operand inputs, by way of the ' +
           'classifier that recognizes special values',
    hint: 'Right-click a box and choose Show Sources to read its RTL.'
  },
  cva6: {
    title: 'CVA6',
    kind: 'rtl',
    source: {url: 'https://github.com/openhwgroup/cva6/tree/bc70d82da186048a64b95060fb22f388895a2909',
             label: 'openhwgroup/cva6 @ bc70d82', what: 'Source'},
    summary: 'An application-class RISC-V core, in its 32-bit embedded ' +
             'configuration (cv32a60x), as SystemVerilog RTL: naja elaborates ' +
             'it in your browser, about 125,000 cells.',
    // Its RTL and the leading-zero counter it uses from common_cells, at
    // their place under designs/, and the file list naming them.
    dir: 'designs/',
    files: {
      'cva6/vendor/pulp-platform/common_cells/src/': ['cf_math_pkg.sv', 'popcount.sv', 'shift_reg.sv'],
      'cva6/vendor/pulp-platform/obi/src/': ['obi_pkg.sv'],
      'cva6/core/include/': ['ariane_pkg.sv', 'bp_types.svh', 'build_config_pkg.sv',
        'config_pkg.sv', 'cvxif_types.svh', 'riscv_pkg.sv', 'rvfi_types.svh',
        'utils_macros.svh', 'ypb_types.svh'],
      'cva6/config/target/cv32a60x/': ['rtl_cfg_pkg.sv'],
      'cva6/core/': ['alu.sv', 'alu_wrapper.sv', 'ariane_regfile_ff.sv', 'branch_unit.sv',
        'commit_stage.sv', 'compressed_decoder.sv', 'controller.sv',
        'csr_buffer.sv', 'csr_regfile.sv', 'cva6.sv', 'cva6_example_obi.sv',
        'cva6_pipeline.sv', 'cva6_rvfi_probes.sv', 'cva6_top.sv',
        'cvxif_compressed_if_driver.sv', 'cvxif_fu.sv',
        'cvxif_issue_register_commit_if_driver.sv', 'decoder.sv',
        'ex_stage.sv', 'id_stage.sv', 'instr_realign.sv',
        'issue_read_operands.sv', 'issue_stage.sv', 'load_store_unit.sv',
        'load_unit.sv', 'lsu_bypass.sv', 'mult.sv', 'multiplier.sv',
        'raw_checker.sv', 'scoreboard.sv', 'serdiv.sv', 'store_buffer.sv',
        'store_unit.sv'],
      'cva6/core/frontend/': ['bht.sv', 'frontend.sv', 'frontend_bp.sv', 'frontend_bp_tables.sv',
        'frontend_dispatch.sv', 'frontend_fetch_phys.sv', 'frontend_pcgen.sv',
        'frontend_predictor.sv', 'instr_queue.sv', 'instr_scan.sv', 'ras.sv'],
      'cva6/core/cache_subsystem/': ['cva6_obi_adapter_subsystem.sv'],
      'cva6/core/pmp/src/': ['pmp.sv', 'pmp_data_if.sv', 'pmp_fetch_check.sv'],
      'cva6/vendor/pulp-platform/obi/include/obi/': ['typedef.svh'],
      'common_cells/src/': ['lzc.sv'],
      'common_cells/include/common_cells/': ['assertions.svh']
    },
    systemverilog: ['cva6/cva6.f'],
    // The core and its bus adapter, configured: cva6 alone has no configuration.
    top: 'cva6_example_obi',
    trace: [{path: ['i_cva6_top', 'cva6_example_obi_i_cva6_top_gen_cva6_i_cva6',
      'i_cva6_pipeline'], terminal: 'icache_flush_o'}],
    shown: 'what makes the core flush its instruction cache (icache_flush_o): ' +
           'the request traced back from the controller through the commit ' +
           'stage to the scoreboard, the store buffer (are its stores done?) ' +
           'and a control register',
    hint: 'Right-click a box and choose Show Sources to read its RTL.'
  },
  opentitan: {
    title: 'OpenTitan AES',
    kind: 'rtl',
    source: {url: 'https://github.com/lowRISC/opentitan/tree/33741b2936d0e9f2f9b5394cabd9daf6dc861fe0',
             label: 'lowRISC/opentitan @ 33741b2', what: 'Source'},
    summary: 'The AES encryption engine of OpenTitan, an open-source ' +
             'security chip, as SystemVerilog RTL, hardened against ' +
             'side-channel attacks: about 100,000 cells.',
    dir: 'designs/opentitan/',
    files: {
      '': ['aes.f'],
      'hw/ip/aes/rtl/': ['aes.sv', 'aes_cipher_control.sv', 'aes_cipher_control_fsm.sv',
        'aes_cipher_control_fsm_n.sv', 'aes_cipher_control_fsm_p.sv',
        'aes_cipher_core.sv', 'aes_control.sv', 'aes_control_fsm.sv',
        'aes_control_fsm_n.sv', 'aes_control_fsm_p.sv', 'aes_core.sv',
        'aes_ctr.sv', 'aes_ctr_fsm.sv', 'aes_ctr_fsm_n.sv',
        'aes_ctr_fsm_p.sv', 'aes_ctrl_gcm_reg_shadowed.sv',
        'aes_ctrl_reg_shadowed.sv', 'aes_ghash.sv', 'aes_key_expand.sv',
        'aes_mix_columns.sv', 'aes_mix_single_column.sv', 'aes_pkg.sv',
        'aes_prng_clearing.sv', 'aes_prng_masking.sv', 'aes_reg_pkg.sv',
        'aes_reg_status.sv', 'aes_reg_top.sv', 'aes_sbox.sv',
        'aes_sbox_canright_pkg.sv', 'aes_sbox_dom.sv', 'aes_sel_buf_chk.sv',
        'aes_shift_rows.sv', 'aes_sub_bytes.sv'],
      'hw/ip/csrng/rtl/': ['csrng_pkg.sv', 'csrng_reg_pkg.sv'],
      'hw/ip/edn/rtl/': ['edn_pkg.sv'],
      'hw/ip/entropy_src/rtl/': ['entropy_src_pkg.sv'],
      'hw/ip/keymgr_dpe/rtl/': ['keymgr_dpe_pkg.sv', 'keymgr_dpe_reg_pkg.sv'],
      'hw/ip/lc_ctrl/rtl/': ['lc_ctrl_pkg.sv', 'lc_ctrl_reg_pkg.sv', 'lc_ctrl_state_pkg.sv'],
      'hw/ip/prim/rtl/': ['prim_alert_pkg.sv', 'prim_alert_sender.sv', 'prim_assert.sv',
        'prim_assert_dummy_macros.svh', 'prim_assert_sec_cm.svh',
        'prim_assert_standard_macros.svh', 'prim_assert_yosys_macros.svh',
        'prim_blanker.sv', 'prim_cipher_pkg.sv', 'prim_diff_decode.sv',
        'prim_flop_macros.sv', 'prim_gf_mult.sv', 'prim_lc_sync.sv',
        'prim_lfsr.sv', 'prim_mubi_pkg.sv', 'prim_onehot_check.sv',
        'prim_onehot_mux.sv', 'prim_reg_we_check.sv',
        'prim_sec_anchor_buf.sv', 'prim_sec_anchor_flop.sv',
        'prim_secded_inv_39_32_dec.sv', 'prim_secded_inv_39_32_enc.sv',
        'prim_secded_inv_64_57_dec.sv', 'prim_secded_inv_64_57_enc.sv',
        'prim_secded_pkg.sv', 'prim_sparse_fsm_flop.sv', 'prim_subreg.sv',
        'prim_subreg_arb.sv', 'prim_subreg_ext.sv', 'prim_subreg_pkg.sv',
        'prim_subreg_shadow.sv', 'prim_sync_reqack.sv',
        'prim_sync_reqack_data.sv', 'prim_trivium.sv', 'prim_trivium_pkg.sv',
        'prim_util_pkg.sv'],
      'hw/ip/prim_generic/rtl/': ['prim_and2.sv', 'prim_buf.sv', 'prim_flop.sv', 'prim_flop_2sync.sv',
        'prim_flop_en.sv'],
      'hw/ip/tlul/rtl/': ['tlul_adapter_reg.sv', 'tlul_cmd_intg_chk.sv',
        'tlul_data_integ_dec.sv', 'tlul_data_integ_enc.sv', 'tlul_err.sv',
        'tlul_pkg.sv', 'tlul_rsp_intg_gen.sv'],
      'hw/top_earlgrey/rtl/': ['top_pkg.sv']
    },
    systemverilog: ['aes.f'],
    top: 'aes',
    trace: [{path: ['u_aes_core', 'u_aes_cipher_core',
      'aes_u_aes_core_u_aes_cipher_core_gen_shares_shift_mix_0_u_aes_shift_rows'],
      terminal: 'data_o', bit: 0}],
    shown: 'one bit of the data being encrypted, as the byte substitution ' +
           '(S-box) computes it: traced back through the S-box to its ' +
           'registers, and through the choice between encryption and ' +
           'decryption to the control register',
    hint: 'Right-click a box and choose Show Sources to read its RTL.'
  },
  serv: {
    title: 'SERV',
    kind: 'rtl',
    source: {url: 'https://github.com/olofk/serv/tree/f200eb2ed7b69ac1c6b8eddd47654522aeee5ce8',
             label: 'olofk/serv @ f200eb2', what: 'Source'},
    summary: 'A bit-serial RISC-V core, among the smallest there are, with ' +
             'the waveforms of a program running on it: move the cursor and ' +
             'read every wire\'s value on the schematic.',
    dir: 'designs/serv/',
    files: {
      '': ['serv.f'],
      'rtl/': ['serv_alu.v', 'serv_aligner.v', 'serv_bufreg.v', 'serv_bufreg2.v',
        'serv_compdec.v', 'serv_csr.v', 'serv_ctrl.v', 'serv_decode.v',
        'serv_immdec.v', 'serv_mem_if.v', 'serv_rf_if.v', 'serv_rf_ram.v',
        'serv_rf_ram_if.v', 'serv_state.v', 'serv_top.v', 'serv_rf_top.v']
    },
    systemverilog: ['serv.f'],
    top: 'serv_rf_top',
    // No start trace: its top sheet is three boxes, all of them readable.
    shown: 'the whole core: the CPU, its register file\'s memory and the ' +
           'interface between them',
    hint: 'Click the + on cpu to open the core.',
    // The waveform page (waves/): the trace its testbench dumps
    // (designs/serv/hello_tb.v), the scopes down to the design in it, the
    // signals first shown, and where the cursor starts.
    waves: {
      title: 'SERV says "Hi": schematic and waveforms',
      vcd: 'hello.vcd.gz',
      scope: ['hello_tb', 'serv_rf_top'],
      unit: 'ns',
      signals: ['hello_tb.uart_tx', 'hello_tb.serv_rf_top.clk', 'hello_tb.serv_rf_top.i_rst',
        'hello_tb.serv_rf_top.o_ibus_cyc', 'hello_tb.serv_rf_top.o_ibus_adr',
        'hello_tb.serv_rf_top.i_ibus_rdt', 'hello_tb.serv_rf_top.o_dbus_cyc',
        'hello_tb.serv_rf_top.o_dbus_adr', 'hello_tb.serv_rf_top.o_dbus_dat',
        'hello_tb.serv_rf_top.wdata0', 'hello_tb.serv_rf_top.rdata'],
      markers: [{time: 4965, name: '"H" starts'}, {time: 36325, name: '"i" starts'}],
      range: [0, 68000],
      time: 4960
    }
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
  // Each file goes in the module's file system under /demo/, at its path
  // under designs/ (the file list names the RTL's files there).
  var fsPath = function (url) { return '/demo/' + url.substring('designs/'.length); };
  var urls = [];
  if (design.files) {
    Object.keys(design.files).forEach(function (sub) {
      design.files[sub].forEach(function (name) { urls.push(design.dir + sub + name); });
    });
  }
  var sources = function (key) {
    return (design[key] || []).map(function (url) { return fsPath((design.dir || '') + url); });
  };
  Module.najaFiles = {};
  urls.concat(['verilog', 'systemverilog', 'vhdl', 'liberty'].reduce(function (all, key) {
    return all.concat((design[key] || []).map(function (url) { return (design.dir || '') + url; }));
  }, [])).forEach(function (url) { Module.najaFiles[fsPath(url)] = url; });
  Module.najaDesign = {};
  ['verilog', 'systemverilog', 'vhdl', 'liberty'].forEach(function (key) {
    if (design[key]) Module.najaDesign[key] = sources(key);
  });
  if (design.top) Module.najaDesign.top = design.top;
  if (design.trace) Module.najaDesign.trace = design.trace;
  // Room for the drawing: the tabs under it start small.
  Module.najaLayout = {schematic_share: 0.8};
  // In the waveform page (waves/), which drives it: the schematic alone.
  var host = window.parent !== window && window.parent.najaViewerStarting;
  if (host) {
    Module.najaLayout = {schematic_share: 0.96, left_width: 0};
    var style = document.createElement('style');
    style.textContent = '#canvas-wrap { min-width: 0 !important; min-height: 0 !important; } #footer { display: none; }';
    document.head.appendChild(style);
    host(Module);
    return;
  }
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
  var repo = document.createElement('a');
  repo.href = 'https://github.com/keplertech/naja-schematic';
  repo.textContent = '\u2605 GitHub';
  repo.target = '_blank';
  repo.rel = 'noopener';
  repo.style.cssText = 'color: #8cb4ff; margin-right: 14px;';
  caption.appendChild(repo);
  var text = design.shown ? 'Shown: ' + design.shown + '. ' : '';
  if (design.hint) text += design.hint + ' ';
  text += 'Click a hollow pin to follow its net; right-click a pin for ' +
          'Trace to Driver; wheel to zoom, right-drag to pan.';
  caption.appendChild(document.createTextNode(text));
  footer.insertBefore(caption, footer.firstChild);
}
