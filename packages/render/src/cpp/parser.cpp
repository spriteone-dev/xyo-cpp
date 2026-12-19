#include "parser.hpp"

#include <algorithm>
#include <cctype>
#include <functional>
#include <unordered_map>
#include <unordered_set>

#include "blocks.hpp"
#include "json.hpp"
#include "utf8.hpp"

namespace xyo::render {

// ============================================================================
// AST Node factory & flags
// ============================================================================

NodePtr Node::makeLabel(std::string val, std::string clsName) {
  auto n = std::make_shared<Node>();
  n->kind = NodeKind::Label;
  n->value = std::move(val);
  n->cls = std::move(clsName);
  return n;
}

NodePtr Node::makeIcon(std::string name) {
  auto n = std::make_shared<Node>();
  n->kind = NodeKind::Icon;
  n->iconName = std::move(name);
  n->isArrow = (n->iconName == "loopArrow");
  return n;
}

NodePtr Node::makeInput(std::string shape, std::string val, std::string menuName) {
  auto n = std::make_shared<Node>();
  n->kind = NodeKind::Input;
  n->inputShape = std::move(shape);
  n->value = std::move(val);
  n->menu = std::move(menuName);

  const auto& s = n->inputShape;
  n->isRound = (s == "number" || s == "number-dropdown");
  n->isBoolean = (s == "boolean");
  n->isStack = (s == "stack");
  n->isInset = (s == "boolean" || s == "stack" || s == "reporter");
  n->isColor = (s == "color");
  n->hasArrow = (s == "dropdown" || s == "number-dropdown");
  n->isDarker = (s == "boolean" || s == "stack" || s == "dropdown");
  n->isSquare = (s == "string" || s == "color" || s == "dropdown");

  n->hasLabel = !(n->isColor || n->isInset);
  if (n->hasLabel) {
    n->label = Node::makeLabel(n->value, "literal-" + s);
  }
  return n;
}

void Node::refreshBlockFlags() {
  const auto& s = info.shape;
  isHat = (s == "hat" || s == "cat" || s == "define-hat" || s == "define-cat");
  hasPuzzle = (s == "stack" || s == "hat" || s == "cat" || s == "c-block" ||
               s == "define-hat" || s == "define-cat");
  isFinal = (s.find("cap") != std::string::npos);
  isCommand = (s == "stack" || s == "cap" || s.find("block") != std::string::npos);
  isOutline = (s == "outline");
  isReporter = (s == "reporter");
  isBlockBoolean = (s == "boolean");
  isRing = (s == "ring");
  hasScript = (s.find("block") != std::string::npos);
  isElse = (s == "celse");
  isEnd = (s == "cend");
}

void Node::refreshScriptFlags() {
  isEmpty = blocks.empty();
  isFinal = !isEmpty && blocks.back() && blocks.back()->isFinal;
}

NodePtr Node::makeBlock(BlockInfo blockInfo, std::vector<NodePtr> blockChildren, NodePtr blockComment) {
  auto n = std::make_shared<Node>();
  n->kind = NodeKind::Block;
  n->info = std::move(blockInfo);
  n->children = std::move(blockChildren);
  n->comment = std::move(blockComment);
  n->refreshBlockFlags();
  return n;
}

NodePtr Node::makeComment(std::string val, bool hasBlock) {
  auto n = std::make_shared<Node>();
  n->kind = NodeKind::Comment;
  n->label = Node::makeLabel(std::move(val), "comment-label");
  n->commentHasBlock = hasBlock;
  return n;
}

NodePtr Node::makeGlow(NodePtr child) {
  auto n = std::make_shared<Node>();
  n->kind = NodeKind::Glow;
  n->glowChild = std::move(child);
  if (n->glowChild && n->glowChild->isBlockNode()) {
    n->glowShape = n->glowChild->info.shape;
    n->info = n->glowChild->info;
    n->refreshBlockFlags();
  } else {
    n->glowShape = "stack";
  }
  return n;
}

NodePtr Node::makeScript(std::vector<NodePtr> scriptBlocks) {
  auto n = std::make_shared<Node>();
  n->kind = NodeKind::Script;
  n->blocks = std::move(scriptBlocks);
  n->refreshScriptFlags();
  return n;
}

// ============================================================================
// Stringify helpers (exact parity with scratchblocks/syntax/model.js)
// ============================================================================

namespace {

constexpr std::string_view kDiffMark = "\xEF\xBF\xBC" "DIFF"; // U+FFFC + "DIFF"

std::vector<std::string> splitLines(std::string_view text) {
  std::vector<std::string> lines;
  std::size_t start = 0;
  while (true) {
    std::size_t nl = text.find('\n', start);
    if (nl == std::string_view::npos) {
      lines.emplace_back(text.substr(start));
      break;
    }
    lines.emplace_back(text.substr(start, nl - start));
    start = nl + 1;
  }
  return lines;
}

std::string joinLines(const std::vector<std::string>& lines) {
  std::string out;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    if (i > 0) out.push_back('\n');
    out += lines[i];
  }
  return out;
}

std::string indentText(std::string_view text) {
  auto lines = splitLines(text);
  for (auto& l : lines) {
    l = "  " + l;
  }
  return joinLines(lines);
}

std::string prettyPrintDiff(std::string_view text) {
  if (text.find(kDiffMark) == std::string_view::npos) {
    return std::string(text);
  }
  auto lines = splitLines(text);
  for (auto& line : lines) {
    if (line.find(kDiffMark) != std::string::npos) {
      // Replace /( *)DIFF_MARK([-+])/g with $2$1
      std::string out;
      std::size_t i = 0;
      while (i < line.size()) {
        std::size_t spStart = i;
        while (i < line.size() && line[i] == ' ') ++i;
        if (i + kDiffMark.size() < line.size() &&
            std::string_view(line).substr(i, kDiffMark.size()) == kDiffMark &&
            (line[i + kDiffMark.size()] == '+' || line[i + kDiffMark.size()] == '-')) {
          char sign = line[i + kDiffMark.size()];
          out.push_back(sign);
          out.append(i - spStart, ' ');
          i += kDiffMark.size() + 1;
        } else {
          out.append(line, spStart, i - spStart);
          if (i < line.size()) {
            out.push_back(line[i++]);
          }
        }
      }
      line = std::move(out);
    } else {
      line = "  " + line;
    }
  }
  return joinLines(lines);
}

std::string stringifyRaw(const Node& node, std::string_view extras);

std::string stringifyLabelRaw(const Node& node) {
  if (node.value == "<" || node.value == ">") {
    return node.value;
  }
  // Escape <>[](){}\ and runs of 2+ colons
  std::string step1;
  step1.reserve(node.value.size());
  for (char c : node.value) {
    if (c == '<' || c == '>' || c == '[' || c == ']' || c == '(' || c == ')' ||
        c == '{' || c == '}' || c == '\\') {
      step1.push_back('\\');
    }
    step1.push_back(c);
  }
  // Replace :{2,} with ":" + "\:".repeat(len - 1)
  std::string out;
  out.reserve(step1.size());
  std::size_t i = 0;
  while (i < step1.size()) {
    if (step1[i] == ':') {
      std::size_t j = i;
      while (j < step1.size() && step1[j] == ':') ++j;
      std::size_t len = j - i;
      if (len >= 2) {
        out.push_back(':');
        for (std::size_t k = 1; k < len; ++k) {
          out += "\\:";
        }
      } else {
        out.push_back(':');
      }
      i = j;
    } else {
      out.push_back(step1[i++]);
    }
  }
  return out;
}

std::string stringifyIconRaw(const Node& node) {
  std::string key = "@" + node.iconName;
  std::string_view uni = unicodeIconFor(key);
  return std::string(uni);
}

std::string stringifyInputRaw(const Node& node) {
  if (node.isColor) {
    return "[" + node.value + "]";
  }
  std::string text = node.value;
  if (node.isSquare) {
    std::string esc;
    for (char c : text) {
      if (c == ']' || c == '\\') esc.push_back('\\');
      esc.push_back(c);
    }
    text = std::move(esc);
  }
  if (node.isRound) {
    std::string esc;
    for (char c : text) {
      if (c == '(' || c == ')' || c == '[' || c == '<') esc.push_back('\\');
      esc.push_back(c);
    }
    text = std::move(esc);
  }
  if (text.size() >= 2 && text[text.size() - 2] == ' ' && text[text.size() - 1] == 'v') {
    text.replace(text.size() - 2, 2, " \\v");
  }
  if (node.hasArrow) {
    text += " v";
  } else if (isHexColor(text)) {
    text = "\\" + text;
  }
  if (node.isRound) return "(" + text + ")";
  if (node.isSquare) return "[" + text + "]";
  if (node.isBoolean) return "<>";
  if (node.isStack) return "{}";
  return text;
}

std::string stringifyBlockRaw(const Node& node, std::string_view extras) {
  const Node* firstInput = nullptr;
  bool checkAlias = false;

  std::string text;
  for (std::size_t i = 0; i < node.children.size(); ++i) {
    const auto& child = node.children[i];
    if (!child) continue;
    if (child->isIconNode()) {
      checkAlias = true;
    }
    if (!firstInput && !(child->isLabelNode() || child->isIconNode())) {
      firstInput = child.get();
    }
    if (child->isScriptNode()) {
      if (child->isEmpty) {
        text += "\n";
      } else {
        text += "\n" + indentText(stringifyRaw(*child, "")) + "\n";
      }
      continue;
    }
    const Node* next = (i + 1 < node.children.size()) ? node.children[i + 1].get() : nullptr;
    if (next && next->isIconNode() && next->iconName == "loopArrow") {
      next = (i + 2 < node.children.size()) ? node.children[i + 2].get() : nullptr;
    }
    bool needsSpace = !(next && next->isScriptNode());
    text += utf8::trimUtf8(stringifyRaw(*child, ""));
    if (needsSpace) text.push_back(' ');
  }
  text = utf8::trimUtf8(text);

  if (node.info.shape == "reporter" && isHexColor(text)) {
    return "(\\" + text + ")";
  }

  const Language* lang = node.info.languageCode.empty()
                             ? nullptr
                             : Registry::instance().language(node.info.languageCode);

  if (checkAlias && lang && !node.info.selector.empty()) {
    auto it = lang->nativeAliases.find(node.info.id);
    if (it != lang->nativeAliases.end() && !it->second.empty()) {
      std::string alias = it->second[0];
      if (firstInput) {
        // Replace first input placeholder (%1 etc.) with firstInput->_stringify()
        for (std::size_t pos = 0; pos < alias.size(); ++pos) {
          if (alias[pos] == '%' && pos + 1 < alias.size()) {
            char c1 = alias[pos + 1];
            if ((c1 >= 'a' && c1 <= 'z') || (c1 >= 'A' && c1 <= 'Z') || (c1 >= '0' && c1 <= '9')) {
              std::size_t end = pos + 2;
              if (end + 1 < alias.size() && alias[end] == '.' &&
                  std::isalnum(static_cast<unsigned char>(alias[end + 1]))) {
                end += 2;
                while (end < alias.size() && std::isalnum(static_cast<unsigned char>(alias[end]))) ++end;
              }
              alias.replace(pos, end - pos, stringifyRaw(*firstInput, ""));
              break;
            }
          }
        }
      }
      return alias;
    }
  }

  std::string overrides = !extras.empty() ? std::string(extras) : node.info.diff;
  if (!node.info.categoryIsDefault ||
      (node.info.category == "custom-arg" && (node.isReporter || node.isBlockBoolean)) ||
      (node.info.category == "custom" && node.info.shape == "stack")) {
    if (!overrides.empty()) overrides.push_back(' ');
    if (node.info.isReset && node.info.category == "obsolete") {
      overrides += "reset";
    } else if (!node.info.color.empty() && node.info.category.empty()) {
      overrides += node.info.color;
    } else {
      overrides += node.info.category;
    }
  }
  if (!node.info.shapeIsDefault) {
    if (!overrides.empty()) overrides.push_back(' ');
    overrides += (node.info.shape == "define-cat") ? "cat" : node.info.shape;
  }
  if (!overrides.empty()) {
    text += " :: " + overrides;
  }
  if (!text.empty() && (text[0] == '+' || text[0] == '-') &&
      node.info.shape != "reporter" && node.info.shape != "boolean") {
    text = "\\" + text;
  }

  std::string diffText;
  if (!node.diff.empty() && node.info.diff.empty()) {
    diffText = std::string(kDiffMark) + node.diff + " ";
  }

  if (node.hasScript) {
    std::string endWord = "end";
    if (lang) {
      for (const auto& [k, v] : lang->aliasesList) {
        if (v == "scratchblocks:end") {
          endWord = k;
          break;
        }
      }
    }
    return diffText + text + "\n" + endWord;
  }
  if (node.info.shape == "reporter") {
    return diffText + "(" + text + ")";
  }
  if (node.info.shape == "boolean") {
    return diffText + "<" + text + ">";
  }
  return diffText + text;
}

std::string stringifyRaw(const Node& node, std::string_view extras) {
  switch (node.kind) {
    case NodeKind::Label:
      return stringifyLabelRaw(node);
    case NodeKind::Icon:
      return stringifyIconRaw(node);
    case NodeKind::Input:
      return stringifyInputRaw(node);
    case NodeKind::Block:
      return stringifyBlockRaw(node, extras);
    case NodeKind::Comment:
      return "// " + utf8::trimUtf8(node.label ? node.label->value : "");
    case NodeKind::Glow: {
      if (!node.glowChild) return "";
      if (node.glowChild->isBlockNode()) {
        return stringifyRaw(*node.glowChild, "+");
      }
      auto lines = splitLines(stringifyRaw(*node.glowChild, ""));
      for (auto& line : lines) {
        if (line.find(kDiffMark) == std::string::npos) {
          line = std::string(kDiffMark) + "+ " + line;
        }
      }
      return joinLines(lines);
    }
    case NodeKind::Script: {
      std::string out;
      for (std::size_t i = 0; i < node.blocks.size(); ++i) {
        if (i > 0) out.push_back('\n');
        const auto& block = node.blocks[i];
        if (!block) continue;
        std::string line = stringifyRaw(*block, "");
        if (block->comment) {
          std::string commentText = " " + stringifyRaw(*block->comment, "");
          if (block->isBlockNode() && block->hasScript) {
            std::size_t nl = line.find('\n');
            if (nl != std::string::npos) {
              line.insert(nl, commentText);
            } else {
              line += commentText;
            }
          } else {
            line += commentText;
          }
        }
        out += line;
      }
      return out;
    }
  }
  return "";
}

} // namespace

