#include "DesignLoader.h"

#include "Console.h"
#include "LocalSNLProvider.h"

DesignLoader::~DesignLoader() {
#ifndef __EMSCRIPTEN__
  // Quitting during a load: stop it rather than wait for it.
  if (thread_.joinable()) {
    cancelled_ = true;
    thread_.join();
  }
#endif
}

void DesignLoader::run(const std::function<bool(LocalSNLProvider&)>& load) {
  bool ok = false;
  try {
    ok = load(*provider_);
  } catch (const std::exception& e) {
    // The provider's loaders catch their own errors: not one of them.
    Console::Error(title_ + " failed: " + e.what());
  } catch (...) {
    Console::Error(title_ + " failed");
  }
  ok_ = ok;
  done_ = true;
}

bool DesignLoader::start(LocalSNLProvider& provider, std::string title,
                         std::function<bool(LocalSNLProvider&)> load) {
  if (active_) return false;
  provider_ = &provider;
  title_ = std::move(title);
  done_ = false;
  ok_ = false;
  cancelled_ = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    progress_ = {};
  }
  started_ = std::chrono::steady_clock::now();

  provider.takeDroppedRequests();
  provider.setLoading(true);
  provider.setProgressCallback([this](const naja::NajaProgress& p) {
    std::lock_guard<std::mutex> lock(mutex_);
    progress_.stage.assign(p.stage);
    progress_.detail.assign(p.detail);
    progress_.current = p.current;
    progress_.total   = p.total;
    return !cancelled_.load();
  });
  active_ = true;
#ifdef __EMSCRIPTEN__
  load_ = std::move(load);
  framesWaited_ = 0;
#else
  thread_ = std::thread([this, load = std::move(load)] { run(load); });
#endif
  return true;
}

bool DesignLoader::takeResult(bool& ok) {
  if (!active_) return false;
#ifdef __EMSCRIPTEN__
  if (!done_) {
    if (framesWaited_++ < kBrowserFramesBeforeLoad) return false;
    run(load_);
    load_ = nullptr;
  }
#else
  if (!done_) return false;
  thread_.join();
#endif
  active_ = false;
  provider_->setProgressCallback({});
  provider_->setLoading(false);
  ok = ok_;
  return true;
}

DesignLoader::Progress DesignLoader::progress() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return progress_;
}

double DesignLoader::elapsedSeconds() const {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - started_).count();
}

std::string DesignLoader::stageLabel(const std::string& stage) {
  if (stage.empty())          return "Starting";
  if (stage == "parse")       return "Parsing";
  if (stage == "first_pass")  return "Reading modules";
  if (stage == "second_pass") return "Building the netlist";
  if (stage == "elaborate")   return "Elaborating";
  if (stage == "construct")   return "Building the netlist";
  if (stage == "liberty")     return "Reading Liberty";
  if (stage == "done")        return "Finishing";
  return stage;
}
