#include <algorithm>
#include <cmath>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ast.hpp"
#include "blocks.hpp"
#include "generated_assets.hpp"
#include "svg_builder.hpp"
#include "text_metrics.hpp"
#include "xyo_render/render.hpp"

namespace xyo::render {

namespace s2 {

constexpr std::string_view kDefaultFontFamily = "Lucida Grande, Verdana, Arial, DejaVu Sans, sans-serif";

struct IconMetrics {
  double width;
  double height;
  double dy = 0.0;
};

const std::unordered_map<std::string_view, IconMetrics> kIconMetrics = {
    {"greenFlag", {20, 21, -2}},
    {"stopSign", {20, 20, 0}},
    {"turnLeft", {15, 12, 1}},
    {"turnRight", {15, 12, 1}},
    {"loopArrow", {14, 11, 0}},
    {"addInput", {4, 8, 0}},
    {"delInput", {4, 8, 0}},
    {"list", {12, 14, 0}},
};

// SVG path primitives matching scratch2/draw.js exactly
std::string arc(double p1x, double p1y, double p2x, double p2y, double rx, double ry) {
  return "L " + svg::fmtNum(p1x) + " " + svg::fmtNum(p1y) + " A " + svg::fmtNum(rx) + " " +
         svg::fmtNum(ry) + " 0 0 1 " + svg::fmtNum(p2x) + " " + svg::fmtNum(p2y);
}

std::string arcw(double p1x, double p1y, double p2x, double p2y, double rx, double ry) {
  return "L " + svg::fmtNum(p1x) + " " + svg::fmtNum(p1y) + " A " + svg::fmtNum(rx) + " " +
         svg::fmtNum(ry) + " 0 0 0 " + svg::fmtNum(p2x) + " " + svg::fmtNum(p2y);
}

std::string roundedPath(double w, double h) {
  double r = h / 2.0;
  return "M " + svg::fmtNum(r) + " 0 " + arc(w - r, 0, w - r, h, r, r) + " " +
         arc(r, h, r, 0, r, r) + " Z";
}

svg::Elem roundedRect(double w, double h, std::string cls = "") {
  return svg::pathEl(roundedPath(w, h), std::move(cls));
}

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

std::string getTop(double w) {
  return "M 0 3 L 3 0 L 13 0 L 16 3 L 24 3 L 27 0 L " + svg::fmtNum(w - 3) + " 0 L " +
         svg::fmtNum(w) + " 3";
}

std::string getRightAndBottom(double w, double y, bool hasNotch, double inset) {
  std::string out = "L " + svg::fmtNum(w) + " " + svg::fmtNum(y - 3) + " L " +
                    svg::fmtNum(w - 3) + " " + svg::fmtNum(y);
  if (hasNotch) {
    out += " L " + svg::fmtNum(inset + 27) + " " + svg::fmtNum(y) +
           " L " + svg::fmtNum(inset + 24) + " " + svg::fmtNum(y + 3) +
           " L " + svg::fmtNum(inset + 16) + " " + svg::fmtNum(y + 3) +
           " L " + svg::fmtNum(inset + 13) + " " + svg::fmtNum(y);
  }
  if (inset > 0.0) {
    out += " L " + svg::fmtNum(inset + 2) + " " + svg::fmtNum(y) + " L " +
           svg::fmtNum(inset) + " " + svg::fmtNum(y + 2);
  } else {
    out += " L " + svg::fmtNum(inset + 3) + " " + svg::fmtNum(y) + " L 0 " + svg::fmtNum(y - 3);
  }
  return out;
}

std::string getArm(double w, double armTop) {
  return "L 15 " + svg::fmtNum(armTop - 2) + " L 17 " + svg::fmtNum(armTop) + " L " +
         svg::fmtNum(w - 3) + " " + svg::fmtNum(armTop) + " L " + svg::fmtNum(w) + " " +
         svg::fmtNum(armTop + 3);
}

svg::Elem stackRect(double w, double h, std::string cls = "") {
  return svg::pathEl(getTop(w) + " " + getRightAndBottom(w, h, true, 0) + " Z", std::move(cls));
}

std::string capPath(double w, double h) {
  return getTop(w) + " " + getRightAndBottom(w, h, false, 0) + " Z";
}

svg::Elem capRect(double w, double h, std::string cls = "") {
  return svg::pathEl(capPath(w, h), std::move(cls));
}

svg::Elem hatRect(double w, double h, std::string cls = "") {
  std::string p = "M 0 12 " + arc(0, 12, 80, 10, 80, 80) + " L " + svg::fmtNum(w - 3) +
                  " 10 L " + svg::fmtNum(w) + " 13 " + getRightAndBottom(w, h, true, 0) + " Z";
  return svg::pathEl(std::move(p), std::move(cls));
}

std::string curve(double p1x, double p1y, double p2x, double p2y, double roundness = 0.42) {
  double midX = (p1x + p2x) / 2.0;
  double midY = (p1y + p2y) / 2.0;
  double cx = std::round(midX + roundness * (p2y - p1y));
  double cy = std::round(midY - roundness * (p2x - p1x));
  return svg::fmtNum(cx) + " " + svg::fmtNum(cy) + " " + svg::fmtNum(p2x) + " " + svg::fmtNum(p2y);
}

svg::Elem procHatRect(double w, double h, std::string cls = "") {
  double q = 52.0;
  double y = h - q;
  double archRoundness = std::min(0.2, 35.0 / w);

  std::string basePath =
      "M 0 15 Q " + curve(0, 15, w, 15, archRoundness) + " " + getRightAndBottom(w, q, true, 0) +
      " M -1 13 Q " + curve(-1, 13, w + 1, 13, archRoundness) + " Q " +
      curve(w + 1, 13, w, 16, 0.6) + " Q " + curve(w, 16, 0, 16, -archRoundness) + " Q " +
      curve(0, 16, -1, 13, 0.6) + " Z";

  std::string capStr =
      "M -1 13 Q " + curve(-1, 13, w + 1, 13, archRoundness) + " Q " +
      curve(w + 1, 13, w, 16, 0.6) + " Q " + curve(w, 16, 0, 16, -archRoundness) + " Q " +
      curve(0, 16, -1, 13, 0.6) + " Z";

  return svg::moved(0, y, svg::group({svg::pathEl(basePath, std::move(cls)), svg::pathEl(capStr, "sb-define-hat-cap")}));
}

std::string translatePathS2(double dx, double dy, std::string_view path) {
  std::istringstream iss{std::string(path)};
  std::vector<std::string> parts;
  std::string tok;
  while (iss >> tok) parts.push_back(tok);

  std::string out;
  bool isX = true;
  for (std::size_t i = 0; i < parts.size(); ++i) {
    if (i > 0) out.push_back(' ');
    const std::string& part = parts[i];
    if (part == "A") {
      out += "A";
      for (int k = 0; k < 5 && i + 1 < parts.size(); ++k) {
        out.push_back(' ');
        out += parts[++i];
      }
      continue;
    }
    bool hasAlpha = false;
    for (char c : part) {
      if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
        hasAlpha = true;
        break;
      }
    }
    if (hasAlpha) {
      out += part;
    } else {
      double v = std::strtod(part.c_str(), nullptr);
      v += isX ? dx : dy;
      isX = !isX;
      out += svg::fmtNum(v);
    }
  }
  return out;
}

svg::Elem ringRect(double w, double h, double cy, double cw, double ch, std::string_view shape, std::string cls) {
  double r = 8.0;
  std::string inner = (shape == "reporter")
                          ? roundedPath(cw, ch)
                          : (shape == "boolean")
                                ? pointedPath(cw, ch)
                                : capPath(cw, ch);
  std::string p = "M " + svg::fmtNum(r) + " 0 " + arcw(r, 0, 0, r, r, r) + " " +
                  arcw(0, h - r, r, h, r, r) + " " + arcw(w - r, h, w, h - r, r, r) + " " +
                  arcw(w, r, w - r, 0, r, r) + " Z " +
                  translatePathS2(4.0, cy != 0.0 ? cy : 4.0, inner);
  return svg::pathEl(std::move(p), std::move(cls)).attr("fill-rule", "even-odd");
}

svg::Elem commentRect(double w, double h) {
  double r = 6.0;
  std::string p = "M " + svg::fmtNum(r) + " 0 " + arc(w - r, 0, w, r, r, r) + " " +
                  arc(w, h - r, w - r, h, r, r) + " " + arc(r, h, 0, h - r, r, r) + " " +
                  arc(0, r, r, 0, r, r) + " Z";
  return svg::pathEl(std::move(p), "sb-comment");
}

svg::Elem commentLine(double width) {
  return svg::moved(-width, 9, svg::rect(width, 2).attr("class", "sb-comment-line"));
}

svg::Elem strikethroughLine(double w) {
  return svg::pathEl("M 0 0 L " + svg::fmtNum(w) + " 0", "sb-diff sb-diff-del");
}

svg::Elem darkRect(double w, double h, std::string_view category, svg::Elem el) {
  el.attr("class", "sb-" + std::string(category) + " sb-darker");
  svg::Elem g = svg::group({std::move(el)});
  g.attrNum("width", w).attrNum("height", h);
  return g;
}

// ============================================================================
// Scratch 2 Layout & Drawing Engine
// ============================================================================

struct Padding2 {
  double pt;
  double px;
  double pb;
};

Padding2 blockPadding(std::string_view shape) {
  if (shape == "hat" || shape == "cat") return {15, 6, 2};
  if (shape == "define-hat" || shape == "define-cat") return {21, 8, 9};
  if (shape == "reporter") return {3, 4, 1};
  if (shape == "boolean") return {3, 4, 2};
  if (shape == "cap") return {6, 6, 2};
  if (shape == "c-block" || shape == "if-block") return {3, 6, 2};
  if (shape == "ring") return {4, 4, 2};
  return {4, 6, 2};
}

struct RenderedItem2 {
  enum class Kind { Label, Icon, Input, Block, Comment, Glow, Script };
  Kind kind;
  svg::Elem el;
  double width = 0;
  double height = 0;
  double innerWidth = 0;
  double firstLineHeight = 0;
  double x = 0;
  double y = 0;
  double dy = 0;
  bool isArrow = false;
  bool isRound = false;
  bool isBoolean = false;
  bool isInset = false;
  bool isStack = false;
  bool isFinal = false;
  bool isHat = false;
  bool isCommand = false;
  bool isOutline = false;
  bool isReporter = false;
  bool isRing = false;
  bool hasScript = false;
  std::string shape;
  std::string category;
  std::string color;
  std::string diff;
  std::string infoDiff;
};

struct BlockLine2 {
  bool isScript = false;
  double y = 0;
  double width = 0;
  double height = 0;
  svg::Elem scriptEl;
  std::vector<RenderedItem2> children;
};

class Renderer2 {
 public:
  Renderer2(double scale, bool includeStyle, const TextMeasureFn& measureFn)
      : scale_(scale > 0 ? scale : 1.0), includeStyle_(includeStyle), measureFn_(measureFn) {}