std::string stringifyNode(const Node& node, std::string_view extras) {
  return prettyPrintDiff(stringifyRaw(node, extras));
}

std::string stringify(const Document& doc) {
  std::string out;
  for (std::size_t i = 0; i < doc.scripts.size(); ++i) {
    if (i > 0) out += "\n\n";
    if (doc.scripts[i]) {
      out += stringifyNode(*doc.scripts[i]);
    }
  }
  return out;
}

// ============================================================================
// Translate (exact parity with scratchblocks/syntax/model.js)
// ============================================================================

void translateNode(Node& node, const Language& targetLang, bool isShallow) {
  switch (node.kind) {
    case NodeKind::Input: {
      if (node.hasArrow) {
        std::string val = !node.menu.empty() ? node.menu : node.value;
        node.value = val;
        node.label = Node::makeLabel(node.value, "literal-" + node.inputShape);
      }
      return;
    }
    case NodeKind::Glow: {
      if (node.glowChild) translateNode(*node.glowChild, targetLang, isShallow);
      return;
    }
    case NodeKind::Script: {
      for (auto& b : node.blocks) {
        if (b) translateNode(*b, targetLang, isShallow);
      }
      return;
    }
    case NodeKind::Block: {
      const std::string& id = node.info.id;
      if (id.empty()) return;

      if (id == "PROCEDURES_DEFINITION") {
        NodePtr outline;
        for (const auto& c : node.children) {
          if (c && c->isBlockNode() && c->isOutline) {
            outline = c;
            break;
          }
        }
        node.children.clear();
        for (const auto& word : targetLang.definePrefix) {
          node.children.push_back(Node::makeLabel(word));
        }
        if (outline) node.children.push_back(outline);
        for (const auto& word : targetLang.defineSuffix) {
          node.children.push_back(Node::makeLabel(word));
        }
        return;
      }
      if (id == "PROCEDURES_CALL") {
        for (auto& c : node.children) {
          if (c && !c->isLabelNode() && !c->isIconNode()) {
            translateNode(*c, targetLang, false);
          }
        }
        return;
      }
      if (node.info.category == "custom-arg" || node.info.category == "custom") {
        return;
      }

      const Language* oldLang = node.info.languageCode.empty()
                                    ? Registry::instance().language("en")
                                    : Registry::instance().language(node.info.languageCode);
      if (!oldLang) return;
      auto oldIt = oldLang->commands.find(id);
      auto newIt = targetLang.commands.find(id);
      if (oldIt == oldLang->commands.end() || newIt == targetLang.commands.end()) return;

      ParsedSpec nativeInfo = parseSpec(newIt->second);
      std::vector<NodePtr> rawArgs;
      for (auto& c : node.children) {
        if (c && !c->isLabelNode() && !c->isIconNode()) {
          rawArgs.push_back(c);
        }
      }
      if (!isShallow) {
        for (auto& arg : rawArgs) {
          if (arg) translateNode(*arg, targetLang, false);
        }
      }

      auto oldParts = parseSpec(oldIt->second).parts;
      std::vector<int> oldInputOrder;
      for (const auto& p : oldParts) {
        int num = parseInputNumber(p);
        if (num > 0) oldInputOrder.push_back(num);
      }

      int highestNumber = 0;
      std::vector<NodePtr> args;
      for (int num : oldInputOrder) {
        if (num > highestNumber) highestNumber = num;
        if (num - 1 < static_cast<int>(rawArgs.size())) {
          args.push_back(rawArgs[num - 1]);
        } else {
          args.push_back(nullptr);
        }
      }

      std::vector<NodePtr> remainingArgs;
      for (std::size_t i = static_cast<std::size_t>(highestNumber); i < rawArgs.size(); ++i) {
        remainingArgs.push_back(rawArgs[i]);
      }

      std::vector<NodePtr> newChildren;
      for (const auto& rawPart : nativeInfo.parts) {
        std::string part = utf8::trimUtf8(rawPart);
        if (part.empty()) continue;
        int num = parseInputNumber(part);
        if (num > 0) {
          if (num - 1 < static_cast<int>(args.size()) && args[num - 1]) {
            newChildren.push_back(args[num - 1]);
          }
        } else if (isIconToken(part) && part.size() > 1 && part[0] == '@') {
          std::string iconName = part.substr(1);
          if (isValidIconName(iconName)) {
            newChildren.push_back(Node::makeIcon(iconName));
          } else {
            newChildren.push_back(Node::makeLabel(part));
          }
        } else {
          newChildren.push_back(Node::makeLabel(part));
        }
      }

      for (std::size_t idx = 0; idx < remainingArgs.size(); ++idx) {
        if (idx == 1 && id == "CONTROL_IF") {
          auto elseIt = targetLang.commands.find("CONTROL_ELSE");
          if (elseIt != targetLang.commands.end()) {
            newChildren.push_back(Node::makeLabel(elseIt->second));
          }
        }
        if (remainingArgs[idx]) {
          newChildren.push_back(remainingArgs[idx]);
        }
      }

      node.children = std::move(newChildren);
      node.info.languageCode = targetLang.code;
      node.info.isRTL = isRtlLanguage(targetLang.code);
      node.info.categoryIsDefault = true;
      return;
    }
    default:
      return;
  }
}

