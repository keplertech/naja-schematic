#pragma once

#include <string>
#include <vector>

// The browser's file picker, for the viewer built with naja
// (NAJA_SCHEMATIC_WASM_NAJA): the files the user picks are copied into the
// module's in-memory file system, where naja reads them by path.
//
// Unlike NativeFileDialog, picking is asynchronous: pick() opens the
// browser's dialog and returns at once; the files arrive in a later frame,
// taken with take() under the same `target` (the caller's name for where
// they go, e.g. one dialog's Browse button).
namespace BrowserFiles {

  // Open the browser's multi-file picker, filtered to `extensions` (e.g.
  // {"v", "sv"}; empty: any file).
  void pick(const std::string& target, const std::vector<std::string>& extensions = {});

  // The paths of the files picked for `target` since the last call, in the
  // order picked; empty if none (yet, or the dialog was dismissed).
  std::vector<std::string> take(const std::string& target);

  // Called by the page once a pick's files are written: `paths` holds one
  // path per line. Not for C++ callers.
  void deliver(const std::string& target, const std::string& paths);

} // namespace BrowserFiles
