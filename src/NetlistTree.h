#pragma once

#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "imgui.h"

#include "Types.h"

class NetlistTreeNode;
class INetlistProvider;


class NetlistTreeGroupNode;

class NetlistTree {
  public:
    struct TermID {
      unsigned id;
      bool isBusBit;
      int busBit;
    };
    using Path = std::vector<unsigned>;
    using NodesMap = std::map<unsigned, NetlistTreeNode*>;
    NetlistTree(INetlistProvider* provider): ws_(provider) {}
    NetlistTree(const NetlistTree&) = delete;
    NetlistTree& operator=(const NetlistTree&) = delete;

    void createRootNode(
      const std::string& name,
      const DesignRef& design_ref,
      bool hasTerms,
      bool hasPrimitives,
      bool hasInstances,
      bool hasNets,
      bool hasSources = false);

    NetlistTreeNode* getNode(unsigned id) const;
    NetlistTreeNode* getRoot() const { return root_; }
    // `clearView` resets the schematic first; otherwise the net is added to
    // what's shown. A non-empty `label` registers the net as a one-net trace
    // in TraceStore (its own color, a Traces tab row) and tags the request
    // with its trace_id, echoed in the equipotential_response.
    void sendLoadEquipotential(const Path& path, const TermID& termID,
                               const std::string& label = {},
                               bool clearView = true) const;
    // Requests the full combinational fan-in cone of the term's net, back to
    // the drivers (see "trace_driver" in CLAUDE.md). For a bus, pass every bit.
    // Registers the trace in TraceStore under `label` and tags the request
    // with its trace_id. `clearView` resets the schematic first (like Show
    // Equipotential); otherwise the trace is overlaid on what's shown.
    void sendTraceDriver(const Path& path, unsigned termChildID,
                         const std::vector<int>& bits, const std::string& label,
                         bool clearView = true) const;
    // Asks the provider to resolve the instance at `path`; its
    // instance_resolved reply redraws the schematic with that instance
    // alone, every pin open (same as a host focus_instance push).
    void sendShowInstance(const InstancePath& path) const;
    INetlistProvider* getProvider() const { return ws_; }

    // Called before every tree-initiated equipotential request.
    // Use this to reset the schematic and table views.
    void setOnEquipotentialRequest(std::function<void()> cb) {
      onEquipotentialRequest_ = std::move(cb);
    }

    void render();
    void insertNodeInMap(NetlistTreeNode* node);

    // Which groups the tree shows under each instance: an unset one's
    // Pins (Ports for the top), Nets or Primitives groups are left out.
    // Pins and Nets off (the default) leave the hierarchy with its
    // primitives; Primitives off too, the module hierarchy alone. Only the
    // tree: the selection panel shows the selected instance's pins and
    // nets either way. Kept across design reloads (a new NetlistTree each).
    inline static bool showTermsInTree      = false;
    inline static bool showNetsInTree       = false;
    inline static bool showPrimitivesInTree = true;
    // The "Show" dropdown at the tree panel's top right, checking Pins,
    // Nets and Primitives; drawn on the current line, right-aligned.
    static void renderFilterMenu();
    // Whether the tree draws a group of this type (instances: always).
    static bool showsInTree(const NetlistTreeGroupNode& group);

    // A term or net of the revealed instance, to open the tree down to:
    // by id (a term's child id, a net's net id), and a bus bit's row when
    // `bit` is set.
    struct RevealLeaf {
      enum class Kind { Term, Net };
      Kind               kind = Kind::Term;
      unsigned           id = 0;
      std::optional<int> bit;
    };
    // Opens the tree down to the instance at `path` ({} = root) and scrolls to it. Levels load on demand, so
    // this is asynchronous: each level's Instances/Primitives groups are
    // requested as needed and advanceReveal() continues once their replies
    // have created the child nodes. A new reveal replaces a pending one.
    // With a `leaf`, it goes on into the instance's Terms or Nets group to
    // that row, scrolls to it and highlights it (until the next reveal or
    // selection). It also takes the current selection as seen: a reveal
    // made right after selecting the instance isn't replaced by the
    // selection's own reveal of the instance alone.
    void reveal(const InstancePath& path, std::optional<RevealLeaf> leaf = std::nullopt);
    // One step of a pending reveal; called by render() every frame (public
    // so tests can drive it without an ImGui frame).
    void advanceReveal();
    bool isRevealPending() const { return revealPath_.has_value(); }
    // The instance node at `path`, if its level is already loaded.
    NetlistTreeNode* findInstance(const InstancePath& path) const;
    // The term/net row a leaf reveal highlighted, if any.
    NetlistTreeNode* highlightedNode() const;

