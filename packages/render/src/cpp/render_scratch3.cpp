#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ast.hpp"
#include "blocks.hpp"
#include "generated_assets.hpp"
#include "svg_builder.hpp"
#include "text_metrics.hpp"
#include "xyo_render/render.hpp"

namespace xyo::render {

namespace s3 {

constexpr std::string_view kDefaultFont = "500 12pt Helvetica Neue, Helvetica, sans-serif";
constexpr std::string_view kCommentFont = "400 12pt Helvetica Neue, Helvetica, sans-serif";

struct IconMetrics {
  double width;
  double height;
  double dy = 0.0;
};

const std::unordered_map<std::string_view, IconMetrics> kIconMetrics = {
    {"greenFlag", {20, 21, -1}},
    {"stopSign", {20, 20, 0}},
    {"turnLeft", {24, 24, 0}},
    {"turnRight", {24, 24, 0}},
    {"loopArrow", {24, 24, 0}},
    {"addInput", {4, 8, 0}},
    {"delInput", {4, 8, 0}},
    {"list", {15, 18, 0}},
    {"musicBlock", {40, 40, 0}},
    {"penBlock", {40, 40, 0}},
    {"videoBlock", {40, 40, 10}},
    {"faceSensingBlock", {40, 40, 0}},
    {"ttsBlock", {40, 40, 0}},
    {"translateBlock", {40, 40, 0}},
    {"wedoBlock", {40, 40, 0}},
    {"ev3Block", {40, 40, 0}},
    {"microbitBlock", {40, 40, 0}},
    {"makeymakeyBlock", {40, 40, 0}},
    {"gdxforBlock", {40, 40, 0}},
    {"boostBlock", {40, 40, 0}},
};

const std::unordered_set<std::string_view> kHighContrastIcons = {
    "dropdownArrow",   "turnRight", "turnLeft",         "loopArrow",
    "musicBlock",      "penBlock",  "videoBlock",       "faceSensingBlock",
    "ttsBlock",        "translateBlock",
};

std::string iconHrefName(std::string_view name, std::string_view iconStyle) {
  if (iconStyle == "high-contrast" && kHighContrastIcons.count(name)) {
    return std::string(name) + "-high-contrast";
  }
  return std::string(name);
}

// SVG path primitives matching scratch3/draw.js exactly
std::string pointedPath(double w, double h) {
  double r = h / 2.0;
  return "M " + svg::fmtNum(r) + " 0 L " + svg::fmtNum(w - r) + " 0 " + svg::fmtNum(w) + " " +
         svg::fmtNum(r) + " L " + svg::fmtNum(w) + " " + svg::fmtNum(r) + " " +
         svg::fmtNum(w - r) + " " + svg::fmtNum(h) + " L " + svg::fmtNum(r) + " " +
         svg::fmtNum(h) + " 0 " + svg::fmtNum(r) + " L 0 " + svg::fmtNum(r) + " " +
         svg::fmtNum(r) + " 0 Z";
}

svg::Elem pointedRect(double w, double h, std::string cls = "") {
  return svg::pathEl(pointedPath(w, h), std::move(cls));
}

std::string topNotch(double w, double y) {
  return "c 2 0 3 1 4 2 l 4 4 c 1 1 2 2 4 2 h 12 c 2 0 3 -1 4 -2 l 4 -4 c 1 -1 2 -2 4 -2 L " +
         svg::fmtNum(w - 4) + " " + svg::fmtNum(y) + " a 4 4 0 0 1 4 4";
}

std::string getTop(double w) {
  return "M 0 4 A 4 4 0 0 1 4 0 H 12 " + topNotch(w, 0);
}

std::string getRightAndBottom(double w, double y, bool hasNotch, double inset) {
  std::string out = "L " + svg::fmtNum(w) + " " + svg::fmtNum(y - 4) + " a 4 4 0 0 1 -4 4";
  if (hasNotch) {
    out += " L " + svg::fmtNum(inset + 48) + " " + svg::fmtNum(y) +
           " c -2 0 -3 1 -4 2 l -4 4 c -1 1 -2 2 -4 2 h -12 c -2 0 -3 -1 -4 -2 l -4 -4 c -1 -1 -2 -2 -4 -2";
  }
  out += " L " + svg::fmtNum(inset + 4) + " " + svg::fmtNum(y);
  if (inset == 0.0) {
    out += " a 4 4 0 0 1 -4 -4";
  } else {
    out += " a 4 4 0 0 0 -4 4";
  }
  return out;
}

std::string getArm(double w, double armTop) {
  return "L 16 " + svg::fmtNum(armTop - 4) + " a 4 4 0 0 0 4 4 L 28 " + svg::fmtNum(armTop) + " " +
         topNotch(w, armTop);
}

std::string getArmNoNotch(double w, double armTop) {
  return "L 16 " + svg::fmtNum(armTop - 4) + " a 4 4 0 0 0 4 4 L 28 " + svg::fmtNum(armTop) +
         " L " + svg::fmtNum(w - 4) + " " + svg::fmtNum(armTop) + " a 4 4 0 0 1 4 4";
}

svg::Elem stackRect(double w, double h, std::string cls = "") {
  return svg::pathEl(getTop(w) + " " + getRightAndBottom(w, h, true, 0) + " Z", std::move(cls));
}

svg::Elem capRect(double w, double h, std::string cls = "") {
  return svg::pathEl(getTop(w) + " " + getRightAndBottom(w, h, false, 0) + " Z", std::move(cls));
}

svg::Elem hatRect(double w, double h, std::string cls = "") {
  std::string top = "M 0 16 c 25,-22 71,-22 96,0 L " + svg::fmtNum(w - 4) + " 16 a 4 4 0 0 1 4 4";
  return svg::pathEl(top + " " + getRightAndBottom(w, h, true, 0) + " Z", std::move(cls));
}

svg::Elem catParts() {
  svg::Elem face = svg::group();
  face.attr("fill", "#000").attr("fill-opacity", "0.6");
  face.addChild(svg::Elem::make("circle").attr("cx", "29.1").attr("cy", "-3.3").attr("r", "3.4"));
  face.addChild(svg::Elem::make("circle").attr("cx", "59.2").attr("cy", "-3.3").attr("r", "3.4"));
  face.addChild(svg::pathEl(
      "M45.6,0.1c-0.9,0-1.7-0.3-2.3-0.9c-0.6,0.6-1.3,0.9-2.2,0.9c-0.9,0-1.8-0.3-2.3-0.9c-1-1.1-1.1-2.6-1.1-2.8c0-0.5,0.5-1,1-1l0,0c0.6,0,1,0.5,1,1c0,0.4,0.1,1.7,1.4,1.7c0.5,0,0.7-0.2,0.8-0.3c0.3-0.3,0.4-1,0.4-1.3c0-0.1,0-0.1,0-0.2c0-0.5,0.5-1,1-1l0,0c0.5,0,1,0.4,1,1c0,0,0,0.1,0,0.2c0,0.3,0.1,0.9,0.4,1.2C44.8-2.2,45-2,45.5-2s0.7-0.2,0.8-0.3c0.3-0.4,0.4-1.1,0.3-1.3c0-0.5,0.4-1,0.9-1.1c0.5,0,1,0.4,1.1,0.9c0,0.2,0.1,1.8-0.8,2.8C47.5-0.4,46.8,0.1,45.6,0.1z"));

  svg::Elem earR = svg::pathEl(
      "M73.1-15.6c1.7-4.2,4.5-9.1,5.8-8.5c1.6,0.8,5.4,7.9,5,15.4c0,0.6-0.7,0.7-1.1,0.5c-3-1.6-6.4-2.8-8.6-3.6C72.8-12.3,72.4-13.7,73.1-15.6z");
  earR.attr("fill", "#FFD5E6").move(0, 32);

  svg::Elem earL = svg::pathEl(
      "M22.4-15.6c-1.7-4.2-4.5-9.1-5.8-8.5c-1.6,0.8-5.4,7.9-5,15.4c0,0.6,0.7,0.7,1.1,0.5c3-1.6,6.4-2.8,8.6-3.6C22.8-12.3,23.2-13.7,22.4-15.6z");
  earL.attr("fill", "#FFD5E6").move(0, 32);

  return svg::group({svg::moved(0, 32, std::move(face)), std::move(earR), std::move(earL)});
}

svg::Elem catHat(double w, double h, std::string cls = "") {
  std::string top =
      "M 0 32 c2.6,-2.3 5.5,-4.3 8.5,-6.2c-1,-12.5 5.3,-23.3 8.4,-24.8c3.7,-1.8 16.5,13.1 18.4,15.4c8.4,-1.3 17,-1.3 25.4,0c1.9,-2.3 14.7,-17.2 18.4,-15.4c3.1,1.5 9.4,12.3 8.4,24.8c3,1.8 5.9,3.9 8.5,6.1 L " +
      svg::fmtNum(w - 4) + " 32 a 4 4 0 0 1 4 4";
  return svg::group({svg::pathEl(top + " " + getRightAndBottom(w, h, true, 0) + " Z", std::move(cls)), catParts()});
}

svg::Elem procHatRect(double w, double h, std::string cls = "") {
  std::string top = "M 0 20 a 20 20 0 0 1 20 -20 L " + svg::fmtNum(w - 20) + " 0 a 20,20 0 0,1 20,20";
  return svg::pathEl(top + " " + getRightAndBottom(w, h, true, 0) + " Z", std::move(cls));
}

svg::Elem procCatRect(double w, double h, std::string cls = "") {
  std::string top =
      "M 0 20 c 0,-7.1 3.7,-13.3 9.3,-16.9 c 1.7,-7.5 5.4,-13.2 7.6,-14.2 c 2.6,-1.3 10,6 14.6,11.1 h 33 c 4.6,-5.1 11.9,-12.4 14.6,-11.1 c 1.9,0.9 4.9,5.2 6.8,11.1 h 7.8 L " +
      svg::fmtNum(w - 20) + " 0 a 20,20 0 0,1 20,20";
  return svg::group(
      {svg::pathEl(top + " " + getRightAndBottom(w, h, true, 0) + " Z", std::move(cls)),
       svg::moved(0, -13, catParts())});
}

svg::Elem commentRect(double w, double h) {
  return svg::roundRect(w, h).attr("class", "sb3-comment");
}

svg::Elem commentLine(double width) {
  return svg::moved(-width, 9, svg::rect(width, 2).attr("class", "sb3-comment-line"));
}

svg::Elem strikethroughLine(double w) {
  return svg::pathEl("M 0 0 L " + svg::fmtNum(w) + " 0", "sb3-diff sb3-diff-del");
}

// ============================================================================
// Scratch 3 Layout & Drawing Engine
// ============================================================================

struct RenderedItem {
  enum class Kind { Label, Icon, Line, Input, Block, Comment, Glow, Script };
  Kind kind;
  svg::Elem el;
  double width = 0;
  double height = 0;
  double innerWidth = 0;
  double firstLineHeight = 0;
  double x = 0;
  double y = 0;
  double dx = 0;
  double dy = 0;
  bool isArrow = false;
  bool isRound = false;
  bool isBoolean = false;
  bool isDropdown = false;
  bool isFinal = false;
  bool isHat = false;
  bool hasPuzzle = false;
  bool isCommand = false;
  bool isOutline = false;
  bool isReporter = false;
  bool hasScript = false;
  std::string shape;
  std::string category;
  std::string color;
  std::string diff;
  std::string infoDiff;
};

struct BlockLine {
  bool isScript = false;
  double y = 0;
  double width = 0;
  double height = 0;
  bool isFinal = false;
  svg::Elem scriptEl;
  std::vector<RenderedItem> children;
};

struct Padding3 {
  double top;
  double bottom;
  double commentY;
};

Padding3 blockPadding(std::string_view shape) {
  if (shape == "hat") return {24, 8, 17};
  if (shape == "cat") return {24, 8, 49};
  if (shape == "define-hat" || shape == "define-cat") return {20, 16, 0};
  return {4, 4, 0};
}

class Renderer3 {
 public:
  Renderer3(std::string styleName, double scale, bool includeStyle, const TextMeasureFn& measureFn)
      : styleName_(std::move(styleName)),
        scale_(scale > 0 ? scale : 1.0),
        includeStyle_(includeStyle),
        measureFn_(measureFn) {
    if (styleName_.rfind("scratch3-", 0) == 0) {
      iconStyle_ = styleName_.substr(9);
    }
  }

