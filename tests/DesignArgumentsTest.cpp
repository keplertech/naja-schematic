// The design a naja-schematic-standalone command line names, as plain paths
// or with the Python command's options.

#include "DesignArguments.h"

#include <gtest/gtest.h>

using Kind  = DesignArguments::Kind;
using Taken = DesignArguments::Taken;
using Strings = std::vector<std::string>;

namespace {

struct Parsed {
  DesignArguments design;
  Strings         others;  // not about the design
  std::string     error;
};

Parsed parse(const Strings& args) {
  Parsed p;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const Taken taken = p.design.take(args, i, p.error);
    if (taken == Taken::Error) return p;
    if (taken == Taken::No) p.others.push_back(args[i]);
  }
  p.design.resolve(p.error);
  return p;
}

}  // namespace

TEST(DesignArguments, PlainPathsGoByExtension) {
  EXPECT_EQ(parse({}).design.kind, Kind::None);
  EXPECT_EQ(parse({"d.v"}).design.kind, Kind::Verilog);
  EXPECT_EQ(parse({"d.sv", "--top", "t"}).design.kind, Kind::SystemVerilog);
  EXPECT_EQ(parse({"dir.d/snl"}).design.kind, Kind::SNL);
  const auto vhdl = parse({"a.vhd", "b.vhdl"});
  EXPECT_EQ(vhdl.design.kind, Kind::VHDL);
  EXPECT_EQ(vhdl.design.files, (Strings{"a.vhd", "b.vhdl"}));
  EXPECT_NE(parse({"a.sv", "b.sv"}).error, "");
}

TEST(DesignArguments, ThePythonCommandsOptions) {
  const auto sv = parse({"--sv", "a.sv", "b.sv", "--flist", "d.f", "--top", "t", "-D", "A", "-DB=1",
                         "--define", "C", "--allow_unknown_designs"});
  EXPECT_EQ(sv.error, "");
  EXPECT_EQ(sv.design.kind, Kind::SystemVerilog);
  EXPECT_EQ(sv.design.files, (Strings{"a.sv", "b.sv"}));
  EXPECT_EQ(sv.design.flist, "d.f");
  EXPECT_EQ(sv.design.top, "t");
  EXPECT_EQ(sv.design.defines, (Strings{"A", "B=1", "C"}));
  EXPECT_TRUE(sv.design.allowUnknown);

  const auto list = parse({"-f", "d.f"});
  EXPECT_EQ(list.design.kind, Kind::SystemVerilog);
  EXPECT_TRUE(list.design.files.empty());

  // Whatever the extension.
  const auto verilog = parse({"--verilog", "netlist.vg", "--liberty", "a.lib", "b.lib.gz", "--yosys-src"});
  EXPECT_EQ(verilog.error, "");
  EXPECT_EQ(verilog.design.kind, Kind::Verilog);
  EXPECT_EQ(verilog.design.files, (Strings{"netlist.vg"}));
  EXPECT_EQ(verilog.design.liberty, (Strings{"a.lib", "b.lib.gz"}));

  EXPECT_EQ(parse({"--vhdl", "a.vhd", "b.vhd"}).design.files, (Strings{"a.vhd", "b.vhd"}));
}

TEST(DesignArguments, LibertyFilesDontTakeTheDesignAfterThem) {
  const auto p = parse({"--liberty", "a.lib", "--liberty", "cells.txt", "d.v"});
  EXPECT_EQ(p.error, "");
  EXPECT_EQ(p.design.liberty, (Strings{"a.lib", "cells.txt"}));
  EXPECT_EQ(p.design.files, (Strings{"d.v"}));
}

TEST(DesignArguments, UnknownDesignsAreAllowedInVHDL) {
  const auto p = parse({"a.vhd", "--allow-unknown-designs"});
  EXPECT_EQ(p.error, "");
  EXPECT_TRUE(p.design.allowUnknown);
}

TEST(DesignArguments, GenericsOfAVHDLTop) {
  const auto p = parse({"--vhdl", "a.vhd", "--generic", "WIDTH=16", "--generic", "TITLE=a = b", "--generic", "TAG="});
  EXPECT_EQ(p.error, "");
  EXPECT_EQ(p.design.files, (Strings{"a.vhd"}));
  EXPECT_EQ(p.design.generics, (Strings{"WIDTH=16", "TITLE=a = b", "TAG="}));
}

TEST(DesignArguments, OtherOptionsAreLeft) {
  EXPECT_EQ(parse({"d.v", "--legend", "--trace"}).others, (Strings{"--legend", "--trace"}));
}

TEST(DesignArguments, WhatDoesntFitIsRefused) {
  for (const Strings& args : std::vector<Strings>{
         {"d.v", "--sv", "a.sv"}, {"--verilog", "d.v", "--vhdl", "a.vhd"},
         {"--top"}, {"--top", "--sv", "a.sv"}, {"--top", "t"}, {"d.v", "--top", "t"},
         {"d.v", "-D", "A"}, {"a.vhd", "-D", "A"}, {"d.sv", "--yosys-src"},
         {"snl", "--allow-unknown-designs"}, {"d.sv", "--generic", "N=1"}, {"d.v", "--generic", "N=1"},
         {"a.vhd", "--generic"}, {"a.vhd", "--generic", "N"}, {"a.vhd", "--generic", "=1"}})
    EXPECT_NE(parse(args).error, "") << ::testing::PrintToString(args);
}