    // The selection panel (bottom left): the signals of the selected
    // instance, or of the top design when no instance is selected, as one
    // list -- its pins (the top's ports), each with its direction's glyph,
    // then its internal nets: the nets on no port (nets_response's "port"),
    // since a port's net is the port again. Its rows are this tree's own
    // term/net nodes, drawn with the same menus, review badges and colors;
    // the panel requests both groups (load_terms, load_nets) the first time
    // it shows them. A leaf reveal scrolls to the row there, and the row is
    // drawn whatever the filters (a port's net included).
    void renderSelectionPanel();
    // The panel's filters, kept across design reloads: which pins by
    // direction, internal nets, and a name pattern (see nameMatches()).
    inline static bool        panelShowInputs   = true;
    inline static bool        panelShowOutputs  = true;
    inline static bool        panelShowInouts   = true;
    inline static bool        panelShowInternal = true;
    inline static std::string panelFilter;
    // Whether `name` passes the panel's name filter: everything for an
    // empty pattern; with a `*` or `?`, a glob over the whole name; else a
    // substring. Case-insensitive.
    static bool nameMatches(const std::string& name, const std::string& pattern);
    // The instance the panel shows; nullptr while its tree level is still
    // loading (the tree's reveal of the selection loads it).
    NetlistTreeNode* selectionPanelInstance() const;
    // How many rows the last render()/renderSelectionPanel() drew in full,
    // rather than skipped as off screen.
    unsigned rowsDrawnForTesting() const { return rowsDrawn_; }
    // The gui ids of those rows, in drawing order.
    const std::vector<unsigned>& rowOrderForTesting() const { return rowOrder_; }
    // How many rows the last render()/renderSelectionPanel() looked at one
    // by one, drawn or not: the rest were stepped over in runs.
    unsigned rowsVisitedForTesting() const { return rowsVisited_; }
  private:
    friend class NetlistTreeNode;
    INetlistProvider*       ws_                    {nullptr};
    std::function<void()>   onEquipotentialRequest_;
    NetlistTreeNode*        root_       {nullptr};
    unsigned                nextGUIID_ {0};
    NodesMap                nodes_;
    // Pending reveal: the instance names still to walk down from the root.
    std::optional<InstancePath> revealPath_;
    std::optional<RevealLeaf>   revealLeaf_;
    // The term/net row a leaf reveal ended on, drawn selected.
    std::optional<unsigned>     highlighted_;
    // A view of the rows: the tree or the selection panel, which draw the
    // same row nodes, each in its own window, so each has its own.
    struct RevealView {
      // Nodes render() must open (once each) / scroll to, after a reveal.
      std::set<unsigned>      forceOpen;
      std::optional<unsigned> scrollTo;
      // The rows found open when last drawn. A row opens or closes only
      // while it's drawn (a click, a key, forceOpen), and an open row is
      // always drawn, so this is ImGui's open state without asking it row
      // by row.
      std::unordered_set<unsigned> open;
      // The row whose context menu is open: drawn wherever it is, so the
      // menu stays.
      std::optional<unsigned> menuRow;
    };
    RevealView              treeView_;
    RevealView              panelView_;
    // The selection panel's filter row: the name pattern and a "Show"
    // dropdown checking Inputs, Outputs, Inouts and Internal.
    static void renderPanelFilters();
    // The selection panel's rows for `instance`: its pins, then its
    // internal nets, filtered.
    void renderPanelRows(NetlistTreeNode* instance);
    // The panel's rows as last filtered, and what they were filtered from:
    // filtered again only when that changes, not every frame (an instance
    // of a gate-level netlist has a hundred thousand nets).
    // Where each row is in a list that isn't a node's children (gui id ->
    // index), for renderRows().
    using RowPositions = std::unordered_map<unsigned, size_t>;
    struct PanelRows {
      const NetlistTreeNode* terms {nullptr};
      const NetlistTreeNode* nets {nullptr};
      size_t termCount {0}, netCount {0};
      std::string filter;
      bool inputs {false}, outputs {false}, inouts {false}, internal {false};
      const NetlistTreeNode* revealed {nullptr};
      bool valid {false};
      std::vector<NetlistTreeNode*> rows;
      RowPositions positions;  // of `rows`
      size_t total {0};  // the signals listed before filtering
    };
    PanelRows               panelRows_;
    // findInstance()'s last answer, while no node has been made since
    // (nodes are never removed): the panel asks for the selected instance
    // every frame, and a level can hold a hundred thousand.
    mutable std::optional<InstancePath> foundPath_;
    mutable unsigned                    foundAtNextID_ {0};
    mutable NetlistTreeNode*            found_ {nullptr};
    // Draws `rows` (siblings) one under the other. A closed row outside the
    // window's visible area is only its height, and `width` (the widest of
    // them when last drawn), and runs of such rows are stepped over at once,
    // as a list clipper does, without looking at each: a level with hundreds
    // of thousands of rows costs what its visible ones and its exceptions
    // do. The exceptions, drawn wherever they are: an open row (its contents
    // follow it), a row a reveal opens or scrolls to, a row whose context
    // menu is open. They're found by id: each row is at its levelIndex_ in
    // `rows` (a node's children), or where `positions` says (a filtered
    // list).
    static void renderRows(const std::vector<NetlistTreeNode*>& rows, float width,
                           RevealView& view, const RowPositions* positions = nullptr);
    // Rows render() and renderSelectionPanel() drew in full last time (tests).
    unsigned                rowsDrawn_ {0};
    // Rows renderRows() looked at one by one last time, drawn or not (tests):
    // the visible ones and the exceptions, never a whole level.
    unsigned                rowsVisited_ {0};
    std::vector<unsigned>   rowOrder_;
    // Last SelectionStore revision render() reacted to.
    unsigned                seenSelectionRevision_ {0};
};

