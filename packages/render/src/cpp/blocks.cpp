#include "blocks.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <unordered_set>

#include "generated_commands.hpp"
#include "json.hpp"
#include "utf8.hpp"

namespace xyo::render {

namespace {

const std::unordered_map<std::string_view, std::string_view> kMovedExtensions = {
    {"pen", "pen"},
    {"video", "sensing"},
    {"music", "sound"},
};

const std::unordered_set<std::string_view> kExtensions = {
    "pen",
    "video",
    "music",
    "faceSensing",
    "tts",
    "translate",
    "microbit",
    "gdxfor",
    "wedo",
    "makeymakey",
    "ev3",
    "boost",
};

const std::unordered_map<std::string_view, std::string_view> kAliasExtensions = {
    {"wedo2", "wedo"},
    {"text2speech", "tts"},
};

const std::unordered_map<std::string_view, std::string_view> kAliasCategories = {
    {"gray", "grey"},
    {"other", "grey"},
};

const std::unordered_set<std::string_view> kOverrideCategories = {
    "motion",     "looks",     "sound",      "variables",   "list",
    "events",     "control",   "sensing",    "operators",   "custom",
    "custom-arg", "extension", "grey",       "obsolete",
    "pen",        "video",     "music",      "faceSensing", "tts",
    "translate",  "microbit",  "gdxfor",     "wedo",        "makeymakey",
    "ev3",        "boost",     "wedo2",      "text2speech",
};

const std::unordered_set<std::string_view> kOverrideShapes = {
    "hat", "cap", "stack", "boolean", "reporter", "ring", "cat",
};

const std::unordered_set<std::string_view> kRtlLanguages = {
    "ar", "ckb", "fa", "he",
};

const std::unordered_map<std::string_view, std::string_view> kUnicodeIcons = {
    {"@greenFlag", "\xE2\x9A\x91"},  // ⚑
    {"@turnRight", "\xE2\x86\xBB"},  // ↻
    {"@turnLeft", "\xE2\x86\xBA"},   // ↺
    {"@addInput", "\xE2\x96\xB8"},   // ▸
    {"@delInput", "\xE2\x97\x82"},   // ◂
};

const std::unordered_set<std::string_view> kValidIcons = {
    "greenFlag", "stopSign", "turnLeft", "turnRight",
    "loopArrow", "addInput", "delInput", "list",
};

inline bool isAsciiAlnum(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

inline bool isAsciiAlpha(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

inline bool isHexDigit(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

// Match /%[a-zA-Z0-9](?:\.[a-zA-Z0-9]+)?/ at s[pos], returning length or 0.
std::size_t matchInputAt(std::string_view s, std::size_t pos) {
  if (pos + 1 >= s.size() || s[pos] != '%') return 0;
  if (!isAsciiAlnum(s[pos + 1])) return 0;
  std::size_t end = pos + 2;
  if (end + 1 < s.size() && s[end] == '.' && isAsciiAlnum(s[end + 1])) {
    end += 2;
    while (end < s.size() && isAsciiAlnum(s[end])) ++end;
  }
  return end - pos;
}

// Match /@[a-zA-Z]+/ at s[pos], returning length or 0.
std::size_t matchIconAt(std::string_view s, std::size_t pos) {
  if (pos + 1 >= s.size() || s[pos] != '@') return 0;
  if (!isAsciiAlpha(s[pos + 1])) return 0;
  std::size_t end = pos + 2;
  while (end < s.size() && isAsciiAlpha(s[end])) ++end;
  return end - pos;
}

void replaceAll(std::string& s, std::string_view from, std::string_view to) {
  if (from.empty()) return;
  std::size_t pos = 0;
  while ((pos = s.find(from, pos)) != std::string::npos) {
    s.replace(pos, from.size(), to);
    pos += to.size();
  }
}

void replaceFirst(std::string& s, std::string_view from, std::string_view to) {
  if (from.empty()) return;
  std::size_t pos = s.find(from);
  if (pos != std::string::npos) {
    s.replace(pos, from.size(), to);
  }
}

bool matchDropdownAgainstList(const std::vector<NodePtr>& children, const std::vector<std::string>& items) {
  for (const auto& child : children) {
    if (child && child->isInputNode() && child->inputShape == "dropdown") {
      std::string childHash = minifyHash(child->value);
      for (const auto& item : items) {
        if (minifyHash(item) == childHash) {
          return true;
        }
      }
    }
  }
  return false;
}

} // namespace

bool isHexColor(std::string_view s) {
  if (s.size() != 4 && s.size() != 7) return false;
  if (s[0] != '#') return false;
  for (std::size_t i = 1; i < s.size(); ++i) {
    if (!isHexDigit(s[i])) return false;
  }
  return true;
}

bool isValidIconName(std::string_view name) {
  return kValidIcons.find(name) != kValidIcons.end();
}

bool isRtlLanguage(std::string_view code) {
  return kRtlLanguages.find(code) != kRtlLanguages.end();
}

bool isExtensionCategory(std::string_view cat) {
  return kExtensions.find(cat) != kExtensions.end();
}

std::string resolveAliasExtension(std::string_view cat) {
  auto it = kAliasExtensions.find(cat);
  return it != kAliasExtensions.end() ? std::string(it->second) : std::string(cat);
}

std::string resolveMovedExtension(std::string_view cat) {
  auto it = kMovedExtensions.find(cat);
  return it != kMovedExtensions.end() ? std::string(it->second) : std::string();
}

std::string resolveAliasCategory(std::string_view cat) {
  auto it = kAliasCategories.find(cat);
  return it != kAliasCategories.end() ? std::string(it->second) : std::string();
}

std::string_view unicodeIconFor(std::string_view atName) {
  auto it = kUnicodeIcons.find(atName);
  return it != kUnicodeIcons.end() ? it->second : std::string_view{};
}

bool isInputToken(std::string_view part) {
  for (std::size_t i = 0; i < part.size(); ++i) {
    if (matchInputAt(part, i) > 0) return true;
  }
  return false;
}

bool isIconToken(std::string_view part) {
  for (std::size_t i = 0; i < part.size(); ++i) {
    if (matchIconAt(part, i) > 0) return true;
  }
  return false;
}

int parseInputNumber(std::string_view part) {
  for (std::size_t i = 0; i + 1 < part.size(); ++i) {
    if (part[i] == '%' && part[i + 1] >= '0' && part[i + 1] <= '9') {
      int val = 0;
      std::size_t j = i + 1;
      while (j < part.size() && part[j] >= '0' && part[j] <= '9') {
        val = val * 10 + (part[j] - '0');
        ++j;
      }
      return val;
    }
  }
  return 0;
}

// Equivalent to JS: spec.split(/(%[a-zA-Z0-9](?:\.[a-zA-Z0-9]+)?)|(@[a-zA-Z]+)| +/g).filter(x => x)
std::vector<std::string> splitSpecParts(std::string_view spec) {
  std::vector<std::string> parts;
  std::string current;
  std::size_t i = 0;
  while (i < spec.size()) {
    if (spec[i] == ' ') {
      if (!current.empty()) {
        parts.push_back(std::move(current));
        current.clear();
      }
      while (i < spec.size() && spec[i] == ' ') ++i;
      continue;
    }
    std::size_t mIn = matchInputAt(spec, i);
    if (mIn > 0) {
      if (!current.empty()) {
        parts.push_back(std::move(current));
        current.clear();
      }
      parts.emplace_back(spec.substr(i, mIn));
      i += mIn;
      continue;
    }
    std::size_t mIc = matchIconAt(spec, i);
    if (mIc > 0) {
      if (!current.empty()) {
        parts.push_back(std::move(current));
        current.clear();
      }
      parts.emplace_back(spec.substr(i, mIc));
      i += mIc;
      continue;
    }
    current.push_back(spec[i]);
    ++i;
  }
  if (!current.empty()) {
    parts.push_back(std::move(current));
  }
  return parts;
}

std::string minifyHash(std::string_view hash) {
  // 1. replace(/_/g, " _ ")
  std::string s;
  s.reserve(hash.size() + 8);
  for (char c : hash) {
    if (c == '_') {
      s += " _ ";
    } else {
      s.push_back(c);
    }
  }
  // 2. replace(/ +/g, " ")
  {
    std::string collapsed;
    collapsed.reserve(s.size());
    bool inSpace = false;
    for (char c : s) {
      if (c == ' ') {
        if (!inSpace) {
          collapsed.push_back(' ');
          inSpace = true;
        }
      } else {
        inSpace = false;
        collapsed.push_back(c);
      }
    }
    s = std::move(collapsed);
  }
  // 3. replace(/[,%?:]/g, "")
  {
    std::string filtered;
    filtered.reserve(s.size());
    for (char c : s) {
      if (c != ',' && c != '%' && c != '?' && c != ':') {
        filtered.push_back(c);
      }
    }
    s = std::move(filtered);
  }
  // 4. German umlauts / eszett
  replaceAll(s, "\xC3\x9F", "ss"); // ß
  replaceAll(s, "\xC3\xA4", "a");  // ä
  replaceAll(s, "\xC3\xB6", "o");  // ö
  replaceAll(s, "\xC3\xBC", "u");  // ü
  // 5. replace(". . .", "...")
  replaceFirst(s, ". . .", "...");
  // 6. replace(/^…$/, "...")
  if (s == "\xE2\x80\xA6") {
    s = "...";
  }
  // 7. trim().toLowerCase()
  s = utf8::trimUtf8(s);
  s = utf8::toLowerUtf8(s);
  return s;
}

std::string hashSpec(std::string_view spec) {
  // spec.replace(inputPatGlobal, " _ ")
  std::string replaced;
  replaced.reserve(spec.size() + 8);
  std::size_t i = 0;
  while (i < spec.size()) {
    std::size_t m = matchInputAt(spec, i);
    if (m > 0) {
      replaced += " _ ";
      i += m;
    } else {
      replaced.push_back(spec[i]);
      ++i;
    }
  }
  return minifyHash(replaced);
}

ParsedSpec parseSpec(std::string_view spec) {
  ParsedSpec ps;
  ps.spec = std::string(spec);
  ps.parts = splitSpecParts(spec);
  for (const auto& p : ps.parts) {
    if (isInputToken(p)) {
      ps.inputs.push_back(p);
    }
  }
  ps.hash = hashSpec(spec);
  return ps;
}

std::string blockName(const Node& block) {
  std::string out;
  for (std::size_t i = 0; i < block.children.size(); ++i) {
    const auto& child = block.children[i];
    if (!child || !child->isLabelNode()) {
      return {};
    }
    if (i > 0) out.push_back(' ');
    out += child->value;
  }
  return out;
}

void applyOverrides(BlockInfo& info, const std::vector<std::string>& overrides) {
  for (const auto& name : overrides) {
    if (isHexColor(name)) {
      info.color = name;
      info.category.clear();
      info.categoryIsDefault = false;
    } else {
      std::string aliased = resolveAliasCategory(name);
      if (!aliased.empty() && kOverrideCategories.find(aliased) != kOverrideCategories.end()) {
        info.category = aliased;
        info.categoryIsDefault = false;
      } else if (kOverrideCategories.find(name) != kOverrideCategories.end()) {
        info.category = name;
        info.categoryIsDefault = false;
      } else if (name == "cat" && info.shape == "define-hat") {
        info.shape = "define-cat";
        info.shapeIsDefault = false;
      } else if (kOverrideShapes.find(name) != kOverrideShapes.end()) {
        info.shape = name;
        info.shapeIsDefault = false;
      } else if (name == "loop") {
        info.hasLoopArrow = true;
      } else if (name == "+" || name == "-") {
        info.diff = name;
      } else if (name == "reset") {
        info.categoryIsDefault = false;
        info.isReset = true;
      }
    }
  }
}

// ============================================================================
// Registry
// ============================================================================

Registry& Registry::instance() {
  static Registry reg;
  return reg;
}

Registry::Registry() {
  initCommands();
  initEnglish();
}

void Registry::initCommands() {
  allBlocks_.reserve(kScratchCommandCount);
  for (std::size_t i = 0; i < kScratchCommandCount; ++i) {
    const auto& raw = kScratchCommands[i];
    BlockDef def;
    def.id = std::string(raw.id);
    def.spec = std::string(raw.spec);
    def.parts = splitSpecParts(raw.spec);
    def.selector = std::string(raw.selector);
    def.shape = std::string(raw.shape);
    def.category = std::string(raw.category);
    def.hasLoopArrow = raw.hasLoopArrow;
    allBlocks_.push_back(std::move(def));
  }
  for (const auto& def : allBlocks_) {
    blocksById_[def.id] = &def;
  }
}

void Registry::initEnglish() {
  auto lang = std::make_unique<Language>();
  lang->code = "en";
  lang->name = "English";

  lang->aliasesList = {
      {"turn ccw %1 degrees", "MOTION_TURNLEFT"},
      {"turn left %1 degrees", "MOTION_TURNLEFT"},
      {"turn cw %1 degrees", "MOTION_TURNRIGHT"},
      {"turn right %1 degrees", "MOTION_TURNRIGHT"},
      {"when flag clicked", "EVENT_WHENFLAGCLICKED"},
      {"when gf clicked", "EVENT_WHENFLAGCLICKED"},
      {"when green flag clicked", "EVENT_WHENFLAGCLICKED"},
  };
  for (const auto& [k, v] : lang->aliasesList) {
    lang->aliases[k] = v;
  }

  lang->renamedBlocks = {
      {"say %1 for %2 secs", "LOOKS_SAYFORSECS"},
      {"think %1 for %2 secs", "LOOKS_THINKFORSECS"},
      {"play sound %1", "SOUND_PLAY"},
      {"wait %1 secs", "CONTROL_WAIT"},
      {"clear", "pen.clear"},
  };

  lang->definePrefix = {"define"};
  lang->defineSuffix = {};
  lang->ignorelt = {"when distance"};
  lang->math = {
      "abs",  "floor", "ceiling", "sqrt", "sin", "cos", "tan",
      "asin", "acos",  "atan",    "ln",   "log", "e ^", "10 ^",
  };
  lang->faceParts = {
      "nose",     "mouth",    "left eye",  "right eye",
      "between eyes", "left ear", "right ear", "top of head",
  };
  lang->soundEffects = {"pitch", "pan left/right"};
  lang->microbitWhen = {"moved", "shaken", "jumped"};
  lang->osis = {"other scripts in sprite", "other scripts in stage"};

  for (const auto& def : allBlocks_) {
    lang->commandsList.emplace_back(def.id, def.spec);
    lang->commands[def.id] = def.spec;
  }

  indexLanguage(*lang);
  languages_["en"] = std::move(lang);
  languageOrder_.push_back("en");
}

void Registry::indexLanguage(Language& lang) {
  lang.blocksByHash.clear();
  lang.nativeAliases.clear();
  lang.nativeDropdowns.clear();

  for (const auto& [blockId, nativeSpec] : lang.commandsList) {
    const BlockDef* block = blockById(blockId);
    if (!block) continue;

    std::string nativeHash = hashSpec(nativeSpec);
    lang.blocksByHash[nativeHash].push_back(block);

    // Fallback unicode icon replacement (e.g. @greenFlag -> ⚑)
    for (std::size_t i = 0; i < block->spec.size(); ++i) {
      std::size_t m = matchIconAt(block->spec, i);
      if (m > 0) {
        std::string_view image = std::string_view(block->spec).substr(i, m);
        std::string_view uni = unicodeIconFor(image);
        if (!uni.empty()) {
          std::string h = nativeHash;
          replaceFirst(h, hashSpec(image), uni);
          lang.blocksByHash[h].push_back(block);
        }
        break; // JS iconPat.exec matches first icon
      }
    }
  }

  for (const auto& [alias, blockId] : lang.aliasesList) {
    const BlockDef* block = blockById(blockId);
    if (!block) continue;
    std::string aliasHash = hashSpec(alias);
    lang.blocksByHash[aliasHash].push_back(block);
    lang.nativeAliases[blockId].push_back(alias);
  }

  // Renamed blocks (wired into English blocksByHash, matching JS)
  if (!lang.renamedBlocks.empty()) {
    Language* target = (lang.code == "en") ? &lang : (languages_.count("en") ? languages_["en"].get() : &lang);
    for (const auto& [alt, id] : lang.renamedBlocks) {
      const BlockDef* block = blockById(id);
      if (!block) continue;
      std::string h = hashSpec(alt);
      target->blocksByHash[h].push_back(block);
    }
  }

  for (const auto& [name, nativeName] : lang.dropdowns) {
    lang.nativeDropdowns[nativeName] = name;
  }
}

bool Registry::loadLanguageJson(std::string_view code, std::string_view jsonText, std::string* errorOut) {
  json::Value root;
  if (!json::parse(jsonText, root, errorOut)) {
    return false;
  }
  if (!root.isObject()) {
    if (errorOut) *errorOut = "Language JSON must be an object";
    return false;
  }

  auto lang = std::make_unique<Language>();
  lang->code = std::string(code);
  lang->name = root.getString("name", code);

  if (const auto* cmds = root.get("commands"); cmds && cmds->isObject()) {
    for (const auto& [k, v] : cmds->objVal) {
      if (v.isString()) {
        lang->commandsList.emplace_back(k, v.strVal);
        lang->commands[k] = v.strVal;
      }
    }
  }
  if (const auto* aliases = root.get("aliases"); aliases && aliases->isObject()) {
    for (const auto& [k, v] : aliases->objVal) {
      if (v.isString()) {
        lang->aliasesList.emplace_back(k, v.strVal);
        lang->aliases[k] = v.strVal;
      }
    }
  }
  if (const auto* renamed = root.get("renamedBlocks"); renamed && renamed->isObject()) {
    for (const auto& [k, v] : renamed->objVal) {
      if (v.isString()) {
        lang->renamedBlocks.emplace_back(k, v.strVal);
      }
    }
  }
  if (const auto* dd = root.get("dropdowns"); dd && dd->isObject()) {
    for (const auto& [k, v] : dd->objVal) {
      if (v.isString()) {
        lang->dropdowns[k] = v.strVal;
      }
    }
  }

  auto readStrArr = [&](std::string_view key, std::vector<std::string>& out) {
    if (const auto* arr = root.get(key); arr && arr->isArray()) {
      for (const auto& item : arr->arrVal) {
        if (item.isString()) out.push_back(item.strVal);
      }
    }
  };

  readStrArr("definePrefix", lang->definePrefix);
  readStrArr("defineSuffix", lang->defineSuffix);
  readStrArr("ignorelt", lang->ignorelt);
  readStrArr("math", lang->math);
  readStrArr("faceParts", lang->faceParts);
  readStrArr("soundEffects", lang->soundEffects);
  readStrArr("microbitWhen", lang->microbitWhen);
  readStrArr("osis", lang->osis);

  indexLanguage(*lang);

  std::string codeStr(code);
  if (languages_.find(codeStr) == languages_.end()) {
    languageOrder_.push_back(codeStr);
  }
  languages_[codeStr] = std::move(lang);
  return true;
}

const BlockDef* Registry::blockById(std::string_view id) const {
  auto it = blocksById_.find(std::string(id));
  return it != blocksById_.end() ? it->second : nullptr;
}

const Language* Registry::language(std::string_view code) const {
  auto it = languages_.find(std::string(code));
  return it != languages_.end() ? it->second.get() : nullptr;
}

std::vector<std::string> Registry::languageCodes() const {
  return languageOrder_;
}

bool Registry::checkAccepts(
    std::string_view id,
    const BlockInfo& /*info*/,
    const std::vector<NodePtr>& children,
    const Language& lang) const {
  if (id == "OPERATORS_MATHOP" || id == "SENSING_OF") {
    bool isMath = false;
    if (!children.empty() && children[0] && children[0]->isInputNode()) {
      const std::string& name = children[0]->value;
      isMath = std::find(lang.math.begin(), lang.math.end(), name) != lang.math.end();
    }
    return id == "OPERATORS_MATHOP" ? isMath : !isMath;
  }

  if (id == "SOUND_CHANGEEFFECTBY" || id == "LOOKS_CHANGEEFFECTBY") {
    bool isSound = matchDropdownAgainstList(children, lang.soundEffects);
    return id == "SOUND_CHANGEEFFECTBY" ? isSound : !isSound;
  }

  if (id == "SOUND_SETEFFECTO" || id == "LOOKS_SETEFFECTTO") {
    bool isSound = matchDropdownAgainstList(children, lang.soundEffects);
    return id == "SOUND_SETEFFECTO" ? isSound : !isSound;
  }

  if (id == "DATA_LENGTHOFLIST" || id == "OPERATORS_LENGTH") {
    bool isList = false;
    if (!children.empty() && children.back() && children.back()->isInputNode()) {
      isList = (children.back()->inputShape == "dropdown");
    }
    return id == "DATA_LENGTHOFLIST" ? isList : !isList;
  }

  if (id == "DATA_LISTCONTAINSITEM" || id == "OPERATORS_CONTAINS") {
    bool isList = false;
    if (!children.empty() && children[0] && children[0]->isInputNode()) {
      isList = (children[0]->inputShape == "dropdown");
    }
    return id == "DATA_LISTCONTAINSITEM" ? isList : !isList;
  }

  if (id == "pen.setColor" || id == "pen.setHue") {
    bool isColor = false;
    if (!children.empty() && children.back()) {
      const auto& last = children.back();
      isColor = (last->isInputNode() && last->isColor) || last->isBlockNode();
    }
    return id == "pen.setColor" ? isColor : !isColor;
  }

  if (id == "faceSensing.goToPart" || id == "MOTION_GOTO") {
    bool isFace = matchDropdownAgainstList(children, lang.faceParts);
    return id == "faceSensing.goToPart" ? isFace : !isFace;
  }

  if (id == "microbit.whenGesture" || id == "gdxfor.whenGesture") {
    bool isMicrobit = matchDropdownAgainstList(children, lang.microbitWhen);
    return id == "microbit.whenGesture" ? isMicrobit : !isMicrobit;
  }

  if (id == "ev3.buttonPressed" || id == "microbit.isButtonPressed") {
    bool isEv3 = false;
    for (const auto& child : children) {
      if (child && child->isInputNode() && child->inputShape == "dropdown") {
        std::string h = minifyHash(child->value);
        if (h == "1" || h == "2" || h == "3" || h == "4") {
          isEv3 = true;
          break;
        }
      }
    }
    return id == "ev3.buttonPressed" ? isEv3 : !isEv3;
  }

  return true;
}

bool Registry::lookupHash(
    std::string_view hash,
    const BlockInfo& info,
    const std::vector<NodePtr>& children,
    const std::vector<const Language*>& languages,
    LookupResult& out) const {
  std::string hashStr(hash);
  for (const Language* lang : languages) {
    if (!lang) continue;
    auto it = lang->blocksByHash.find(hashStr);
    if (it == lang->blocksByHash.end()) continue;
    const auto& collisions = it->second;
    for (const BlockDef* block : collisions) {
      if (info.shape == "reporter" && block->shape != "reporter" && block->shape != "ring") {
        continue;
      }
      if (info.shape == "boolean" && block->shape != "boolean") {
        continue;
      }
      if (collisions.size() > 1) {
        if (!checkAccepts(block->id, info, children, *lang)) {
          continue;
        }
      }
      BlockDef resolved = *block;
      // specialCase: CONTROL_STOP -> stack if argument is in lang.osis
      if (resolved.id == "CONTROL_STOP" && !children.empty() && children.back() &&
          children.back()->isInputNode()) {
        const std::string& val = children.back()->value;
        if (std::find(lang->osis.begin(), lang->osis.end(), val) != lang->osis.end()) {
          resolved.shape = "stack";
        }
      }
      out.type = std::move(resolved);
      out.lang = lang;
      return true;
    }
  }
  return false;
}

std::string Registry::lookupDropdown(
    std::string_view name,
    const std::vector<const Language*>& languages) const {
  std::string key(name);
  for (const Language* lang : languages) {
    if (!lang) continue;
    auto it = lang->nativeDropdowns.find(key);
    if (it != lang->nativeDropdowns.end()) {
      return it->second;
    }
  }
  return {};
}

} // namespace xyo::render