  RenderResult render(const Document& doc) {
    double width = 0.0;
    double height = 0.0;
    std::vector<svg::Elem> elements;

    for (const auto& script : doc.scripts) {
      if (!script) continue;
      if (height > 0.0) height += 10.0;
      auto sItem = drawScript(*script, false);
      elements.push_back(svg::moved(0, height, std::move(sItem.el)));
      height += sItem.height;
      width = std::max(width, sItem.width + 4.0);
    }

    svg::Elem root = svg::Elem::make("svg");
    root.attr("xmlns", "http://www.w3.org/2000/svg")
        .attr("version", "1.1")
        .attrNum("width", width * scale_)
        .attrNum("height", height * scale_)
        .attr("viewBox", "0 0 " + svg::fmtNum(width) + " " + svg::fmtNum(height))
        .attr("class", "scratchblocks-style-scratch2");

    svg::Elem defs = svg::Elem::make("defs");
    if (includeStyle_) {
      svg::Elem styleEl = svg::Elem::make("style");
      styleEl.rawXml = std::string(assets::kScratch2Css);
      defs.addChild(std::move(styleEl));
    }
    defs.addChild(svg::Elem::raw(std::string(assets::kScratch2FiltersXml)));
    defs.addChild(svg::Elem::raw(std::string(assets::kScratch2IconsXml)));
    root.addChild(std::move(defs));
    root.addChild(svg::group(std::move(elements)));

    return RenderResult{root.serialize(), width, height};
  }