class NetlistTreeInstanceNode;

class NetlistTreeNode {
  friend class NetlistTree;
  public:
    using Children = std::vector<NetlistTreeNode*>;

    NetlistTreeNode* getParent() const;
    NetlistTree* getTree() const;
    void createTermNode(
      const std::string& name,
      unsigned childID,
      Direction direction,
      std::optional<int> msb,
      std::optional<int> lsb,
      bool hasSources = false);
    void createNetNode(
      const std::string& name,
      std::optional<int> msb,
      std::optional<int> lsb,
      bool hasSources = false,
      std::optional<unsigned> netID = std::nullopt,
      bool isPort = false);
    void createInstanceNode(
      const std::string& name,
      const std::string& modelName,
      unsigned charID,
      const DesignRef& design_ref,
      bool hasTerms,
      bool hasPrimitives,
      bool hasInstances,
      bool hasNets,
      bool hasSources = false,
      BlackBoxKind blackbox = BlackBoxKind::None);
    void createChildren();
    // Appends `child` to children_, recording its index there.
    void addChild(NetlistTreeNode* child);
    bool hasChildren() const { return children_ != nullptr; }
    virtual NetlistTreeInstanceNode* getInstanceNode() const;
    virtual DesignRef getDesignRef() const;
    virtual void expand() {}
    virtual std::string getLabel() const = 0;
    virtual bool isRoot() const { return false; }
    virtual void sendLoadRequest() const {}
    virtual ImU32 getColor() const { return 0; }
    virtual unsigned getChildID() const { return 0; }
    virtual bool isBusBit() const {
      return false;
    }
    virtual bool isLeaf() const {
      return false;
    }
    virtual bool isBitTerm() const {
      return false;
    }
    // Net-node counterparts of isBitTerm()/isBus() above -- kept as separate
    // virtuals (rather than reusing isBitTerm()/isBus()) so render()'s
    // context-menu dispatch can tell a net leaf/bus from a term one: nets
    // have no direction and offer no "Show Equipotential" action.
    virtual bool isBitNet() const {
      return false;
    }
    virtual bool isBusNet() const {
      return false;
    }
    // True for a node backed by a real design object suitable for "Show
    // Properties" (an instance, including the root) -- false for group
    // nodes ("Terms"/"Primitives"/"Instances"), which aren't objects.
    virtual bool isInstanceNode() const {
      return false;
    }
    // Base term name (no "[bit]" suffix), for term/bus-bit nodes only --
    // used to build a get_properties request. Empty for non-term nodes.
    virtual std::string getTermBaseName() const {
      return std::string();
    }
    // Base net name (no "[bit]" suffix), for net/bus-net-bit nodes only --
    // used to build a get_properties request. Empty for non-net nodes.
    virtual std::string getNetBaseName() const {
      return std::string();
    }
    // SNLNet id in the containing instance's model, for net/bus-net-bit
    // nodes whose host sent one (nets_response's net_id); what a review
    // thread anchors a net by.
    virtual std::optional<unsigned> getNetID() const {
      return std::nullopt;
    }
    // True for a whole-bus term node (msb/lsb both set) — its menu has only
    // Show Properties; equipotentials and traces are per bit.
    virtual bool isBus() const {
      return false;
    }
    // Bit indices from msb to lsb for a bus node (isBus() == true); empty
    // otherwise. Same order expand() builds NetlistTreeBusTermBitNode
    // children in.
    virtual std::vector<int> busBits() const {
      return {};
    }
    virtual int getBusBit() const {
      return 0;
    }
    virtual void getPath(NetlistTree::Path& path) const;
    // Instance-name path, root excluded ({} at/above root). Matches
    // DiagnosisItem::path and InstanceShape::path.
    virtual InstancePath getInstancePath() const;
    // Diagnosis items attached to this node's path, if any (only
    // NetlistTreeInstanceNode currently reports these).
    virtual std::vector<const DiagnosisItem*> getDiagnostics() const { return {}; }
    // A glyph drawn before the row's label: a term's direction (see
    // NetlistTreeTermNode::directionGlyph()); nothing for other rows.
    virtual const char* rowGlyph() const { return nullptr; }
    // Whether the provider has source references for this node's object
    // (has_sources; a bus bit row inherits its bus's flag). Drives the "Show
    // Sources" context-menu entry, which sends get_sources.
    virtual bool hasSources() const { return false; }
  protected:
    NetlistTreeNode(NetlistTree* tree);
    NetlistTreeNode(NetlistTreeNode* parent);
    unsigned    guiID_                {0};
    Children*   children_             {nullptr};
  private:
    void render(NetlistTree::RevealView& view);