  RenderResult render(const Document& doc) {
    double width = 0.0;
    double height = 0.0;
    std::vector<svg::Elem> elements;

    for (std::size_t i = 0; i < doc.scripts.size(); ++i) {
      if (!doc.scripts[i]) continue;
      if (height > 0.0) height += 10.0;
      auto scriptItem = drawScript(*doc.scripts[i], false);
      elements.push_back(svg::moved(0, height, std::move(scriptItem.el)));
      height += scriptItem.height;
      if (i + 1 < doc.scripts.size()) {
        height += 36.0;
      }
      width = std::max(width, scriptItem.width + 4.0);
    }

    svg::Elem root = svg::Elem::make("svg");
    root.attr("xmlns", "http://www.w3.org/2000/svg")
        .attr("version", "1.1")
        .attrNum("width", width * scale_)
        .attrNum("height", height * scale_)
        .attr("viewBox", "0 0 " + svg::fmtNum(width * scale_) + " " + svg::fmtNum(height * scale_))
        .attr("class", "scratchblocks-style-" + styleName_);

    svg::Elem defs = svg::Elem::make("defs");
    if (includeStyle_) {
      svg::Elem styleEl = svg::Elem::make("style");
      styleEl.rawXml = std::string(assets::kScratch3Css);
      defs.addChild(std::move(styleEl));
    }
    defs.addChild(svg::Elem::raw(std::string(
        iconStyle_ == "high-contrast"
            ? assets::kScratch3HighContrastIconsXml
            : assets::kScratch3OriginalIconsXml)));
    root.addChild(std::move(defs));

    svg::Elem body = svg::group(std::move(elements));
    body.attr("style", "transform: scale(" + svg::fmtNum(scale_) + ")");
    root.addChild(std::move(body));

    return RenderResult{root.serialize(), width, height};
  }