 private:
  double measureLabel(std::string_view value, std::string_view cls) {
    std::string font;
    if (cls.find("comment-label") != std::string_view::npos) {
      font = "bold 12px Helvetica, Arial, DejaVu Sans, sans-serif";
    } else if (cls.find("literal") != std::string_view::npos) {
      font = "normal 9px " + std::string(kDefaultFontFamily);
    } else {
      font = "bold 10px " + std::string(kDefaultFontFamily);
    }
    return measureTextWidth(value, font, true, measureFn_);
  }

  RenderedItem2 drawLabel(const Node& node) {
    RenderedItem2 item;
    item.kind = RenderedItem2::Kind::Label;
    std::string cls = "sb-" + node.cls;
    item.width = measureLabel(node.value, node.cls);
    item.height = 12.0;
    item.el = svg::textEl(0, 10, node.value, "sb-label " + cls);
    return item;
  }

  RenderedItem2 drawIcon(std::string_view name) {
    RenderedItem2 item;
    item.kind = RenderedItem2::Kind::Icon;
    item.isArrow = (name == "loopArrow");
    auto it = kIconMetrics.find(name);
    if (it != kIconMetrics.end()) {
      item.width = it->second.width;
      item.height = it->second.height;
      item.dy = it->second.dy;
    } else {
      item.width = 16;
      item.height = 16;
    }
    item.el = svg::useSymbol("#" + std::string(name));
    return item;
  }