bool translate(Document& doc, std::string_view targetLangCode) {
  const Language* lang = Registry::instance().language(targetLangCode);
  if (!lang) return false;
  for (auto& script : doc.scripts) {
    if (script) translateNode(*script, *lang, false);
  }
  return true;
}

// ============================================================================
// Parser (exact parity with scratchblocks/syntax/syntax.js)
// ============================================================================

namespace {

bool isDefineBlock(const std::vector<NodePtr>& children, const Language& lang) {
  if (children.size() < lang.definePrefix.size()) return false;
  if (children.size() < lang.defineSuffix.size()) return false;

  for (std::size_t i = 0; i < lang.definePrefix.size(); ++i) {
    const auto& child = children[i];
    if (!child || !child->isLabelNode() ||
        minifyHash(child->value) != minifyHash(lang.definePrefix[i])) {
      return false;
    }
  }

  for (std::size_t i = 1; i <= lang.defineSuffix.size(); ++i) {
    const auto& child = children[children.size() - i];
    const auto& defineWord = lang.defineSuffix[lang.defineSuffix.size() - i];
    if (!child || !child->isLabelNode() ||
        minifyHash(child->value) != minifyHash(defineWord)) {
      return false;
    }
  }

  return true;
}

NodePtr paintBlock(
    BlockInfo info,
    std::vector<NodePtr> children,
    const std::vector<std::string>& overrides,
    const std::vector<const Language*>& languages) {
  // Build hash
  std::string words;
  for (std::size_t i = 0; i < children.size(); ++i) {
    if (i > 0) words.push_back(' ');
    const auto& child = children[i];
    if (child->isLabelNode()) {
      words += child->value;
    } else if (child->isIconNode()) {
      words += "@" + child->iconName;
    } else {
      words.push_back('_');
    }
  }
  info.hash = minifyHash(words);

  const Language* matchedLang = nullptr;
  BlockDef matchedType;
  bool hasMatchedType = false;

  bool hasReset = std::find(overrides.begin(), overrides.end(), "reset") != overrides.end();
  if (!hasReset) {
    LookupResult lr;
    if (Registry::instance().lookupHash(info.hash, info, children, languages, lr)) {
      matchedLang = lr.lang;
      matchedType = lr.type;
      hasMatchedType = true;

      info.languageCode = matchedLang->code;
      info.isRTL = isRtlLanguage(matchedLang->code);

      if (matchedType.shape == "ring" ? (info.shape == "reporter") : (info.shape == "stack")) {
        info.shape = matchedType.shape;
      }
      std::string aliased = resolveAliasCategory(matchedType.category);
      info.category = !aliased.empty() ? aliased : matchedType.category;
      info.categoryIsDefault = true;
      if (!matchedType.selector.empty()) info.selector = matchedType.selector;
      if (!matchedType.id.empty()) info.id = matchedType.id;
      info.hasLoopArrow = matchedType.hasLoopArrow;

      if (matchedType.spec == ". . .") {
        children = {Node::makeLabel(". . .")};
      }
    } else {
      // Check define block
      for (const Language* lang : languages) {
        if (!lang || !isDefineBlock(children, *lang)) continue;

        info.shape = "define-hat";
        info.category = "custom";

        std::size_t startIdx = lang->definePrefix.size();
        // Match JS: children.splice(lang.definePrefix.length, children.length - lang.defineSuffix.length)
        std::size_t delCount = std::min(
            children.size() - startIdx,
            children.size() - lang->defineSuffix.size());

        std::vector<NodePtr> rawOutline(
            children.begin() + static_cast<std::ptrdiff_t>(startIdx),
            children.begin() + static_cast<std::ptrdiff_t>(startIdx + delCount));
        children.erase(
            children.begin() + static_cast<std::ptrdiff_t>(startIdx),
            children.begin() + static_cast<std::ptrdiff_t>(startIdx + delCount));

        std::vector<NodePtr> outlineChildren;
        outlineChildren.reserve(rawOutline.size());
        for (auto& child : rawOutline) {
          if (child->isInputNode() && child->isBoolean) {
            BlockInfo argInfo;
            argInfo.shape = "boolean";
            argInfo.argument = "boolean";
            argInfo.category = "custom-arg";
            child = paintBlock(std::move(argInfo), {Node::makeLabel("")}, {}, languages);
          } else if (child->isInputNode() &&
                     (child->inputShape == "string" || child->inputShape == "number")) {
            // Split child.value by / +/g
            std::vector<NodePtr> labels;
            std::size_t pos = 0;
            const std::string& val = child->value;
            while (true) {
              std::size_t sp = val.find(' ', pos);
              if (sp == std::string::npos) {
                labels.push_back(Node::makeLabel(val.substr(pos)));
                break;
              }
              labels.push_back(Node::makeLabel(val.substr(pos, sp - pos)));
              pos = sp;
              while (pos < val.size() && val[pos] == ' ') ++pos;
              if (pos == val.size()) {
                labels.push_back(Node::makeLabel(""));
                break;
              }
            }
            BlockInfo argInfo;
            argInfo.shape = "reporter";
            argInfo.argument = (child->inputShape == "string") ? "string" : "number";
            argInfo.category = "custom-arg";
            child = paintBlock(std::move(argInfo), std::move(labels), {}, languages);
          } else if (child->isBlockNode() && (child->isReporter || child->isBlockBoolean)) {
            if (child->info.categoryIsDefault) {
              child->info.category = "custom-arg";
            }
            child->info.argument = child->isBlockBoolean ? "boolean" : "number";
          }
          outlineChildren.push_back(std::move(child));
        }

        BlockInfo outlineInfo;
        outlineInfo.shape = "outline";
        outlineInfo.category = "custom";
        outlineInfo.categoryIsDefault = true;
        outlineInfo.hasLoopArrow = false;
        auto outline = Node::makeBlock(std::move(outlineInfo), std::move(outlineChildren));
        children.insert(children.begin() + static_cast<std::ptrdiff_t>(startIdx), std::move(outline));
        break;
      }
    }
  }

  applyOverrides(info, overrides);

  if (info.hasLoopArrow) {
    children.push_back(Node::makeIcon("loopArrow"));
  }

  auto block = Node::makeBlock(std::move(info), std::move(children));

  // Image replacement
  if (hasMatchedType && isIconToken(matchedType.spec) && matchedLang) {
    translateNode(*block, *matchedLang, true);
  }

  if (block->info.diff == "+") {
    return Node::makeGlow(block);
  }
  block->diff = block->info.diff;
  return block;
}

// Forward declaration for recursive embedded script parsing
struct LineItem {
  bool isEof = false;
  bool isNL = false;
  NodePtr node;
};

std::vector<NodePtr> parseScripts(const std::function<LineItem()>& getLine);

class LineParser {
 public:
  LineParser(std::string_view code, const std::vector<const Language*>& languages)
      : cps_(utf8::decodeAll(code)), languages_(languages) {
    tok_ = cps_.empty() ? 0 : cps_[0];
  }

