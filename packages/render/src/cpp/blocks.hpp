#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ast.hpp"

namespace xyo::render {

struct ParsedSpec {
  std::string spec;
  std::vector<std::string> parts;
  std::vector<std::string> inputs;
  std::string hash;
};

struct BlockDef {
  std::string id;
  std::string spec;
  std::vector<std::string> parts;
  std::string selector;
  std::string shape;
  std::string category;
  bool hasLoopArrow = false;
};

struct Language {
  std::string code;
  std::string name;
  // Ordered insertion maps (matching JS Object.keys order)
  std::vector<std::pair<std::string, std::string>> commandsList;
  std::unordered_map<std::string, std::string> commands;

  std::vector<std::pair<std::string, std::string>> aliasesList;
  std::unordered_map<std::string, std::string> aliases;
  std::unordered_map<std::string, std::vector<std::string>> nativeAliases;

  std::vector<std::pair<std::string, std::string>> renamedBlocks;

  std::unordered_map<std::string, std::string> dropdowns;
  std::unordered_map<std::string, std::string> nativeDropdowns;

  std::vector<std::string> definePrefix;
  std::vector<std::string> defineSuffix;
  std::vector<std::string> ignorelt;
  std::vector<std::string> math;
  std::vector<std::string> faceParts;
  std::vector<std::string> soundEffects;
  std::vector<std::string> microbitWhen;
  std::vector<std::string> osis;

  // hash -> list of matching BlockDef pointers
  std::unordered_map<std::string, std::vector<const BlockDef*>> blocksByHash;
};

struct LookupResult {
  BlockDef type; // Copy because specialCase may override shape (e.g. CONTROL_STOP)
  const Language* lang = nullptr;
};

// Pattern & helper functions (exact match to scratchblocks/syntax/blocks.js)
bool isHexColor(std::string_view s);
bool isValidIconName(std::string_view name);
bool isRtlLanguage(std::string_view code);
bool isExtensionCategory(std::string_view cat);
std::string resolveAliasExtension(std::string_view cat);
std::string resolveMovedExtension(std::string_view cat);
std::string resolveAliasCategory(std::string_view cat);
std::string_view unicodeIconFor(std::string_view atName);

bool isInputToken(std::string_view part);
bool isIconToken(std::string_view part);
int parseInputNumber(std::string_view part);
std::vector<std::string> splitSpecParts(std::string_view spec);
std::string minifyHash(std::string_view hash);
std::string hashSpec(std::string_view spec);
ParsedSpec parseSpec(std::string_view spec);

std::string blockName(const Node& block);
void applyOverrides(BlockInfo& info, const std::vector<std::string>& overrides);

// Global language & command registry
class Registry {
 public:
  static Registry& instance();

  const BlockDef* blockById(std::string_view id) const;
  const Language* language(std::string_view code) const;
  std::vector<std::string> languageCodes() const;

  bool loadLanguageJson(std::string_view code, std::string_view jsonText, std::string* errorOut = nullptr);

  bool lookupHash(
      std::string_view hash,
      const BlockInfo& info,
      const std::vector<NodePtr>& children,
      const std::vector<const Language*>& languages,
      LookupResult& out) const;

  std::string lookupDropdown(
      std::string_view name,
      const std::vector<const Language*>& languages) const;

 private:
  Registry();
  void initCommands();
  void initEnglish();
  void indexLanguage(Language& lang);

  bool checkAccepts(
      std::string_view id,
      const BlockInfo& info,
      const std::vector<NodePtr>& children,
      const Language& lang) const;

  std::vector<BlockDef> allBlocks_;
  std::unordered_map<std::string, const BlockDef*> blocksById_;
  std::unordered_map<std::string, std::unique_ptr<Language>> languages_;
  std::vector<std::string> languageOrder_;
};

} // namespace xyo::render