  RenderedItem2 drawInput(const Node& node, std::string_view parentCategory, std::string_view parentColor) {
    RenderedItem2 item;
    item.kind = RenderedItem2::Kind::Input;
    item.shape = node.inputShape;
    item.isRound = node.isRound;
    item.isBoolean = node.isBoolean;
    item.isInset = node.isInset;
    item.isStack = node.isStack;

    double w = 0;
    RenderedItem2 lbl;
    bool hasLbl = false;
    if (node.hasLabel && node.label) {
      lbl = drawLabel(*node.label);
      hasLbl = true;
      double pad = (node.inputShape == "string" || node.inputShape == "number-dropdown") ? 6.0 : 9.0;
      w = std::max(14.0, lbl.width + pad);
    } else {
      w = node.isInset ? 30.0 : (node.isColor ? 13.0 : 14.0);
    }
    if (node.hasArrow) w += 10.0;
    item.width = w;
    double h = (item.height = (node.isRound || node.isColor) ? 13.0 : 14.0);

    svg::Elem shapeEl;
    if (node.inputShape == "number" || node.inputShape == "number-dropdown" || node.inputShape == "reporter") {
      shapeEl = roundedRect(w, h);
    } else if (node.inputShape == "boolean") {
      shapeEl = pointedRect(w, h);
    } else if (node.inputShape == "stack") {
      shapeEl = stackRect(w, h);
    } else {
      shapeEl = svg::rect(w, h);
    }

    if (node.isColor) {
      shapeEl.attr("fill", node.value);
    } else if (node.isDarker) {
      shapeEl = darkRect(w, h, parentCategory, std::move(shapeEl));
      if (!parentColor.empty()) {
        shapeEl.attr("fill", std::string(parentColor));
      }
    }
    shapeEl.attr("class", "sb-input sb-input-" + node.inputShape);

    svg::Elem result = svg::group({std::move(shapeEl)});
    if (hasLbl) {
      double lx = node.isRound ? 5.0 : 4.0;
      result.addChild(svg::moved(lx, 0, std::move(lbl.el)));
    }
    if (node.hasArrow) {
      double ay = (node.inputShape == "dropdown") ? 5.0 : 4.0;
      svg::Elem poly = svg::Elem::make("polygon");
      poly.attr("points", "7 0 3.5 4 0 0").attr("fill", "#000").attr("opacity", "0.6");
      result.addChild(svg::moved(w - 10.0, ay, std::move(poly)));
    }
    item.el = std::move(result);
    return item;
  }