    void*       parent_               {nullptr};
    bool        hasRequestedChildren_ {false};
    // Where this node is in its parent's children_ (addChild()).
    size_t      levelIndex_           {0};
    // The widest of the children's rows when last drawn, each from its
    // indent: what renderRows() keeps the content wide by when it steps
    // over them.
    float       childWidth_           {0.f};
};

class NetlistTreeInstanceNode : public NetlistTreeNode {
  public:
    NetlistTreeInstanceNode(
      NetlistTree* tree,
      const std::string& name,
      const DesignRef& design_ref,
      bool hasTerms,
      bool hasPrimitives,
      bool hasInstances,
      bool hasNets,
      bool hasSources = false
    );
    NetlistTreeInstanceNode(
      NetlistTreeNode* parent,
      const std::string& name,
      const std::string& modelName,
      unsigned childID,
      const DesignRef& design_ref,
      bool hasTerms,
      bool hasPrimitives,
      bool hasInstances,
      bool hasNets,
      bool hasSources = false
    );

    virtual void expand() override;
    virtual bool isRoot() const override { return isRoot_; }
    virtual DesignRef getDesignRef() const override { return designRef_; }
    virtual std::string getLabel() const override;
    virtual void getPath(NetlistTree::Path& path) const override;
    virtual InstancePath getInstancePath() const override;
    virtual unsigned getChildID() const override { return childID_; }
    // In the tree: no arrow on an instance whose only groups are hidden.
    virtual bool isLeaf() const override {
      return !(hasInstances_ ||
               (hasPrimitives_ && NetlistTree::showPrimitivesInTree) ||
               (hasTerms_ && NetlistTree::showTermsInTree) ||
               (hasNets_ && NetlistTree::showNetsInTree));
    }
    virtual NetlistTreeInstanceNode* getInstanceNode() const override {
      return const_cast<NetlistTreeInstanceNode*>(this);
    }
    virtual ImU32 getColor() const override;
    virtual std::vector<const DiagnosisItem*> getDiagnostics() const override;
    virtual bool hasSources() const override { return hasSources_; }
    virtual bool isInstanceNode() const override { return true; }
    const std::string& getName() const { return name_; }
    const std::string& getModelName() const { return modelName_; }
    // An unknown cell (a cell nothing loaded defines) says so in its tooltip.
    BlackBoxKind getBlackbox() const { return blackbox_; }
    void setBlackbox(BlackBoxKind kind) { blackbox_ = kind; }
  private:
    BlackBoxKind blackbox_      {BlackBoxKind::None};
    bool        isRoot_         {false};
    std::string name_           {};
    std::string modelName_      {};
    unsigned    childID_        {0};
    DesignRef   designRef_      {};
    bool        hasTerms_       {false};
    bool        hasPrimitives_  {false};
    bool        hasInstances_   {false};
    bool        hasNets_        {false};
    bool        hasSources_     {false};
};

class NetlistTreeGroupNode : public NetlistTreeNode {
  public:
    enum class Type {
      Terms,
      Nets,
      Primitives,
      Instances
    };
    NetlistTreeGroupNode(NetlistTreeNode* parent, Type type);