  LineItem nextLine() {
    if (eof()) {
      return LineItem{true, false, nullptr};
    }
    NodePtr line = pLine();
    if (!line) {
      return LineItem{false, true, nullptr};
    }
    return LineItem{false, false, std::move(line)};
  }

 private:
  bool eof() const { return index_ >= cps_.size(); }

  void next() {
    ++index_;
    tok_ = (index_ < cps_.size()) ? cps_[index_] : 0;
  }

  uint32_t peek() const {
    return (index_ + 1 < cps_.size()) ? cps_[index_ + 1] : 0;
  }

  uint32_t peekNonWs() const {
    for (std::size_t i = index_ + 1; i < cps_.size(); ++i) {
      if (cps_[i] != ' ') return cps_[i];
    }
    return 0;
  }

  NodePtr makeBlock(std::string shape, std::vector<NodePtr> children, const std::vector<std::string>& overrides) {
    std::size_t hasInputs = 0;
    for (const auto& c : children) {
      if (c && !c->isLabelNode()) ++hasInputs;
    }
    BlockInfo info;
    info.shape = shape;
    info.category = (shape == "reporter" && hasInputs == 0) ? "variables" : "obsolete";
    info.categoryIsDefault = true;
    info.hasLoopArrow = false;
    return paintBlock(std::move(info), std::move(children), overrides, languages_);
  }

