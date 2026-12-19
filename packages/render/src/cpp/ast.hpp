#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xyo::render {

struct Language;

enum class NodeKind {
  Label,
  Icon,
  Input,
  Block,
  Comment,
  Glow,
  Script,
};

struct BlockInfo {
  std::string shape = "stack";
  std::string category = "obsolete";
  bool categoryIsDefault = true;
  bool shapeIsDefault = true;
  bool hasLoopArrow = false;
  bool isReset = false;
  bool isRTL = false;
  std::string id;
  std::string selector;
  std::string hash;
  std::string color;
  std::string diff;     // "+" or "-" from :: override
  std::string argument; // "number", "string", "boolean" (for define-hat custom-arg)
  std::string call;
  std::vector<std::string> names;
  std::string languageCode; // e.g. "en", "ja", "de"
};

struct Node;
using NodePtr = std::shared_ptr<Node>;

struct Node {
  NodeKind kind;

  // Label
  std::string value;
  std::string cls;

  // Icon
  std::string iconName;
  bool isArrow = false;

  // Input
  std::string inputShape;
  std::string menu;
  bool isRound = false;
  bool isBoolean = false;
  bool isStack = false;
  bool isInset = false;
  bool isColor = false;
  bool hasArrow = false;
  bool isDarker = false;
  bool isSquare = false;
  bool hasLabel = false;
  NodePtr label;

  // Block
  BlockInfo info;
  std::vector<NodePtr> children;
  NodePtr comment;
  std::string diff; // "+" or "-" from line prefix
  bool isHat = false;
  bool hasPuzzle = false;
  bool isFinal = false;
  bool isCommand = false;
  bool isOutline = false;
  bool isReporter = false;
  bool isBlockBoolean = false;
  bool isRing = false;
  bool hasScript = false;
  bool isElse = false;
  bool isEnd = false;

  // Comment
  bool commentHasBlock = false;

  // Glow
  NodePtr glowChild;
  std::string glowShape;

  // Script
  std::vector<NodePtr> blocks;
  bool isEmpty = true;

  bool isLabelNode() const { return kind == NodeKind::Label; }
  bool isIconNode() const { return kind == NodeKind::Icon; }
  bool isInputNode() const { return kind == NodeKind::Input; }
  bool isBlockNode() const { return kind == NodeKind::Block; }
  bool isCommentNode() const { return kind == NodeKind::Comment; }
  bool isGlowNode() const { return kind == NodeKind::Glow; }
  bool isScriptNode() const { return kind == NodeKind::Script; }

  static NodePtr makeLabel(std::string val, std::string clsName = "");
  static NodePtr makeIcon(std::string name);
  static NodePtr makeInput(std::string shape, std::string val = "", std::string menuName = "");
  static NodePtr makeBlock(BlockInfo blockInfo, std::vector<NodePtr> blockChildren, NodePtr blockComment = nullptr);
  static NodePtr makeComment(std::string val, bool hasBlock);
  static NodePtr makeGlow(NodePtr child);
  static NodePtr makeScript(std::vector<NodePtr> scriptBlocks);

  void refreshBlockFlags();
  void refreshScriptFlags();
};

struct Document {
  std::vector<NodePtr> scripts;
};

} // namespace xyo::render