 private:
  double measureLabel(std::string_view value, std::string_view cls) {
    std::string_view font =
        (cls.find("comment-label") != std::string_view::npos) ? kCommentFont : kDefaultFont;
    return measureTextWidth(value, font, false, measureFn_);
  }

  RenderedItem drawLabel(const Node& node) {
    RenderedItem item;
    item.kind = RenderedItem::Kind::Label;
    std::string cls = "sb3-" + node.cls;
    item.width = measureLabel(node.value, node.cls);
    item.height = 12.0;
    item.el = svg::textEl(0, 13.1, node.value, "sb3-label " + cls);
    return item;
  }

  RenderedItem drawIcon(std::string_view name) {
    RenderedItem item;
    item.kind = RenderedItem::Kind::Icon;
    item.isArrow = (name == "loopArrow");
    auto it = kIconMetrics.find(name);
    if (it != kIconMetrics.end()) {
      item.width = it->second.width;
      item.height = it->second.height;
      item.dy = it->second.dy;
    } else {
      item.width = 20;
      item.height = 20;
    }
    item.el = svg::useSymbol("#sb3-" + iconHrefName(name, iconStyle_));
    return item;
  }

  RenderedItem drawLine() {
    RenderedItem item;
    item.kind = RenderedItem::Kind::Line;
    item.width = 1.0;
    item.height = 40.0;
    svg::Elem l = svg::Elem::make("line");
    l.attr("class", "sb3-extension-line")
        .attr("stroke-linecap", "round")
        .attr("x1", "0")
        .attr("y1", "0")
        .attr("x2", "0")
        .attr("y2", "40");
    item.el = std::move(l);
    return item;
  }