  NodePtr makeMenu(std::string shape, std::string value) {
    std::string menu = Registry::instance().lookupDropdown(value, languages_);
    if (menu.empty()) menu = value;
    return Node::makeInput(std::move(shape), std::move(value), std::move(menu));
  }

  struct PartsResult {
    std::vector<NodePtr> children;
    std::vector<std::string> overrides;
  };

  PartsResult pParts(uint32_t end) {
    PartsResult res;
    NodePtr label;
    while (!eof() && tok_ != '\n') {
      // Comparison operator special handling inside `< ... >`
      if ((tok_ == '<' || tok_ == '>') && end == '>' &&
          res.children.size() == 1 && !res.children.back()->isLabelNode()) {
        uint32_t c = peekNonWs();
        if (c == '[' || c == '(' || c == '<' || c == '{') {
          label.reset();
          std::string s;
          utf8::appendCodepoint(s, tok_);
          res.children.push_back(Node::makeLabel(std::move(s)));
          next();
          continue;
        }
      }
      if (end != 0 && tok_ == end) {
        break;
      }
      if (tok_ == '/' && peek() == '/' && end == 0) {
        break;
      }

      if (tok_ == '[') {
        label.reset();
        res.children.push_back(pString());
      } else if (tok_ == '(') {
        label.reset();
        res.children.push_back(pReporter());
      } else if (tok_ == '<') {
        label.reset();
        res.children.push_back(pPredicate());
      } else if (tok_ == '{') {
        label.reset();
        res.children.push_back(pEmbedded());
      } else if (tok_ == ' ' || tok_ == '\t') {
        next();
        label.reset();
      } else if (tok_ == 0x25C2 || tok_ == 0x25B8) { // ◂ or ▸
        res.children.push_back(pIcon());
        label.reset();
      } else if (tok_ == '@') {
        next();
        std::string name;
        while (!eof() && ((tok_ >= 'a' && tok_ <= 'z') || (tok_ >= 'A' && tok_ <= 'Z'))) {
          name.push_back(static_cast<char>(tok_));
          next();
        }
        if (name == "cloud") {
          res.children.push_back(Node::makeLabel("\xE2\x98\x81")); // ☁
        } else if (isValidIconName(name)) {
          res.children.push_back(Node::makeIcon(name));
        } else {
          res.children.push_back(Node::makeLabel("@" + name));
        }
        label.reset();
      } else {
        if (tok_ == '\\') {
          next(); // escape character; falls through to ':' check (matches JS switch fallthrough!)
          if (eof()) break;
        }
        if (tok_ == ':' && peek() == ':') {
          res.overrides = pOverrides(end);
          return res;
        }
        if (!label) {
          label = Node::makeLabel("");
          res.children.push_back(label);
        }
        utf8::appendCodepoint(label->value, tok_);
        next();
      }
    }
    return res;
  }

  NodePtr pString() {
    next(); // '['
    std::string s;
    bool escapeV = false;
    bool escaped = (!eof() && tok_ == '\\');
    while (!eof() && tok_ != ']' && tok_ != '\n') {
      if (tok_ == '\\') {
        next();
        if (tok_ == 'v') {
          escapeV = true;
        }
        if (eof()) break;
      } else {
        escapeV = false;
      }
      utf8::appendCodepoint(s, tok_);
      next();
    }
    if (!eof() && tok_ == ']') {
      next();
    }
    if (!escaped && isHexColor(s)) {
      return Node::makeInput("color", std::move(s));
    }
    if (!escapeV && s.size() >= 2 && s[s.size() - 2] == ' ' && s[s.size() - 1] == 'v') {
      return makeMenu("dropdown", s.substr(0, s.size() - 2));
    }
    return Node::makeInput("string", std::move(s));
  }

  NodePtr pBlock(uint32_t end = 0) {
    auto parts = pParts(end);
    if (!eof() && tok_ == '\n') {
      sawNL_ = true;
      next();
    }
    if (parts.children.empty() && parts.overrides.empty()) {
      return nullptr;
    }

    // Standalone reporters/booleans/rings
    if (parts.children.size() == 1 && parts.overrides.empty()) {
      const auto& child = parts.children[0];
      if (child && child->isBlockNode() &&
          (child->isReporter || child->isBlockBoolean || child->isRing)) {
        return child;
      }
    }

    return makeBlock("stack", std::move(parts.children), parts.overrides);
  }

  NodePtr pReporter() {
    next(); // '('
    bool escaped = (!eof() && tok_ == '\\');

    // Empty number-dropdown: "( v)"
    if (!eof() && tok_ == ' ') {
      next();
      if (!eof() && tok_ == 'v' && peek() == ')') {
        next();
        next();
        return Node::makeInput("number-dropdown", "");
      }
    }

    auto parts = pParts(')');
    if (!eof() && tok_ == ')') {
      next();
    }

    if (parts.children.empty() && parts.overrides.empty()) {
      return Node::makeInput("number", "");
    }

    if (parts.children.size() == 1 && parts.overrides.empty() && parts.children[0]->isLabelNode()) {
      const std::string& val = parts.children[0]->value;
      bool isNum = true;
      for (char c : val) {
        if (!((c >= '0' && c <= '9') || c == 'e' || c == '.' || c == '-')) {
          isNum = false;
          break;
        }
      }
      if (isNum) {
        return Node::makeInput("number", val);
      }
      if (!escaped && isHexColor(val)) {
        return Node::makeInput("color", val);
      }
    }

    if (parts.children.size() > 1 && parts.overrides.empty()) {
      bool allLabels = true;
      for (const auto& c : parts.children) {
        if (!c->isLabelNode()) {
          allLabels = false;
          break;
        }
      }
      if (allLabels && parts.children.back()->value == "v") {
        parts.children.pop_back();
        std::string val;
        for (std::size_t i = 0; i < parts.children.size(); ++i) {
          if (i > 0) val.push_back(' ');
          val += parts.children[i]->value;
        }
        return makeMenu("number-dropdown", std::move(val));
      }
    }

    auto block = makeBlock("reporter", std::move(parts.children), parts.overrides);

    // Rings
    if (block && block->isBlockNode() && block->info.shape == "ring" && !block->children.empty()) {
      const auto& first = block->children[0];
      if (first && first->isInputNode() && first->inputShape == "number" && first->value.empty()) {
        block->children[0] = Node::makeInput("reporter");
      } else if ((first && first->isScriptNode() && first->isEmpty) ||
                 (first && first->isBlockNode() && first->children.empty())) {
        block->children[0] = Node::makeInput("stack");
      }
    }

    return block;
  }

