#pragma once

// The design a naja-schematic-standalone command line names: the arguments
// saying what to load and how, no naja and no window here. A design is
// either plain paths, loaded by extension (.v, .sv, .vhd/.vhdl, else a
// naja-if directory), or named with the options of the Python package's
// naja-schematic command (add_design_arguments() in
// python/naja_schematic/server.py), so one command line serves both.

#include <cstddef>
#include <string>
#include <vector>

struct DesignArguments {
  enum class Kind { None, Verilog, SystemVerilog, VHDL, SNL };
  enum class Taken { No, Yes, Error };

  // Filled by resolve().
  Kind                     kind = Kind::None;
  std::vector<std::string> files;    // the design's (none for a file list alone)
  std::string              flist;    // SystemVerilog: a slang command file

  std::vector<std::string> liberty;
  std::vector<std::string> defines;  // NAME or NAME=VALUE
  std::vector<std::string> generics; // NAME=VALUE, the VHDL top entity's
  std::string              top;
  bool                     yosysSrc     = false;
  bool                     allowUnknown = false;

  // Takes args[i], and the values after it, if it's about the design,
  // leaving `i` on the last one taken. Error: `error` says why.
  Taken take(const std::vector<std::string>& args, std::size_t& i, std::string& error);

  // Once all are taken: which design it is. False, with `error`, for more
  // than one or an option that doesn't apply to it.
  bool resolve(std::string& error);

private:
  std::vector<std::string> paths_, verilog_, systemVerilog_, vhdl_;
};