  RenderedItem drawInput(const Node& node, std::string_view parentCategory, std::string_view parentColor) {
    RenderedItem item;
    item.kind = RenderedItem::Kind::Input;
    item.shape = node.inputShape;
    item.isBoolean = (node.inputShape == "boolean");
    item.isDropdown = (node.inputShape == "dropdown");
    item.isRound = !(item.isBoolean || item.isDropdown);

    double w = 0;
    double px = 0;
    RenderedItem lbl;
    bool hasLbl = false;

    if (item.isBoolean) {
      w = 48.0;
    } else if (node.isColor) {
      w = 40.0;
    } else if (node.hasLabel && node.label) {
      lbl = drawLabel(*node.label);
      hasLbl = true;
      if (node.hasArrow) {
        px = 11.0;
        w = lbl.width + px + 31.0;
      } else {
        px = (lbl.width >= 18.0) ? 11.0 : (40.0 - lbl.width) / 2.0;
        w = lbl.width + 2.0 * px;
      }
      lbl.el.move(px, 9.0);
    } else {
      w = node.isInset ? 30.0 : 40.0;
    }
    item.width = w;
    double h = (item.height = 32.0);

    svg::Elem shapeEl;
    if (node.inputShape == "dropdown") {
      shapeEl = svg::roundRect(w, h);
    } else if (node.inputShape == "boolean") {
      shapeEl = pointedRect(w, h);
    } else if (node.inputShape == "stack") {
      shapeEl = stackRect(w, h);
    } else {
      shapeEl = svg::pillRect(w, h);
    }

    std::string baseCls = (node.isColor ? "" : ("sb3-" + std::string(parentCategory))) +
                          " sb3-input sb3-input-" + node.inputShape;
    shapeEl.attr("class", baseCls);

    if (node.isColor) {
      shapeEl.attr("fill", node.value);
    } else if (node.inputShape == "dropdown") {
      if (!parentColor.empty()) {
        shapeEl.attr("fill", std::string(parentColor)).attr("stroke", "rgba(0, 0, 0, 0.2)");
      }
    } else if (node.inputShape == "number-dropdown") {
      shapeEl.addClass("sb3-" + std::string(parentCategory) + "-alt");
      if (!parentColor.empty()) {
        shapeEl.attr("fill", "rgba(0, 0, 0, 0.1)").attr("stroke", "rgba(0, 0, 0, 0.15)");
      }
    } else if (node.inputShape == "boolean") {
      shapeEl.removeClass("sb3-" + std::string(parentCategory));
      shapeEl.addClass("sb3-" + std::string(parentCategory) + "-dark");
      if (!parentColor.empty()) {
        shapeEl.attr("fill", "rgba(0, 0, 0, 0.15)");
      }
    }

    svg::Elem result = svg::group({std::move(shapeEl)});
    if (hasLbl) {
      result.addChild(std::move(lbl.el));
    }
    if (node.hasArrow) {
      std::string arrowHref = (iconStyle_ == "high-contrast")
                                  ? "#sb3-dropdownArrow-high-contrast"
                                  : "#sb3-dropdownArrow";
      result.addChild(svg::moved(w - 24.0, 12.8505114083, svg::useSymbol(arrowHref)));
    }
    item.el = std::move(result);
    return item;
  }