  NodePtr pPredicate() {
    next(); // '<'
    auto parts = pParts('>');
    if (!eof() && tok_ == '>') {
      next();
    }
    if (parts.children.empty() && parts.overrides.empty()) {
      return Node::makeInput("boolean");
    }
    return makeBlock("boolean", std::move(parts.children), parts.overrides);
  }

  NodePtr pEmbedded() {
    next(); // '{'
    sawNL_ = false;
    auto f = [this]() -> LineItem {
      while (!eof() && tok_ != '}') {
        auto block = pBlock('}');
        if (block) {
          return LineItem{false, false, std::move(block)};
        }
      }
      return LineItem{true, false, nullptr};
    };
    auto scripts = parseScripts(f);
    std::vector<NodePtr> blocks;
    for (const auto& s : scripts) {
      if (s) {
        for (const auto& b : s->blocks) {
          blocks.push_back(b);
        }
      }
    }
    if (!eof() && tok_ == '}') {
      next();
    }
    if (!sawNL_) {
      if (!blocks.empty()) return blocks[0];
      return makeBlock("stack", {}, {});
    }
    return Node::makeScript(std::move(blocks));
  }

  NodePtr pIcon() {
    uint32_t c = tok_;
    next();
    if (c == 0x25B8) return Node::makeIcon("addInput"); // ▸
    if (c == 0x25C2) return Node::makeIcon("delInput"); // ◂
    return nullptr;
  }

  std::vector<std::string> pOverrides(uint32_t end) {
    next(); // ':'
    next(); // ':'
    std::vector<std::string> overrides;
    std::string cur;
    while (!eof() && tok_ != '\n' && (end == 0 || tok_ != end)) {
      if (tok_ == ' ') {
        if (!cur.empty()) {
          overrides.push_back(std::move(cur));
          cur.clear();
        }
      } else if (tok_ == '/' && peek() == '/') {
        break;
      } else {
        utf8::appendCodepoint(cur, tok_);
      }
      next();
    }
    if (!cur.empty()) {
      overrides.push_back(std::move(cur));
    }
    return overrides;
  }

  NodePtr pComment(uint32_t end = 0) {
    next(); // '/'
    next(); // '/'
    std::string comment;
    while (!eof() && tok_ != '\n' && (end == 0 || tok_ != end)) {
      utf8::appendCodepoint(comment, tok_);
      next();
    }
    if (!eof() && tok_ == '\n') {
      next();
    }
    return Node::makeComment(std::move(comment), true);
  }

  NodePtr pLine() {
    std::string diff;
    if (!eof() && (tok_ == '+' || tok_ == '-')) {
      diff.push_back(static_cast<char>(tok_));
      next();
    }
    auto block = pBlock();
    if (!eof() && tok_ == '/' && peek() == '/') {
      auto comment = pComment();
      bool hasBlock = block && block->isBlockNode() && !block->children.empty();
      if (!hasBlock && block && block->isGlowNode()) {
        hasBlock = true;
      }
      comment->commentHasBlock = hasBlock;
      if (!hasBlock) {
        return comment;
      }
      block->comment = comment;
    }
    if (block) {
      block->diff = diff;
    }
    return block;
  }

