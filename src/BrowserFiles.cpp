#include "BrowserFiles.h"

#include <map>
#include <sstream>

#include <emscripten.h>

namespace {
std::map<std::string, std::vector<std::string>> g_picked;
}

// Each pick's files go into a directory of their own, /uploads/<n>/, under
// their own names: two picks of files with the same name don't overwrite
// each other, and a design's files picked together stay side by side. Once
// every file is written, the paths are handed to naja_browser_files_picked().
EM_JS(void, naja_browser_pick, (const char* target, const char* accept), {
  const targetText = UTF8ToString(target);
  const input = document.createElement('input');
  input.type = 'file';
  input.multiple = true;
  const acceptText = UTF8ToString(accept);
  if (acceptText) input.accept = acceptText;
  input.style.display = 'none';
  document.body.appendChild(input);
  input.addEventListener('change', async () => {
    const files = Array.from(input.files || []);
    input.remove();
    if (!files.length) return;
    Module.najaUploads = (Module.najaUploads || 0) + 1;
    const dir = '/uploads/' + Module.najaUploads;
    FS.mkdirTree(dir);
    const paths = [];
    for (const file of files) {
      try {
        const path = dir + '/' + file.name;
        FS.writeFile(path, new Uint8Array(await file.arrayBuffer()));
        paths.push(path);
      } catch (e) {
        err('Could not read ' + file.name + ': ' + e);
      }
    }
    const t = stringToNewUTF8(targetText);
    const p = stringToNewUTF8(paths.join('\n'));
    _naja_browser_files_picked(t, p);
    _free(t);
    _free(p);
  });
  input.addEventListener('cancel', () => input.remove());
  input.click();
});

EM_JS_DEPS(naja_browser_files, "$stringToNewUTF8,$UTF8ToString,free");

extern "C" EMSCRIPTEN_KEEPALIVE void naja_browser_files_picked(const char* target, const char* paths) {
  BrowserFiles::deliver(target, paths);
}

namespace BrowserFiles {

void pick(const std::string& target, const std::vector<std::string>& extensions) {
  std::string accept;
  for (const auto& e : extensions) {
    if (!accept.empty()) accept += ",";
    accept += "." + e;
  }
  naja_browser_pick(target.c_str(), accept.c_str());
}

std::vector<std::string> take(const std::string& target) {
  auto it = g_picked.find(target);
  if (it == g_picked.end()) return {};
  std::vector<std::string> out = std::move(it->second);
  g_picked.erase(it);
  return out;
}

void deliver(const std::string& target, const std::string& paths) {
  std::istringstream ss(paths);
  std::string line;
  auto& out = g_picked[target];
  while (std::getline(ss, line))
    if (!line.empty()) out.push_back(line);
}

} // namespace BrowserFiles