  RenderedItem drawComment(const Node& node) {
    RenderedItem item;
    item.kind = RenderedItem::Kind::Comment;
    auto lbl = drawLabel(*node.label);
    item.width = lbl.width + 16.0;
    item.height = 20.0;
    item.el = svg::group({
        commentLine(node.commentHasBlock ? 12.0 : 0.0),
        commentRect(item.width, item.height),
        svg::moved(8.0, 4.0, std::move(lbl.el)),
    });
    return item;
  }

  double horizontalPadding(const RenderedItem& block, const RenderedItem& child) const {
    if (block.isRound) {
      if (child.kind == RenderedItem::Kind::Icon) return 16.0;
      if (child.kind == RenderedItem::Kind::Label) return 12.0;
      if (child.isDropdown) return 12.0;
      if (child.isBoolean) return 12.0;
      if (child.isRound) return 4.0;
    } else if (block.isBoolean) {
      if (child.kind == RenderedItem::Kind::Icon) return 24.0;
      if (child.kind == RenderedItem::Kind::Label) return 20.0;
      if (child.isDropdown) return 20.0;
      if (child.isRound && child.kind == RenderedItem::Kind::Block) return 24.0;
      if (child.isRound) return 20.0;
      if (child.isBoolean) return 8.0;
    }
    return 8.0;
  }

  double marginBetween(const RenderedItem& a, const RenderedItem& b) const {
    if (a.kind == RenderedItem::Kind::Label && b.kind == RenderedItem::Kind::Label) {
      return 4.447998046875;
    }
    return 8.0;
  }

  svg::Elem drawBlockSelf(
      const std::string& shape,
      const std::string& category,
      bool isFinal,
      bool isRing,
      bool ringHasInner,
      double w,
      double h,
      const std::vector<BlockLine>& lines) {
    std::string cls = "sb3-" + category;

    if (lines.size() > 1) {
      double y = lines[0].height;
      std::string p = getTop(w) + " " + getRightAndBottom(w, y, true, 16.0);
      for (std::size_t i = 1; i + 1 < lines.size(); i += 2) {
        bool isLast = (i + 2 == lines.size());
        const auto& mouth = lines[i];
        y += mouth.height - 3.0;
        p += " " + (mouth.isFinal ? getArmNoNotch(w, y) : getArm(w, y));
        bool hasNotch = !(isLast && isFinal);
        double inset = isLast ? 0.0 : 16.0;
        y += lines[i + 1].height + 3.0;
        p += " " + getRightAndBottom(w, y, hasNotch, inset);
      }
      p += " Z";
      return svg::pathEl(std::move(p), std::move(cls));
    }

    if (shape == "outline") {
      return stackRect(w, h, cls + " " + cls + "-alt");
    }

    if (isRing && ringHasInner) {
      return svg::roundRect(w, h).attr("class", std::move(cls));
    }

    if (shape == "cap") return capRect(w, h, std::move(cls));
    if (shape == "reporter" || shape == "ring") return svg::pillRect(w, h).attr("class", std::move(cls));
    if (shape == "boolean") return pointedRect(w, h, std::move(cls));
    if (shape == "hat") return hatRect(w, h, std::move(cls));
    if (shape == "cat") return catHat(w, h, std::move(cls));
    if (shape == "define-hat") return procHatRect(w, h, std::move(cls));
    if (shape == "define-cat") return procCatRect(w, h, std::move(cls));
    return stackRect(w, h, std::move(cls));
  }

