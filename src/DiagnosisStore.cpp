#include "DiagnosisStore.h"

#include <map>
#include <tuple>
#include <utility>

namespace {
// Diagnosis UI is temporarily hidden (tree/schematic tinting, tooltips, and
// the Diagnostics tab/menu items in AppLogic.cpp) without removing the
// underlying data/plumbing. Flip to false to re-enable.
constexpr bool kDiagnosisUIHidden = true;

using Items = std::vector<const DiagnosisItem*>;
using IdPath = std::vector<unsigned>;
using NamePath = std::vector<std::string>;

std::vector<DiagnosisItem> g_items;
// Items that give an id_path are indexed by it; the others by their name
// path. A query (an InstancePath, which has both) checks the two.
std::map<IdPath, Items>   g_instanceById;
std::map<NamePath, Items> g_instanceByName;
// (containing instance, terminal) -> items.
std::map<std::tuple<IdPath, std::string>, Items>   g_netById;
std::map<std::tuple<NamePath, std::string>, Items> g_netByName;
// (containing instance, term id) -> items naming their pin by term id.
std::map<std::tuple<IdPath, unsigned>, Items>   g_termById;
std::map<std::tuple<NamePath, unsigned>, Items> g_termByName;

// A name path with an anonymous (empty) segment matches every anonymous
// sibling there, so it can't identify anything: such an item needs an
// id_path to be shown on an instance.
bool isAmbiguous(const NamePath& path) {
  for (const auto& name : path)
    if (name.empty()) return true;
  return false;
}

void rebuildIndex() {
  g_instanceById.clear();
  g_instanceByName.clear();
  g_netById.clear();
  g_netByName.clear();
  g_termById.clear();
  g_termByName.clear();
  for (const auto& item : g_items) {
    const bool isInstance = item.kind == DiagnosisKind::Instance;
    if (!isInstance && item.termId) {
      // A pin by term id: matched by id only, never by its name.
      if (item.idPath)                g_termById[{*item.idPath, *item.termId}].push_back(&item);
      else if (!isAmbiguous(item.path)) g_termByName[{item.path, *item.termId}].push_back(&item);
      continue;
    }
    if (item.idPath) {
      if (isInstance) g_instanceById[*item.idPath].push_back(&item);
      else            g_netById[{*item.idPath, item.terminal}].push_back(&item);
    } else if (!isAmbiguous(item.path)) {
      if (isInstance) g_instanceByName[item.path].push_back(&item);
      else            g_netByName[{item.path, item.terminal}].push_back(&item);
    }
  }
}

template <typename Map, typename Key>
void appendFound(Items& out, const Map& index, const Key& key) {
  auto it = index.find(key);
  if (it != index.end()) out.insert(out.end(), it->second.begin(), it->second.end());
}

DiagnosisSeverity worstOf(const std::vector<const DiagnosisItem*>& items) {
  DiagnosisSeverity worst = DiagnosisSeverity::Info;
  for (const auto* item : items) {
    if (item->severity > worst) worst = item->severity;
  }
  return worst;
}
} // namespace

void DiagnosisStore::setDiagnostics(std::vector<DiagnosisItem> items) {
  g_items = std::move(items);
  rebuildIndex();
}

void DiagnosisStore::clear() {
  g_items.clear();
  rebuildIndex();
}

const std::vector<DiagnosisItem>& DiagnosisStore::all() { return g_items; }

std::vector<const DiagnosisItem*> DiagnosisStore::instanceDiagnostics(const InstancePath& path) {
  if (kDiagnosisUIHidden) return {};
  return findInstanceItems(path);
}

std::vector<const DiagnosisItem*> DiagnosisStore::netDiagnostics(const InstancePath& path,
                                                                  const std::string& terminal) {
  if (kDiagnosisUIHidden) return {};
  return findNetItems(path, terminal);
}

std::vector<const DiagnosisItem*> DiagnosisStore::findInstanceItems(const InstancePath& path) {
  Items found;
  appendFound(found, g_instanceById, pathIds(path));
  appendFound(found, g_instanceByName, pathNames(path));
  return found;
}

std::vector<const DiagnosisItem*> DiagnosisStore::findNetItems(const InstancePath& path,
                                                               const std::string& terminal) {
  Items found;
  appendFound(found, g_netById, std::tuple{pathIds(path), terminal});
  appendFound(found, g_netByName, std::tuple{pathNames(path), terminal});
  return found;
}

std::vector<const DiagnosisItem*> DiagnosisStore::termDiagnostics(const InstancePath& path,
                                                                   unsigned termId,
                                                                   std::optional<int> bit) {
  if (kDiagnosisUIHidden) return {};
  return findTermItems(path, termId, bit);
}

std::vector<const DiagnosisItem*> DiagnosisStore::findTermItems(const InstancePath& path,
                                                                unsigned termId,
                                                                std::optional<int> bit) {
  Items candidates;
  appendFound(candidates, g_termById, std::tuple{pathIds(path), termId});
  appendFound(candidates, g_termByName, std::tuple{pathNames(path), termId});
  // An item on one bit flags that bit's pin, and a merged bus pin (no bit).
  Items found;
  for (const auto* item : candidates)
    if (!bit || !item->bit || *item->bit == *bit) found.push_back(item);
  return found;
}

ImU32 DiagnosisStore::colorForSeverity(DiagnosisSeverity sev) {
  switch (sev) {
    case DiagnosisSeverity::Error:   return IM_COL32(230,  60,  60, 255);
    case DiagnosisSeverity::Warning: return IM_COL32(230, 170,  40, 255);
    case DiagnosisSeverity::Info:    return IM_COL32( 70, 160, 230, 255);
  }
  return 0;
}

ImU32 DiagnosisStore::instanceColor(const InstancePath& path) {
  auto items = instanceDiagnostics(path);
  if (items.empty()) return 0;
  return colorForSeverity(worstOf(items));
}

ImU32 DiagnosisStore::netColor(const InstancePath& path, const std::string& terminal) {
  auto items = netDiagnostics(path, terminal);
  if (items.empty()) return 0;
  return colorForSeverity(worstOf(items));
}

ImU32 DiagnosisStore::termColor(const InstancePath& path, unsigned termId, std::optional<int> bit) {
  auto items = termDiagnostics(path, termId, bit);
  if (items.empty()) return 0;
  return colorForSeverity(worstOf(items));
}

ImU32 DiagnosisStore::worseColor(ImU32 a, ImU32 b) {
  auto rank = [](ImU32 c) {
    for (auto sev : {DiagnosisSeverity::Error, DiagnosisSeverity::Warning, DiagnosisSeverity::Info})
      if (c == colorForSeverity(sev)) return int(sev) + 1;
    return 0;
  };
  return rank(b) > rank(a) ? b : a;
}