    Type getType() const { return type_; }
    // Drawn without a row of its own: its children (the sub-instances)
    // are drawn straight under the instance, before its other groups.
    bool isInline() const { return type_ == Type::Instances; }
    virtual std::string getLabel() const override;
    virtual void sendLoadRequest() const override;
    virtual bool isLeaf() const override {
      return false;
    }
  private:
    Type type_;
};

class NetlistTreeTermNode : public NetlistTreeNode {
  public:
    NetlistTreeTermNode(NetlistTreeNode* parent,
                        const std::string& name,
                        unsigned childID,
                        Direction direction,
                        std::optional<int> msb,
                        std::optional<int> lsb,
                        bool hasSources = false);

    virtual std::string getLabel() const override;
    virtual ImU32 getColor() const override;
    virtual bool hasSources() const override { return hasSources_; }
    virtual void expand() override;
    virtual bool isLeaf() const override {
      return isBitTerm();
    }
    virtual bool isBitTerm() const override {
      return !(msb_.has_value() && lsb_.has_value());
    }
    virtual bool isBus() const override {
      return msb_.has_value() && lsb_.has_value();
    }
    virtual unsigned getChildID() const override { return childID_; }
    virtual std::string getTermBaseName() const override { return name_; }
    virtual const char* rowGlyph() const override { return directionGlyph(direction_); }
    Direction getDirection() const { return direction_; }
    // The side of a box the pin is drawn on: an arrow left (U+2190) for an
    // input, right (U+2192) for an output, both ways (U+2194) for an inout.
    static const char* directionGlyph(Direction direction);
    bool isTopTerm() const;
    size_t getWidth() const;
    virtual std::vector<int> busBits() const override;
  private:
    std::string         name_;
    unsigned            childID_;
    Direction           direction_;
    std::optional<int>  msb_;
    std::optional<int>  lsb_;
    bool                hasSources_;
};

class NetlistTreeBusTermBitNode : public NetlistTreeNode {
  public:
    NetlistTreeBusTermBitNode(
      NetlistTreeTermNode* parent,
      int bit
    );
    virtual bool isBitTerm() const override { return true; }
    virtual std::string getLabel() const override;
    virtual bool isLeaf() const override {
      return true;
    }
    virtual bool isBusBit() const override {
      return true;
    }
    virtual int getBusBit() const override{
      return bit_;
    }
    virtual unsigned getChildID() const override {
      return getParent()->getChildID();
    }
    virtual std::string getTermBaseName() const override {
      return getParent()->getTermBaseName();
    }
    virtual bool hasSources() const override { return getParent()->hasSources(); }
    bool isTopTerm() const {
      return getInstanceNode()->isRoot();
    }
  private:
    int bit_;
};

class NetlistTreeNetNode : public NetlistTreeNode {
  public:
    NetlistTreeNetNode(NetlistTreeNode* parent,
                       const std::string& name,
                       std::optional<int> msb,
                       std::optional<int> lsb,
                       bool hasSources = false,
                       std::optional<unsigned> netID = std::nullopt,
                       bool isPort = false);

    virtual std::string getLabel() const override;
    virtual void expand() override;
    virtual bool hasSources() const override { return hasSources_; }
    virtual bool isLeaf() const override {
      return isBitNet();
    }
    virtual bool isBitNet() const override {
      return !(msb_.has_value() && lsb_.has_value());
    }
    virtual bool isBusNet() const override {
      return msb_.has_value() && lsb_.has_value();
    }
    virtual std::string getNetBaseName() const override { return name_; }
    virtual std::optional<unsigned> getNetID() const override { return netID_; }
    // Every bit on a port of its design (nets_response's "port"): the
    // selection panel shows the port instead.
    bool isPort() const { return isPort_; }
    size_t getWidth() const;
    virtual std::vector<int> busBits() const override;
  private:
    std::string             name_;
    std::optional<int>      msb_;
    std::optional<int>      lsb_;
    bool                    hasSources_;
    std::optional<unsigned> netID_;
    bool                    isPort_;
};

class NetlistTreeBusNetBitNode : public NetlistTreeNode {
  public:
    NetlistTreeBusNetBitNode(
      NetlistTreeNetNode* parent,
      int bit
    );
    virtual bool isBitNet() const override { return true; }
    virtual std::string getLabel() const override;
    virtual bool isLeaf() const override {
      return true;
    }
    virtual bool isBusBit() const override {
      return true;
    }
    virtual int getBusBit() const override {
      return bit_;
    }
    virtual std::string getNetBaseName() const override {
      return getParent()->getNetBaseName();
    }
    virtual std::optional<unsigned> getNetID() const override {
      return getParent()->getNetID();
    }
    virtual bool hasSources() const override { return getParent()->hasSources(); }
  private:
    int bit_;
};