#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#ifndef __EMSCRIPTEN__
#include <thread>
#endif

class LocalSNLProvider;

// Runs one design load (a LocalSNLProvider loader) on a worker thread, so
// the window keeps drawing -- the "Loading design" dialog in appFrame() --
// and records naja's progress for it. While it runs, the provider drops
// requests (LocalSNLProvider::setLoading()); nothing else may touch naja.
//
// In the browser (NAJA_SCHEMATIC_WASM_NAJA) there's no thread to load on: a
// page without cross-origin isolation has none. The load then runs on the
// main thread, from takeResult(), once the dialog has been drawn
// (kBrowserFramesBeforeLoad): the page shows it, frozen, while naja works,
// and the load can't be cancelled.
class DesignLoader {
  public:
    // What naja last reported. `total` 0: the amount of work isn't known.
    struct Progress {
      std::string stage;     // naja's stage ("parse", "elaborate", ...)
      std::string detail;    // e.g. the file or design being read
      uint64_t    current {0};
      uint64_t    total   {0};
    };

    ~DesignLoader();

    // Start `load` (calls one of the provider's loaders, returns its
    // result) on a worker thread. False, doing nothing, if one is running.
    bool start(LocalSNLProvider& provider, std::string title,
               std::function<bool(LocalSNLProvider&)> load);
    // A load was started and not yet taken.
    bool active() const { return active_; }
    // Once the load is over: joins it, hands the provider back, and gives
    // whether it loaded. False (`ok` untouched) while it still runs. In the
    // browser, the call that runs it.
    bool takeResult(bool& ok);
    // Whether cancel() can stop a load: not in the browser, where the load
    // blocks the page until it's over.
    static constexpr bool kCanCancel =
#ifdef __EMSCRIPTEN__
      false;
#else
      true;
#endif
    // Browser: the frames takeResult() lets pass before it runs the load,
    // so the dialog is on screen first.
    static constexpr int kBrowserFramesBeforeLoad = 2;

    // Ask naja to stop at its next progress report: the load then fails,
    // keeping the design loaded before.
    void cancel() { cancelled_ = true; }
    bool cancelling() const { return cancelled_; }

    const std::string& title() const { return title_; }
    Progress progress() const;
    double elapsedSeconds() const;

    // How a stage reads in the dialog ("parse" -> "Parsing").
    static std::string stageLabel(const std::string& stage);

  private:
    // The load itself, with its errors logged; sets ok_ and done_.
    void run(const std::function<bool(LocalSNLProvider&)>& load);

    LocalSNLProvider*  provider_ {nullptr};
    bool               active_ {false};
#ifdef __EMSCRIPTEN__
    std::function<bool(LocalSNLProvider&)> load_;
    int                framesWaited_ {0};
#else
    std::thread        thread_;
#endif
    std::atomic<bool>  done_ {false};
    std::atomic<bool>  ok_ {false};
    std::atomic<bool>  cancelled_ {false};
    std::string        title_;
    std::chrono::steady_clock::time_point started_;
    mutable std::mutex mutex_;
    Progress           progress_;
};