  RenderedItem drawBlock(const Node& node) {
    RenderedItem self;
    self.kind = RenderedItem::Kind::Block;
    self.shape = node.info.shape;
    self.category = resolveAliasExtension(node.info.category);
    self.color = node.info.color;
    self.diff = node.diff;
    self.infoDiff = node.info.diff;
    self.isRound = node.isReporter;
    self.isBoolean = node.isBlockBoolean;
    self.isFinal = node.isFinal;
    self.isHat = node.isHat;
    self.hasPuzzle = node.hasPuzzle;
    self.isCommand = node.isCommand;
    self.isOutline = node.isOutline;
    self.isReporter = node.isReporter;
    self.hasScript = node.hasScript;

    // Build effective child list (prepending extension icon + divider line if extension)
    struct ChildEntry {
      enum class Src { Node, ExtIcon, ExtLine };
      Src src;
      NodePtr node;
      std::string extIconName;
    };
    std::vector<ChildEntry> rawChildren;
    if (isExtensionCategory(self.category)) {
      rawChildren.push_back({ChildEntry::Src::ExtIcon, nullptr, self.category + "Block"});
      rawChildren.push_back({ChildEntry::Src::ExtLine, nullptr, ""});
      self.category = "extension";
    }
    for (const auto& c : node.children) {
      if (c) rawChildren.push_back({ChildEntry::Src::Node, c, ""});
    }

    // RTL segment flip
    if (node.info.isRTL) {
      std::size_t start = 0;
      for (std::size_t i = 0; i < rawChildren.size(); ++i) {
        if (rawChildren[i].src == ChildEntry::Src::Node && rawChildren[i].node->isScriptNode()) {
          std::reverse(rawChildren.begin() + static_cast<std::ptrdiff_t>(start),
                       rawChildren.begin() + static_cast<std::ptrdiff_t>(i));
          start = i + 1;
        }
      }
      if (start < rawChildren.size()) {
        std::reverse(rawChildren.begin() + static_cast<std::ptrdiff_t>(start), rawChildren.end());
      }
    }

    bool isDefine = (self.shape == "define-hat" || self.shape == "define-cat");
    Padding3 pad = blockPadding(self.shape);
    double pt = pad.top;
    double pb = pad.bottom;

    double y = (self.shape == "cat") ? 16.0 : 0.0;
    auto makeLine = [&](double ly) {
      BlockLine bl;
      bl.isScript = false;
      bl.y = ly;
      bl.width = 0.0;
      bl.height = self.isCommand ? 40.0 : 32.0;
      return bl;
    };

    double innerWidth = 0.0;
    double scriptWidth = 0.0;
    std::vector<BlockLine> lines;
    BlockLine line = makeLine(y);

    auto pushLine = [&]() {
      if (lines.empty()) {
        line.height += pt + pb;
      } else {
        line.height -= 11.0;
        line.y -= 2.0;
      }
      y += line.height;
      lines.push_back(std::move(line));
    };

    bool hasFirstChild = false;
    RenderedItem firstChildMeta;
    bool hasLastChild = false;
    RenderedItem lastChildMeta;
    bool hasPrev = false;
    RenderedItem prevMeta;
    bool ringHasInner = false;

    for (std::size_t i = 0; i < rawChildren.size(); ++i) {
      const auto& entry = rawChildren[i];
      RenderedItem child;
      if (entry.src == ChildEntry::Src::ExtIcon) {
        child = drawIcon(entry.extIconName);
      } else if (entry.src == ChildEntry::Src::ExtLine) {
        child = drawLine();
      } else {
        const Node& cn = *entry.node;
        if (i == 0 && (cn.isInputNode() || cn.isBlockNode() || cn.isScriptNode())) {
          ringHasInner = true;
        }
        switch (cn.kind) {
          case NodeKind::Label: child = drawLabel(cn); break;
          case NodeKind::Icon: child = drawIcon(cn.iconName); break;
          case NodeKind::Input: child = drawInput(cn, self.category, self.color); break;
          case NodeKind::Block: child = drawBlock(cn); break;
          case NodeKind::Glow: child = drawGlow(cn); break;
          case NodeKind::Script: child = drawScript(cn, true); break;
          case NodeKind::Comment: child = drawComment(cn); break;
        }
      }

      if (i == 0) {
        hasFirstChild = true;
        firstChildMeta = child;
      }

      if (child.kind == RenderedItem::Kind::Script && self.isCommand) {
        self.hasScript = true;
        pushLine();
        BlockLine sl;
        sl.isScript = true;
        sl.y = y - 1.0;
        sl.width = child.width;
        sl.isFinal = child.isFinal;
        scriptWidth = std::max(scriptWidth, std::max(1.0, child.width));
        sl.height = std::max(29.0, child.height + 3.0) - 2.0;
        sl.scriptEl = std::move(child.el);
        y += sl.height;
        lines.push_back(std::move(sl));
        line = makeLine(y);
        hasPrev = false;
      } else if (child.isArrow) {
        prevMeta = child;
        hasPrev = true;
        line.children.push_back(std::move(child));
      } else {
        if (lines.empty()) {
          hasLastChild = true;
          lastChildMeta = child;
        }
        if (hasPrev) {
          line.width += marginBetween(prevMeta, child);
        }
        if (hasFirstChild) {
          double cmw = 48.0 - horizontalPadding(self, firstChildMeta);
          if ((self.isCommand || self.isOutline) &&
              child.kind != RenderedItem::Kind::Label &&
              child.kind != RenderedItem::Kind::Icon &&
              line.width < cmw) {
            line.width = cmw;
          }
        }
        if (child.kind == RenderedItem::Kind::Icon && i == 0 && self.isCommand) {
          line.height = std::max(line.height, child.height + 8.0);
        }
        child.x = line.width;
        line.width += child.width;
        innerWidth = std::max(innerWidth, line.width);
        if (child.kind != RenderedItem::Kind::Label) {
          line.height = std::max(line.height, child.height);
        }
        prevMeta = child;
        hasPrev = true;
        line.children.push_back(std::move(child));
      }
    }
    pushLine();

    double padLeft = hasFirstChild ? horizontalPadding(self, firstChildMeta) : 0.0;
    double padRight = hasLastChild ? horizontalPadding(self, lastChildMeta) : 0.0;
    innerWidth += padLeft + padRight;

    double originalInnerWidth = innerWidth;
    double minW = self.hasScript
                      ? 160.0
                      : self.isHat
                            ? 100.0
                            : (self.isCommand || self.isOutline)
                                  ? 64.0
                                  : self.isReporter
                                        ? 48.0
                                        : 0.0;
    innerWidth = std::max(minW, innerWidth);

    if (self.isReporter) {
      padLeft += (innerWidth - originalInnerWidth) / 2.0;
    }

    self.height = y;
    self.width = scriptWidth > 0.0 ? std::max(innerWidth, 15.0 + scriptWidth) : innerWidth;
    self.firstLineHeight = lines.empty() ? 0.0 : lines[0].height;
    self.innerWidth = innerWidth;

    std::vector<svg::Elem> objects;
    svg::Elem bg = drawBlockSelf(
        self.shape, self.category, self.isFinal, node.isRing, ringHasInner, innerWidth, self.height, lines);
    if (!self.color.empty()) {
      bg.attr("fill", self.color).attr("stroke", "rgba(0, 0, 0, 0.2)");
    }
    objects.push_back(std::move(bg));

    for (std::size_t i = 0; i < lines.size(); ++i) {
      auto& ln = lines[i];
      if (ln.isScript) {
        objects.push_back(svg::moved(16.0, ln.y, std::move(ln.scriptEl)));
        continue;
      }
      double h = ln.height;
      for (std::size_t j = 0; j < ln.children.size(); ++j) {
        auto& child = ln.children[j];
        if (child.isArrow) {
          objects.push_back(svg::moved(innerWidth - 32.0, self.height - 28.0, std::move(child.el)));
          continue;
        }
        double cy = pt + (h - child.height - pt - pb) / 2.0;
        if (child.kind == RenderedItem::Kind::Label && i == 0) {
          cy -= 1.0;
        } else if (isDefine && child.kind == RenderedItem::Kind::Label) {
          cy += 3.0;
        } else if (child.kind == RenderedItem::Kind::Icon) {
          cy += static_cast<int>(child.dy);
          if (self.isCommand && i == 0 && j == 0) {
            cy += 4.0;
          }
        }
        double cx = padLeft + child.x + child.dx;
        objects.push_back(svg::moved(cx, static_cast<double>(static_cast<int>(ln.y + cy)), std::move(child.el)));
      }
    }

    svg::Elem grp = svg::group(std::move(objects));
    if (self.shape == "define-cat") {
      self.height += 16.0;
      self.el = svg::group({svg::moved(0.0, 16.0, std::move(grp))});
    } else {
      self.el = std::move(grp);
    }
    return self;
  }