  std::vector<uint32_t> cps_;
  std::size_t index_ = 0;
  uint32_t tok_ = 0;
  bool sawNL_ = false;
  const std::vector<const Language*>& languages_;
};

std::vector<NodePtr> parseScripts(const std::function<LineItem()>& getLine) {
  LineItem line = getLine();
  auto next = [&]() { line = getLine(); };

  std::function<NodePtr()> pLineFn;
  std::function<std::vector<NodePtr>()> pMouthFn;

  pMouthFn = [&]() -> std::vector<NodePtr> {
    std::vector<NodePtr> blocks;
    while (!line.isEof) {
      if (line.isNL) {
        next();
        continue;
      }
      if (!line.node || !line.node->isCommand) {
        return blocks;
      }
      auto b = pLineFn();
      bool isGlow = (b && b->diff == "+");
      if (isGlow) b->diff.clear();

      if (isGlow) {
        std::vector<NodePtr> glowChildren;
        if (!blocks.empty() && blocks.back()->isGlowNode()) {
          auto last = blocks.back();
          blocks.pop_back();
          if (last->glowChild && last->glowChild->isScriptNode()) {
            glowChildren = last->glowChild->blocks;
          } else if (last->glowChild) {
            glowChildren.push_back(last->glowChild);
          }
        }
        glowChildren.push_back(b);
        blocks.push_back(Node::makeGlow(Node::makeScript(std::move(glowChildren))));
      } else {
        blocks.push_back(b);
      }
    }
    return blocks;
  };

  pLineFn = [&]() -> NodePtr {
    auto b = line.node;
    next();
    if (b && b->hasScript) {
      while (true) {
        auto blocks = pMouthFn();
        b->children.push_back(Node::makeScript(std::move(blocks)));
        if (!line.isEof && !line.isNL && line.node && line.node->isElse) {
          for (const auto& child : line.node->children) {
            b->children.push_back(child);
          }
          next();
          continue;
        }
        if (!line.isEof && !line.isNL && line.node && line.node->isEnd) {
          next();
        }
        break;
      }
    }
    return b;
  };

  // pFile
  while (!line.isEof && line.isNL) next();
  std::vector<NodePtr> scripts;
  while (!line.isEof) {
    std::vector<NodePtr> blocks;
    while (!line.isEof && !line.isNL) {
      auto b = pLineFn();
      if (!b) continue;
      bool isGlow = (b->diff == "+");
      if (isGlow) b->diff.clear();

      if (b->isElse || b->isEnd) {
        BlockInfo stackInfo = b->info;
        stackInfo.shape = "stack";
        b = Node::makeBlock(std::move(stackInfo), b->children);
      }

      if (isGlow) {
        std::vector<NodePtr> glowChildren;
        if (!blocks.empty() && blocks.back()->isGlowNode()) {
          auto last = blocks.back();
          blocks.pop_back();
          if (last->glowChild && last->glowChild->isScriptNode()) {
            glowChildren = last->glowChild->blocks;
          } else if (last->glowChild) {
            glowChildren.push_back(last->glowChild);
          }
        }
        glowChildren.push_back(b);
        blocks.push_back(Node::makeGlow(Node::makeScript(std::move(glowChildren))));
      } else if (b->isHat) {
        if (!blocks.empty()) {
          scripts.push_back(Node::makeScript(std::move(blocks)));
          blocks.clear();
        }
        blocks.push_back(b);
      } else if (b->isFinal) {
        blocks.push_back(b);
        break;
      } else if (b->isCommand) {
        blocks.push_back(b);
      } else {
        // reporter, predicate, comment, etc.
        if (!blocks.empty()) {
          scripts.push_back(Node::makeScript(std::move(blocks)));
          blocks.clear();
        }
        scripts.push_back(Node::makeScript({b}));
        break;
      }
    }
    if (!blocks.empty()) {
      scripts.push_back(Node::makeScript(std::move(blocks)));
    }
    while (!line.isEof && line.isNL) next();
  }
  return scripts;
}

void eachBlock(const NodePtr& x, const std::function<void(Node&)>& cb) {
  if (!x) return;
  if (x->isScriptNode()) {
    for (auto& b : x->blocks) {
      eachBlock(b, cb);
      if (b) cb(*b);
    }
  } else if (x->isBlockNode()) {
    for (auto& c : x->children) {
      eachBlock(c, cb);
      if (c) cb(*c);
    }
  } else if (x->isGlowNode()) {
    eachBlock(x->glowChild, cb);
  }
}

const std::unordered_map<std::string_view, std::size_t> kListBlocks = {
    {"append:toList:", 1},
    {"deleteLine:ofList:", 1},
    {"insert:at:ofList:", 2},
    {"setLine:ofList:to:", 1},
    {"showList:", 0},
    {"hideList:", 0},
};

struct CustomBlockMeta {
  std::string spec;
  std::vector<std::string> names;
};

void recogniseStuff(std::vector<NodePtr>& scripts) {
  std::unordered_map<std::string, CustomBlockMeta> customBlocksByHash;
  std::unordered_set<std::string> listNames;

  for (auto& script : scripts) {
    std::unordered_set<std::string> customArgs;
    eachBlock(script, [&](Node& block) {
      if (!block.isBlockNode()) return;

      if (block.info.shape == "define-hat" || block.info.shape == "define-cat") {
        NodePtr outline;
        for (const auto& c : block.children) {
          if (c && c->isBlockNode() && c->isOutline) {
            outline = c;
            break;
          }
        }
        if (!outline) return;

        std::vector<std::string> names;
        std::vector<std::string> parts;
        for (const auto& child : outline->children) {
          if (child->isLabelNode()) {
            std::string cleaned;
            for (char ch : child->value) {
              if (ch != '%') cleaned.push_back(ch);
            }
            parts.push_back(std::move(cleaned));
          } else if (child->isBlockNode()) {
            if (child->info.argument.empty()) return;
            if (child->info.argument == "number") parts.push_back("%n");
            else if (child->info.argument == "string") parts.push_back("%s");
            else if (child->info.argument == "boolean") parts.push_back("%b");
            std::string name = blockName(*child);
            names.push_back(name);
            customArgs.insert(name);
          }
        }
        std::string spec;
        for (std::size_t i = 0; i < parts.size(); ++i) {
          if (i > 0) spec.push_back(' ');
          spec += parts[i];
        }
        std::string hash = hashSpec(spec);
        if (customBlocksByHash.find(hash) == customBlocksByHash.end()) {
          customBlocksByHash[hash] = CustomBlockMeta{spec, names};
        }
        block.info.id = "PROCEDURES_DEFINITION";
        block.info.selector = "procDef";
        block.info.call = spec;
        block.info.names = names;
        block.info.category = "custom";
      } else if (block.info.categoryIsDefault && (block.isReporter || block.isBlockBoolean)) {
        std::string name = blockName(block);
        if (!name.empty() && customArgs.count(name)) {
          block.info.category = "custom-arg";
          block.info.categoryIsDefault = false;
          block.info.selector = "getParam";
        }
      } else {
        auto it = kListBlocks.find(block.info.selector);
        if (it != kListBlocks.end()) {
          std::size_t argIndex = it->second;
          std::vector<NodePtr> inputs;
          for (const auto& c : block.children) {
            if (c && !c->isLabelNode()) inputs.push_back(c);
          }
          if (argIndex < inputs.size() && inputs[argIndex]->isInputNode()) {
            listNames.insert(inputs[argIndex]->value);
          }
        }
      }
    });
  }

  for (auto& script : scripts) {
    eachBlock(script, [&](Node& block) {
      if (!block.isBlockNode()) return;
      if (block.info.categoryIsDefault && block.info.category == "obsolete") {
        auto it = customBlocksByHash.find(block.info.hash);
        if (it != customBlocksByHash.end()) {
          block.info.id = "PROCEDURES_CALL";
          block.info.selector = "call";
          block.info.call = it->second.spec;
          block.info.names = it->second.names;
          block.info.category = "custom";
        }
        return;
      }

      if (block.isReporter && block.info.category == "variables" && block.info.categoryIsDefault) {
        block.info.selector = "readVariable";
        std::string name = blockName(block);
        if (!name.empty() && listNames.count(name)) {
          block.info.category = "list";
          block.info.categoryIsDefault = false;
          block.info.selector = "contentsOfList:";
        }
      }
    });
  }
}

void replaceHtmlEntities(std::string& s) {
  std::size_t pos = 0;
  while ((pos = s.find("&lt;", pos)) != std::string::npos) {
    s.replace(pos, 4, "<");
    pos += 1;
  }
  pos = 0;
  while ((pos = s.find("&gt;", pos)) != std::string::npos) {
    s.replace(pos, 4, ">");
    pos += 1;
  }
}

} // namespace

std::shared_ptr<Document> parse(std::string_view codeView, const ParseOptions& options) {
  std::string code(codeView);
  replaceHtmlEntities(code);
  if (options.inlineMode) {
    for (char& c : code) {
      if (c == '\n') c = ' ';
    }
  }

  std::vector<const Language*> langs;
  const auto& reg = Registry::instance();
  if (options.languages.empty()) {
    langs.push_back(reg.language("en"));
  } else {
    for (const auto& lc : options.languages) {
      const Language* l = reg.language(lc);
      if (l) langs.push_back(l);
    }
    if (langs.empty()) {
      langs.push_back(reg.language("en"));
    }
  }

  LineParser lp(code, langs);
  auto scripts = parseScripts([&]() { return lp.nextLine(); });
  recogniseStuff(scripts);

  auto doc = std::make_shared<Document>();
  doc->scripts = std::move(scripts);
  return doc;
}

// ============================================================================
// JSON serialization / deserialization for AST interoperability
// ============================================================================

