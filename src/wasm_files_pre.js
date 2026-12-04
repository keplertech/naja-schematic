// Prepended to the WASM viewer built with naja (NAJA_SCHEMATIC_WASM_NAJA).
// Module.najaFiles maps a path in the module's in-memory file system to the
// URL to fetch it from, e.g. {"/design/top.v": "data/top.v"}: every file is
// fetched and written there before main() runs, so the design the page names
// in Module.najaDesign can be loaded by path. A file that fails to download
// is reported, and main() runs anyway (the load then logs what's missing).
Module['preRun'] = [].concat(Module['preRun'] || [], function () {
  var files = Module['najaFiles'] || {};
  Object.keys(files).forEach(function (path) {
    var dependency = 'najaFile:' + path;
    addRunDependency(dependency);
    fetch(files[path])
      .then(function (response) {
        if (!response.ok) throw new Error('HTTP ' + response.status);
        return response.arrayBuffer();
      })
      .then(function (buffer) {
        var dir = path.substring(0, path.lastIndexOf('/'));
        if (dir) FS.mkdirTree(dir);
        FS.writeFile(path, new Uint8Array(buffer));
      })
      .catch(function (error) {
        err('Could not fetch ' + files[path] + ' for ' + path + ': ' + error);
      })
      .finally(function () {
        removeRunDependency(dependency);
      });
  });
});
