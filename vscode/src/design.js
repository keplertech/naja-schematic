// What to load, as `naja-schematic` command-line arguments. No `vscode`
// here: test/design.test.js runs it alone.
"use strict";

const path = require("path");
const { isRtlFile } = require("./verilog");

// ".v.gz" is a ".v": naja reads a compressed file as it is.
const extension = (file) => path.extname(file.replace(/\.gz$/i, "")).toLowerCase();

/** `value` as an absolute path: `${workspaceFolder}` replaced, else relative to `folder`. */
function resolvePath(value, folder) {
  return path.resolve(folder, value.replaceAll("${workspaceFolder}", folder));
}

/**
 * The arguments loading `files` (absolute paths) with `settings` (the
 * najaSchematic.* ones, by their last name). Throws an Error to show the
 * user when they aren't one design.
 */
function designArguments(files, settings, folder) {
  if (!files.length) throw new Error("No design file given.");
  const of = (...extensions) => files.filter((f) => extensions.includes(extension(f)));
  const verilog = of(".v"), systemVerilog = of(".sv"), vhdl = of(".vhd", ".vhdl"), lists = of(".f");
  const other = files.filter((f) => ![".v", ".sv", ".vhd", ".vhdl", ".f"].includes(extension(f)));
  if (other.length) throw new Error(`Not a design file: ${other[0]}`);
  if (lists.length > 1) throw new Error("Only one .f file list can be loaded.");
  if (vhdl.length && vhdl.length < files.length)
    throw new Error("VHDL and Verilog files can't be loaded together.");

  const resolve = (value) => resolvePath(value, folder);
  const args = [];
  if (settings.liberty?.length) args.push("--liberty", ...settings.liberty.map(resolve));

  const isNetlist = !vhdl.length && !systemVerilog.length && !lists.length &&
    (settings.verilog === "netlist" ||
     (settings.verilog !== "rtl" && verilog.length === 1 && !isRtlFile(verilog[0])));
  if (isNetlist) {
    if (verilog.length > 1) throw new Error("Only one gate-level Verilog netlist can be loaded.");
    args.push("--verilog", verilog[0]);
    if (settings.yosysSrc) args.push("--yosys-src");
  } else {
    if (vhdl.length) {
      args.push("--vhdl", ...vhdl);
      for (const generic of settings.generics ?? []) args.push(`--generic=${generic}`);
    } else {
      const sources = files.filter((f) => extension(f) !== ".f");
      if (sources.length) args.push("--systemverilog", ...sources);
      if (lists.length) args.push("--flist", lists[0]);
      for (const define of settings.defines ?? []) args.push(`--define=${define}`);
    }
    if (settings.top) args.push(`--top=${settings.top}`);
  }
  if (settings.allowUnknownDesigns) args.push("--allow-unknown-designs");
  for (const root of settings.sourceRoots ?? []) args.push("--source-root", resolve(root));
  return args.concat(settings.extraArgs ?? []);
}

module.exports = { designArguments, resolvePath };