namespace {

json::Value nodeToJsonValue(const Node& n) {
  json::Value obj = json::Value::object();
  switch (n.kind) {
    case NodeKind::Label:
      obj.set("type", json::Value::string("Label"));
      obj.set("value", json::Value::string(n.value));
      obj.set("cls", json::Value::string(n.cls));
      break;
    case NodeKind::Icon:
      obj.set("type", json::Value::string("Icon"));
      obj.set("name", json::Value::string(n.iconName));
      break;
    case NodeKind::Input:
      obj.set("type", json::Value::string("Input"));
      obj.set("shape", json::Value::string(n.inputShape));
      obj.set("value", json::Value::string(n.value));
      if (!n.menu.empty()) obj.set("menu", json::Value::string(n.menu));
      break;
    case NodeKind::Block: {
      obj.set("type", json::Value::string("Block"));
      json::Value info = json::Value::object();
      info.set("shape", json::Value::string(n.info.shape));
      info.set("category", json::Value::string(n.info.category));
      info.set("categoryIsDefault", json::Value::boolean(n.info.categoryIsDefault));
      info.set("shapeIsDefault", json::Value::boolean(n.info.shapeIsDefault));
      info.set("hasLoopArrow", json::Value::boolean(n.info.hasLoopArrow));
      if (n.info.isReset) info.set("isReset", json::Value::boolean(true));
      if (n.info.isRTL) info.set("isRTL", json::Value::boolean(true));
      if (!n.info.id.empty()) info.set("id", json::Value::string(n.info.id));
      if (!n.info.selector.empty()) info.set("selector", json::Value::string(n.info.selector));
      if (!n.info.hash.empty()) info.set("hash", json::Value::string(n.info.hash));
      if (!n.info.color.empty()) info.set("color", json::Value::string(n.info.color));
      if (!n.info.diff.empty()) info.set("diff", json::Value::string(n.info.diff));
      if (!n.info.argument.empty()) info.set("argument", json::Value::string(n.info.argument));
      if (!n.info.call.empty()) info.set("call", json::Value::string(n.info.call));
      if (!n.info.names.empty()) {
        json::Value names = json::Value::array();
        for (const auto& nm : n.info.names) names.push(json::Value::string(nm));
        info.set("names", std::move(names));
      }
      if (!n.info.languageCode.empty()) info.set("language", json::Value::string(n.info.languageCode));
      obj.set("info", std::move(info));

      json::Value children = json::Value::array();
      for (const auto& c : n.children) {
        if (c) children.push(nodeToJsonValue(*c));
      }
      obj.set("children", std::move(children));
      if (n.comment) obj.set("comment", nodeToJsonValue(*n.comment));
      if (!n.diff.empty()) obj.set("diff", json::Value::string(n.diff));
      break;
    }
    case NodeKind::Comment:
      obj.set("type", json::Value::string("Comment"));
      obj.set("value", json::Value::string(n.label ? n.label->value : ""));
      obj.set("hasBlock", json::Value::boolean(n.commentHasBlock));
      break;
    case NodeKind::Glow:
      obj.set("type", json::Value::string("Glow"));
      if (n.glowChild) obj.set("child", nodeToJsonValue(*n.glowChild));
      break;
    case NodeKind::Script: {
      obj.set("type", json::Value::string("Script"));
      json::Value blocks = json::Value::array();
      for (const auto& b : n.blocks) {
        if (b) blocks.push(nodeToJsonValue(*b));
      }
      obj.set("blocks", std::move(blocks));
      break;
    }
  }
  return obj;
}

NodePtr nodeFromJsonValue(const json::Value& v) {
  if (!v.isObject()) return nullptr;
  std::string type = v.getString("type");
  if (type == "Label") {
    return Node::makeLabel(v.getString("value"), v.getString("cls"));
  }
  if (type == "Icon") {
    return Node::makeIcon(v.getString("name"));
  }
  if (type == "Input") {
    return Node::makeInput(v.getString("shape", "string"), v.getString("value"), v.getString("menu"));
  }
  if (type == "Comment") {
    return Node::makeComment(v.getString("value"), v.getBool("hasBlock", false));
  }
  if (type == "Glow") {
    const auto* c = v.get("child");
    return c ? Node::makeGlow(nodeFromJsonValue(*c)) : nullptr;
  }
  if (type == "Script") {
    std::vector<NodePtr> blocks;
    if (const auto* arr = v.get("blocks"); arr && arr->isArray()) {
      for (const auto& item : arr->arrVal) {
        auto b = nodeFromJsonValue(item);
        if (b) blocks.push_back(std::move(b));
      }
    }
    return Node::makeScript(std::move(blocks));
  }
  if (type == "Block") {
    BlockInfo info;
    if (const auto* iv = v.get("info"); iv && iv->isObject()) {
      info.shape = iv->getString("shape", "stack");
      info.category = iv->getString("category", "obsolete");
      info.categoryIsDefault = iv->getBool("categoryIsDefault", true);
      info.shapeIsDefault = iv->getBool("shapeIsDefault", true);
      info.hasLoopArrow = iv->getBool("hasLoopArrow", false);
      info.isReset = iv->getBool("isReset", false);
      info.isRTL = iv->getBool("isRTL", false);
      info.id = iv->getString("id");
      info.selector = iv->getString("selector");
      info.hash = iv->getString("hash");
      info.color = iv->getString("color");
      info.diff = iv->getString("diff");
      info.argument = iv->getString("argument");
      info.call = iv->getString("call");
      info.languageCode = iv->getString("language");
      if (const auto* names = iv->get("names"); names && names->isArray()) {
        for (const auto& nm : names->arrVal) {
          if (nm.isString()) info.names.push_back(nm.strVal);
        }
      }
    }
    std::vector<NodePtr> children;
    if (const auto* arr = v.get("children"); arr && arr->isArray()) {
      for (const auto& item : arr->arrVal) {
        auto c = nodeFromJsonValue(item);
        if (c) children.push_back(std::move(c));
      }
    }
    NodePtr comment;
    if (const auto* cv = v.get("comment")) {
      comment = nodeFromJsonValue(*cv);
    }
    auto blk = Node::makeBlock(std::move(info), std::move(children), std::move(comment));
    blk->diff = v.getString("diff");
    return blk;
  }
  return nullptr;
}

} // namespace

std::string documentToJson(const Document& doc) {
  json::Value root = json::Value::object();
  root.set("type", json::Value::string("Document"));
  json::Value scripts = json::Value::array();
  for (const auto& s : doc.scripts) {
    if (s) scripts.push(nodeToJsonValue(*s));
  }
  root.set("scripts", std::move(scripts));
  return json::stringify(root);
}

std::shared_ptr<Document> documentFromJson(std::string_view jsonText, std::string* errorOut) {
  json::Value root;
  if (!json::parse(jsonText, root, errorOut)) {
    return nullptr;
  }
  if (!root.isObject()) {
    if (errorOut) *errorOut = "Document JSON must be an object";
    return nullptr;
  }
  auto doc = std::make_shared<Document>();
  if (const auto* arr = root.get("scripts"); arr && arr->isArray()) {
    for (const auto& item : arr->arrVal) {
      auto s = nodeFromJsonValue(item);
      if (s && s->isScriptNode()) {
        doc->scripts.push_back(std::move(s));
      }
    }
  }
  return doc;
}

// Public language API wrappers
bool loadLanguageJson(std::string_view code, std::string_view jsonText, std::string* errorOut) {
  return Registry::instance().loadLanguageJson(code, jsonText, errorOut);
}

bool hasLanguage(std::string_view code) {
  return Registry::instance().language(code) != nullptr;
}

std::vector<std::string> loadedLanguageCodes() {
  return Registry::instance().languageCodes();
}

} // namespace xyo::render
