#pragma once

#include <optional>
#include <string>
#include <vector>

#include <imgui.h>

#include "Types.h"

// Global store for AI-diagnosis annotations (kepler-formal, naja-scope, ...)
// overlaid on the currently loaded netlist.
//
// Static/global state, following the same pattern as EquipotentialView: set
// once per diagnosis_response (or "Load Diagnosis JSON..."), queried by
// NetlistTree and EquipotentialView during rendering so they don't need a
// GUIData/provider pointer threaded through just for this.
class DiagnosisStore {
  public:
    // Replaces the current diagnosis set (a fresh diagnosis run).
    static void setDiagnostics(std::vector<DiagnosisItem> items);
    static void clear();
    static const std::vector<DiagnosisItem>& all();

    // path: the instance, top excluded ({} == top level), as in
    // NetlistTree::getInstancePath() and InstanceShape::path. Matches the
    // items giving its id_path, and those giving only its name path.
    static std::vector<const DiagnosisItem*> instanceDiagnostics(const InstancePath& path);

    // terminal: pin/port base name, no bus-bit suffix (e.g. "Q", not "Q[3]").
    static std::vector<const DiagnosisItem*> netDiagnostics(const InstancePath& path,
                                                             const std::string& terminal);

    // Items naming a pin by term id: `termId` in the instance at `path`
    // ({} == a top-level port), `bit` the drawn pin's bit (nullopt: a scalar
    // pin or a whole merged bus pin, which every bit's items flag).
    static std::vector<const DiagnosisItem*> termDiagnostics(const InstancePath& path,
                                                              unsigned termId,
                                                              std::optional<int> bit);

    // Convenience: color for the worst severity at this path, 0 if unflagged.
    static ImU32 instanceColor(const InstancePath& path);
    static ImU32 netColor(const InstancePath& path, const std::string& terminal);
    static ImU32 termColor(const InstancePath& path, unsigned termId, std::optional<int> bit);
    // The color of the worse severity of two (0: unflagged).
    static ImU32 worseColor(ImU32 a, ImU32 b);

    static ImU32 colorForSeverity(DiagnosisSeverity sev);

    // The lookups behind instanceDiagnostics()/netDiagnostics(), which
    // return nothing while the diagnosis UI is hidden (kDiagnosisUIHidden);
    // these don't.
    static std::vector<const DiagnosisItem*> findInstanceItems(const InstancePath& path);
    static std::vector<const DiagnosisItem*> findNetItems(const InstancePath& path,
                                                          const std::string& terminal);
    static std::vector<const DiagnosisItem*> findTermItems(const InstancePath& path,
                                                           unsigned termId,
                                                           std::optional<int> bit);
};