  RenderedItem drawGlow(const Node& node) {
    RenderedItem self;
    self.kind = RenderedItem::Kind::Glow;
    if (!node.glowChild) return self;

    RenderedItem c = node.glowChild->isScriptNode()
                         ? drawScript(*node.glowChild, true)
                         : drawBlock(*node.glowChild);
    self.width = c.width;
    self.height = (c.kind == RenderedItem::Kind::Block && c.firstLineHeight > 0) ? c.firstLineHeight : c.height;
    self.firstLineHeight = self.height;
    self.isFinal = c.isFinal;

    double w = self.width;
    double h = self.height - 1.0;
    svg::Elem outline;
    if (node.glowChild->isScriptNode()) {
      if (!node.glowChild->isEmpty && node.glowChild->blocks[0] && node.glowChild->blocks[0]->isHat) {
        outline = hatRect(w, h);
      } else if (node.glowChild->isFinal) {
        outline = capRect(w, h);
      } else {
        outline = stackRect(w, h);
      }
    } else {
      outline = drawBlockSelf(c.shape, c.category, c.isFinal, false, false, w, h, {});
    }
    outline.attr("class", "sb3-diff sb3-diff-ins");
    self.el = svg::group({std::move(c.el), std::move(outline)});
    return self;
  }

  RenderedItem drawScript(const Node& node, bool inside) {
    RenderedItem self;
    self.kind = RenderedItem::Kind::Script;
    self.isFinal = node.isFinal;

    std::vector<svg::Elem> children;
    double y = 1.0;
    self.width = 0.0;

    for (const auto& blockNode : node.blocks) {
      if (!blockNode) continue;
      double x = inside ? 0.0 : 2.0;
      RenderedItem block;
      if (blockNode->isBlockNode()) block = drawBlock(*blockNode);
      else if (blockNode->isGlowNode()) block = drawGlow(*blockNode);
      else if (blockNode->isCommentNode()) block = drawComment(*blockNode);
      else continue;

      children.push_back(svg::moved(x, y, std::move(block.el)));
      self.width = std::max(self.width, block.width);

      std::string d = !block.diff.empty() ? block.diff : block.infoDiff;
      if (d == "-") {
        double dw = block.width;
        double dh = (block.firstLineHeight > 0.0) ? block.firstLineHeight : block.height;
        children.push_back(svg::moved(x, y + dh / 2.0 + 1.0, strikethroughLine(dw)));
        self.width = std::max(self.width, block.width);
      }

      y += block.height;

      if (blockNode->comment) {
        auto comment = drawComment(*blockNode->comment);
        double cx = block.innerWidth + 2.0 + 12.0;
        Padding3 pad = blockPadding(block.shape);
        double cy = y - block.height + (block.firstLineHeight - pad.commentY) / 2.0 + pad.commentY;
        children.push_back(svg::moved(cx, cy - comment.height / 2.0, std::move(comment.el)));
        self.width = std::max(self.width, cx + comment.width);
      }
    }

    self.height = y + 1.0;
    if (!inside && !node.blocks.empty()) {
      const auto& lastBlock = node.blocks.back();
      if (!node.isFinal && lastBlock && lastBlock->hasPuzzle) {
        self.height += 8.0;
      }
      if (lastBlock && lastBlock->isGlowNode()) {
        self.height += 7.0;
      }
    }

    self.el = svg::group(std::move(children));
    return self;
  }

  std::string styleName_;
  std::string iconStyle_;
  double scale_;
  bool includeStyle_;
  const TextMeasureFn& measureFn_;
};

} // namespace s3

RenderResult renderScratch3(
    const Document& doc,
    const RenderOptions& options,
    const TextMeasureFn& measureFn) {
  s3::Renderer3 r(options.style, options.scale, options.includeStyle, measureFn);
  return r.render(doc);
}

} // namespace xyo::render
