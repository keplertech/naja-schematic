#include "DesignArguments.h"

#include <algorithm>

namespace {

std::string extension(const std::string& path) {
  const auto dot = path.rfind('.');
  return dot == std::string::npos ? std::string() : path.substr(dot + 1);
}

bool isVHDL(const std::string& path) {
  const std::string ext = extension(path);
  return ext == "vhd" || ext == "vhdl";
}

bool endsWith(const std::string& text, const std::string& end) {
  return text.size() >= end.size() && text.compare(text.size() - end.size(), end.size(), end) == 0;
}

bool isLiberty(const std::string& path) {
  return endsWith(path, ".lib") || endsWith(path, ".lib.gz");
}

bool isOption(const std::string& arg) { return arg.size() > 1 && arg[0] == '-'; }

}  // namespace

DesignArguments::Taken DesignArguments::take(const std::vector<std::string>& args,
                                             std::size_t& i, std::string& error) {
  const std::string arg = args[i];
  if (!isOption(arg)) {
    paths_.push_back(arg);
    return Taken::Yes;
  }
  if (arg == "--yosys-src") {
    yosysSrc = true;
    return Taken::Yes;
  }
  if (arg == "--allow-unknown-designs" || arg == "--allow_unknown_designs") {
    allowUnknown = true;
    return Taken::Yes;
  }
  if (arg.size() > 2 && arg.compare(0, 2, "-D") == 0) {  // -DNAME
    defines.push_back(arg.substr(2));
    return Taken::Yes;
  }

  const bool sv = arg == "--systemverilog" || arg == "--sv";
  const bool define = arg == "--define" || arg == "-D";
  const bool list = arg == "--flist" || arg == "-f";
  if (!sv && !define && !list && arg != "--generic" && arg != "--verilog" && arg != "--vhdl" && arg != "--liberty" &&
      arg != "--top")
    return Taken::No;
  if (i + 1 >= args.size() || isOption(args[i + 1])) {
    error = arg + " expects a value";
    return Taken::Error;
  }
  const std::string value = args[++i];
  if (define) {
    defines.push_back(value);
  } else if (arg == "--generic") {
    const auto eq = value.find('=');
    if (eq == std::string::npos || eq == 0) {
      error = "--generic expects NAME=VALUE, got " + value;
      return Taken::Error;
    }
    generics.push_back(value);
  } else if (list) {
    flist = value;
  } else if (arg == "--top") {
    top = value;
  } else if (arg == "--verilog") {
    verilog_ = {value};
  } else if (arg == "--liberty") {
    liberty.push_back(value);
    // Several after one flag, as the Python command takes them -- but only
    // Liberty files: a design may follow (--liberty cells.lib design.v).
    while (i + 1 < args.size() && !isOption(args[i + 1]) && isLiberty(args[i + 1]))
      liberty.push_back(args[++i]);
  } else {
    auto& files = sv ? systemVerilog_ : vhdl_;
    files.push_back(value);
    while (i + 1 < args.size() && !isOption(args[i + 1])) files.push_back(args[++i]);
  }
  return Taken::Yes;
}

bool DesignArguments::resolve(std::string& error) {
  const bool sv = !systemVerilog_.empty() || !flist.empty();
  if (int(!paths_.empty()) + int(!verilog_.empty()) + int(sv) + int(!vhdl_.empty()) > 1) {
    error = "name one design: a path, --verilog, --systemverilog and/or --flist, or --vhdl";
    return false;
  }
  if (!verilog_.empty()) {
    kind  = Kind::Verilog;
    files = verilog_;
  } else if (sv) {
    kind  = Kind::SystemVerilog;
    files = systemVerilog_;
  } else if (!vhdl_.empty()) {
    kind  = Kind::VHDL;
    files = vhdl_;
  } else if (!paths_.empty()) {
    files = paths_;
    const std::string ext = extension(files.front());
    kind = isVHDL(files.front()) ? Kind::VHDL
         : ext == "v"            ? Kind::Verilog
         : ext == "sv"           ? Kind::SystemVerilog
                                 : Kind::SNL;
    if (files.size() > 1 && !std::all_of(files.begin(), files.end(), isVHDL)) {
      error = "only VHDL designs take several plain paths (all .vhd/.vhdl); "
              "for SystemVerilog, use --systemverilog a.sv b.sv";
      return false;
    }
  }

  if (!top.empty() && kind != Kind::SystemVerilog && kind != Kind::VHDL)
    error = "--top only applies to SystemVerilog and VHDL designs";
  else if (!defines.empty() && kind != Kind::SystemVerilog)
    error = "--define only applies to SystemVerilog designs";
  else if (!generics.empty() && kind != Kind::VHDL)
    error = "--generic only applies to VHDL designs";
  else if (yosysSrc && (kind == Kind::SystemVerilog || kind == Kind::VHDL))
    error = "--yosys-src only applies to Verilog netlists";
  else if (allowUnknown && kind == Kind::SNL)
    error = "--allow-unknown-designs only applies to Verilog, SystemVerilog and VHDL designs";
  else
    return true;
  return false;
}