  RenderedItem2 drawComment(const Node& node) {
    RenderedItem2 item;
    item.kind = RenderedItem2::Kind::Comment;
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

  double minDistance(const RenderedItem2& block, const RenderedItem2& child) const {
    if (block.isBoolean) {
      if (child.isReporter) return static_cast<double>(static_cast<int>(4.0 + child.height / 4.0));
      if (child.kind == RenderedItem2::Kind::Label) return static_cast<double>(static_cast<int>(5.0 + child.height / 2.0));
      if (child.isBoolean || child.shape == "boolean") return 5.0;
      return static_cast<double>(static_cast<int>(2.0 + child.height / 2.0));
    }
    if (block.isReporter) {
      if ((child.kind == RenderedItem2::Kind::Input && child.isRound) ||
          ((child.isReporter || child.isBoolean) && !child.hasScript)) {
        return 0.0;
      }
      if (child.kind == RenderedItem2::Kind::Label) return static_cast<double>(static_cast<int>(2.0 + child.height / 2.0));
      return static_cast<double>(static_cast<int>(-2.0 + child.height / 2.0));
    }
    return 0.0;
  }

  svg::Elem drawBlockSelf(
      const std::string& shape,
      const std::string& category,
      bool isFinal,
      bool isRing,
      const RenderedItem2* ringChild,
      double w,
      double h,
      const std::vector<BlockLine2>& lines) {
    std::string cls = "sb-" + category + " sb-bevel";

    if (lines.size() > 1) {
      double y = lines[0].height;
      std::string p = getTop(w) + " " + getRightAndBottom(w, y, true, 15.0);
      for (std::size_t i = 1; i + 1 < lines.size(); i += 2) {
        bool isLast = (i + 2 == lines.size());
        y += lines[i].height - 3.0;
        p += " " + getArm(w, y);
        bool hasNotch = !(isLast && isFinal);
        double inset = isLast ? 0.0 : 15.0;
        y += lines[i + 1].height + 3.0;
        p += " " + getRightAndBottom(w, y, hasNotch, inset);
      }
      return svg::pathEl(std::move(p), std::move(cls));
    }

    if (shape == "outline") {
      return stackRect(w, h, "sb-outline");
    }

    if (isRing && ringChild &&
        (ringChild->isStack || ringChild->kind == RenderedItem2::Kind::Block ||
         ringChild->kind == RenderedItem2::Kind::Script)) {
      std::string innerShape = (ringChild->kind == RenderedItem2::Kind::Script)
                                   ? "stack"
                                   : ringChild->shape;
      return ringRect(w, h, ringChild->y, ringChild->width, ringChild->height, innerShape, std::move(cls));
    }

    if (shape == "cap") return capRect(w, h, std::move(cls));
    if (shape == "reporter" || shape == "ring") return roundedRect(w, h, std::move(cls));
    if (shape == "boolean") return pointedRect(w, h, std::move(cls));
    if (shape == "hat" || shape == "cat") return hatRect(w, h, std::move(cls));
    if (shape == "define-hat" || shape == "define-cat") return procHatRect(w, h, std::move(cls));
    return stackRect(w, h, std::move(cls));
  }

  RenderedItem2 drawBlock(const Node& node) {
    RenderedItem2 self;
    self.kind = RenderedItem2::Kind::Block;
    self.shape = node.info.shape;
    self.category = resolveAliasExtension(node.info.category);
    std::string movedCat = resolveMovedExtension(self.category);
    if (!movedCat.empty()) {
      self.category = movedCat;
    } else if (isExtensionCategory(self.category)) {
      self.category = "extension";
    }
    self.color = node.info.color;
    self.diff = node.diff;
    self.infoDiff = node.info.diff;
    self.isFinal = node.isFinal;
    self.isHat = node.isHat;
    self.isCommand = node.isCommand;
    self.isOutline = node.isOutline;
    self.isReporter = node.isReporter;
    self.isBoolean = node.isBlockBoolean;
    self.isRing = node.isRing;
    self.hasScript = node.hasScript;

    std::vector<NodePtr> rawChildren = node.children;
    if (node.info.isRTL) {
      std::size_t start = 0;
      for (std::size_t i = 0; i < rawChildren.size(); ++i) {
        if (rawChildren[i] && rawChildren[i]->isScriptNode()) {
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
    Padding2 pad = blockPadding(self.shape);
    double pt = pad.pt;
    double px = pad.px;
    double pb = pad.pb;

    double y = 0.0;
    auto makeLine = [&](double ly) {
      BlockLine2 bl;
      bl.isScript = false;
      bl.y = ly;
      bl.width = 0.0;
      bl.height = (ly != 0.0) ? 13.0 : 16.0;
      return bl;
    };

    double innerWidth = 0.0;
    double scriptWidth = 0.0;
    std::vector<BlockLine2> lines;
    BlockLine2 line = makeLine(y);

    auto pushLine = [&](bool isLast) {
      if (lines.empty()) {
        line.height += pt + pb;
      } else {
        line.height += isLast ? 0.0 : 2.0;
        line.y -= 1.0;
      }
      y += line.height;
      lines.push_back(std::move(line));
    };

    for (std::size_t i = 0; i < rawChildren.size(); ++i) {
      const auto& cn = rawChildren[i];
      if (!cn) continue;
      RenderedItem2 child;
      switch (cn->kind) {
        case NodeKind::Label: child = drawLabel(*cn); break;
        case NodeKind::Icon: child = drawIcon(cn->iconName); break;
        case NodeKind::Input: child = drawInput(*cn, self.category, self.color); break;
        case NodeKind::Block: child = drawBlock(*cn); break;
        case NodeKind::Glow: child = drawGlow(*cn); break;
        case NodeKind::Script: child = drawScript(*cn, true); break;
        case NodeKind::Comment: child = drawComment(*cn); break;
      }

      if (child.kind == RenderedItem2::Kind::Script && self.isCommand) {
        self.hasScript = true;
        pushLine(false);
        BlockLine2 sl;
        sl.isScript = true;
        sl.y = y;
        sl.width = child.width;
        scriptWidth = std::max(scriptWidth, std::max(1.0, child.width));
        sl.height = std::max(12.0, child.height) + 3.0;
        sl.scriptEl = std::move(child.el);
        y += sl.height;
        lines.push_back(std::move(sl));
        line = makeLine(y);
      } else if (child.isArrow) {
        line.children.push_back(std::move(child));
      } else {
        double cmw = (i > 0) ? 30.0 : 0.0;
        double md = self.isCommand ? 0.0 : minDistance(self, child);
        double mw = self.isCommand
                        ? ((child.kind == RenderedItem2::Kind::Block ||
                            child.kind == RenderedItem2::Kind::Input)
                               ? cmw
                               : 0.0)
                        : md;
        if (mw > 0.0 && lines.empty() && line.width < mw - px) {
          line.width = mw - px;
        }
        child.x = line.width;
        line.width += child.width;
        innerWidth = std::max(innerWidth, line.width + std::max(0.0, md - px));
        line.width += 4.0;
        if (child.kind != RenderedItem2::Kind::Label) {
          line.height = std::max(line.height, child.height);
        }
        line.children.push_back(std::move(child));
      }
    }
    pushLine(true);

    double minW = (self.isHat || self.hasScript)
                      ? 83.0
                      : (self.isCommand || self.isOutline || self.isRing)
                            ? 39.0
                            : 20.0;
    innerWidth = std::max(innerWidth + px * 2.0, minW);
    self.height = y;
    self.width = scriptWidth > 0.0 ? std::max(innerWidth, 15.0 + scriptWidth) : innerWidth;
    if (isDefine) {
      double p = std::min(26.0, static_cast<double>(static_cast<int>(3.5 + 0.13 * innerWidth))) - 18.0;
      self.height += p;
      pt += 2.0 * p;
    }
    self.firstLineHeight = lines.empty() ? 0.0 : lines[0].height;
    self.innerWidth = innerWidth;

    std::vector<svg::Elem> objects;
    RenderedItem2* ringFirstChild = nullptr;

    for (auto& ln : lines) {
      if (ln.isScript) {
        objects.push_back(svg::moved(15.0, ln.y, std::move(ln.scriptEl)));
        continue;
      }
      double h = ln.height;
      for (auto& child : ln.children) {
        if (child.isArrow) {
          objects.push_back(svg::moved(innerWidth - 15.0, self.height - 3.0, std::move(child.el)));
          continue;
        }
        double cy = pt + (h - child.height - pt - pb) / 2.0 - 1.0;
        if (isDefine && child.kind == RenderedItem2::Kind::Label) {
          cy += 3.0;
        } else if (child.kind == RenderedItem2::Kind::Icon) {
          cy += static_cast<int>(child.dy);
        }
        if (self.isRing) {
          child.y = static_cast<double>(static_cast<int>(ln.y + cy));
          if (!ringFirstChild) ringFirstChild = &child;
          if (child.isInset) continue;
        }
        objects.push_back(svg::moved(px + child.x, static_cast<double>(static_cast<int>(ln.y + cy)), std::move(child.el)));
      }
    }

    svg::Elem bg = drawBlockSelf(
        self.shape, self.category, self.isFinal, self.isRing, ringFirstChild, innerWidth, self.height, lines);
    if (!self.color.empty()) {
      bg.attr("fill", self.color);
    }
    objects.insert(objects.begin(), std::move(bg));
    self.el = svg::group(std::move(objects));
    return self;
  }

  RenderedItem2 drawGlow(const Node& node) {
    RenderedItem2 self;
    self.kind = RenderedItem2::Kind::Glow;
    if (!node.glowChild) return self;

    RenderedItem2 c = node.glowChild->isScriptNode()
                          ? drawScript(*node.glowChild, true)
                          : drawBlock(*node.glowChild);
    self.width = c.width;
    self.height = (c.kind == RenderedItem2::Kind::Block && c.firstLineHeight > 0) ? c.firstLineHeight : c.height;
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
      outline = drawBlockSelf(c.shape, c.category, c.isFinal, false, nullptr, w, h, {});
    }
    outline.attr("class", "sb-diff sb-diff-ins");
    self.el = svg::group({std::move(c.el), std::move(outline)});
    return self;
  }

  RenderedItem2 drawScript(const Node& node, bool inside) {
    RenderedItem2 self;
    self.kind = RenderedItem2::Kind::Script;
    self.isFinal = node.isFinal;

    std::vector<svg::Elem> children;
    double y = 0.0;
    self.width = 0.0;

    for (const auto& blockNode : node.blocks) {
      if (!blockNode) continue;
      double x = inside ? 0.0 : 2.0;
      RenderedItem2 block;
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
        double cy = y - block.height + block.firstLineHeight / 2.0;
        children.push_back(svg::moved(cx, cy - comment.height / 2.0, std::move(comment.el)));
        self.width = std::max(self.width, cx + comment.width);
      }
    }

    self.height = y;
    if (!inside && !node.isFinal) {
      self.height += 3.0;
    }
    if (!inside && !node.blocks.empty() && node.blocks.back() && node.blocks.back()->isGlowNode()) {
      self.height += 2.0;
    }
    self.el = svg::group(std::move(children));
    return self;
  }

  double scale_;
  bool includeStyle_;
  const TextMeasureFn& measureFn_;
};

} // namespace s2

RenderResult renderScratch2(
    const Document& doc,
    const RenderOptions& options,
    const TextMeasureFn& measureFn) {
  s2::Renderer2 r(options.scale, options.includeStyle, measureFn);
  return r.render(doc);
}

} // namespace xyo::render
