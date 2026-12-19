#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "ast.hpp"
#include "blocks.hpp"
#include "generated_assets.hpp"
#include "svg_builder.hpp"
#include "text_metrics.hpp"
#include "xyo_render/render.hpp"

namespace xyo::render {

// Forward declarations of style renderers
RenderResult renderScratch3(const Document& doc, const RenderOptions& options, const TextMeasureFn& measureFn);
RenderResult renderScratch2(const Document& doc, const RenderOptions& options, const TextMeasureFn& measureFn);

namespace {

inline double finitePos(double value, double fallback) {
  return (std::isfinite(value) && value > 0.0) ? value : fallback;
}

inline double round2(double value) {
  double r = std::round(value * 100.0) / 100.0;
  return (std::abs(r) < 1e-9) ? 0.0 : r;
}

inline std::string nStr(double value) {
  return svg::fmtFixed2(value);
}

} // namespace

// ============================================================================
// Astro scratchGeometry.ts 100% compatible path generators
// Exact port of apps/web/src/components/scratchGeometry.ts
// ============================================================================

std::string astroTranslatePath(std::string_view path, double dx, double dy) {
  std::vector<std::string> tokens;
  std::size_t i = 0;
  while (i < path.size()) {
    char c = path[i];
    if (c == 'M' || c == 'L' || c == 'H' || c == 'V' || c == 'Q' || c == 'C' || c == 'Z' ||
        c == 'm' || c == 'l' || c == 'h' || c == 'v' || c == 'q' || c == 'c' || c == 'z') {
      tokens.emplace_back(1, c);
      ++i;
      continue;
    }
    if (c == '+' || c == '-' || c == '.' || (c >= '0' && c <= '9')) {
      std::size_t start = i;
      if (path[i] == '+' || path[i] == '-') ++i;
      while (i < path.size() && path[i] >= '0' && path[i] <= '9') ++i;
      if (i < path.size() && path[i] == '.') {
        ++i;
        while (i < path.size() && path[i] >= '0' && path[i] <= '9') ++i;
      }
      if (i < path.size() && (path[i] == 'e' || path[i] == 'E')) {
        std::size_t ePos = i++;
        if (i < path.size() && (path[i] == '+' || path[i] == '-')) ++i;
        if (i < path.size() && path[i] >= '0' && path[i] <= '9') {
          while (i < path.size() && path[i] >= '0' && path[i] <= '9') ++i;
        } else {
          i = ePos;
        }
      }
      if (i > start) {
        tokens.emplace_back(path.substr(start, i - start));
        continue;
      }
    }
    ++i;
  }

  char command = '\0';
  int index = 0;
  std::string out;
  for (std::size_t t = 0; t < tokens.size(); ++t) {
    if (t > 0) out.push_back(' ');
    const std::string& tok = tokens[t];
    if (tok.size() == 1 && (tok[0] == 'M' || tok[0] == 'L' || tok[0] == 'H' || tok[0] == 'V' ||
                            tok[0] == 'Q' || tok[0] == 'C' || tok[0] == 'Z')) {
      command = tok[0];
      index = 0;
      out += tok;
      continue;
    }
    double val = std::strtod(tok.c_str(), nullptr);
    double offset = (command == 'H') ? dx : (command == 'V') ? dy : ((index % 2 == 0) ? dx : dy);
    ++index;
    out += nStr(val + offset);
  }
  return out;
}

std::string astroBlockPath(std::string_view kind, double width, double height, double headHeight) {
  double w = round2(std::max(16.0, finitePos(width, 240.0)));
  double h = round2(std::max(16.0, finitePos(height, 48.0)));
  double right = w - 1.0;
  double bottom = h - 1.0;

  auto roundRect = [&](double radius) -> std::string {
    double r = round2(std::min({radius, (w - 2.0) / 2.0, (h - 2.0) / 2.0}));
    return "M" + nStr(1.0 + r) + " 1H" + nStr(right - r) + "Q" + nStr(right) + " 1 " +
           nStr(right) + " " + nStr(1.0 + r) + "V" + nStr(bottom - r) + "Q" + nStr(right) + " " +
           nStr(bottom) + " " + nStr(right - r) + " " + nStr(bottom) + "H" + nStr(1.0 + r) + "Q1 " +
           nStr(bottom) + " 1 " + nStr(bottom - r) + "V" + nStr(1.0 + r) + "Q1 1 " + nStr(1.0 + r) +
           " 1Z";
  };

  if (kind == "reporter") return roundRect(h / 2.0);
  if (kind == "field") return roundRect(5.0);
  if (kind == "boolean") {
    double point = round2(std::min((h - 2.0) / 2.0, (w - 2.0) / 3.0));
    return "M" + nStr(1.0 + point) + " 1H" + nStr(right - point) + "L" + nStr(right) + " " +
           nStr(h / 2.0) + "L" + nStr(right - point) + " " + nStr(bottom) + "H" + nStr(1.0 + point) +
           "L1 " + nStr(h / 2.0) + "Z";
  }

  if (w < 80.0 || h < 30.0) return roundRect(4.0);

  const std::string top = "M5 1H18Q20 1 22 3L24 5Q25 7 28 7H40Q43 7 44 5L46 3Q48 1 50 1";
  auto lower = [](double y) -> std::string {
    return "H50Q48 " + nStr(y) + " 46 " + nStr(y + 2.0) + "L44 " + nStr(y + 4.0) + "Q43 " +
           nStr(y + 6.0) + " 40 " + nStr(y + 6.0) + "H28Q25 " + nStr(y + 6.0) + " 24 " +
           nStr(y + 4.0) + "L22 " + nStr(y + 2.0) + "Q20 " + nStr(y) + " 18 " + nStr(y) + "H5Q1 " +
           nStr(y) + " 1 " + nStr(y - 4.0);
  };

  if (kind == "hat") {
    return "M1 22C16 1 46 -2 74 12H" + nStr(w - 5.0) + "Q" + nStr(right) + " 12 " + nStr(right) +
           " 16V" + nStr(h - 11.0) + "Q" + nStr(right) + " " + nStr(h - 7.0) + " " + nStr(w - 5.0) +
           " " + nStr(h - 7.0) + lower(h - 7.0) + "V22Z";
  }
  if (kind == "cap") {
    return top + "H" + nStr(w - 5.0) + "Q" + nStr(right) + " 1 " + nStr(right) + " 5V" +
           nStr(h - 11.0) + "Q" + nStr(right) + " " + nStr(bottom) + " " + nStr(w - 11.0) + " " +
           nStr(bottom) + "H11Q1 " + nStr(bottom) + " 1 " + nStr(h - 11.0) + "V5Q1 1 5 1Z";
  }
  if (kind == "c" && h >= 70.0) {
    double head = round2(std::min(h - 35.0, std::max(24.0, finitePos(headHeight, 46.0) - 7.0)));
    double floor = h - 25.0;
    double rail = 19.0;
    return top + "H" + nStr(w - 5.0) + "Q" + nStr(right) + " 1 " + nStr(right) + " 5V" +
           nStr(head - 4.0) + "Q" + nStr(right) + " " + nStr(head) + " " + nStr(w - 5.0) + " " +
           nStr(head) + "H" + nStr(rail + 49.0) + "Q" + nStr(rail + 47.0) + " " + nStr(head) + " " +
           nStr(rail + 45.0) + " " + nStr(head + 2.0) + "L" + nStr(rail + 43.0) + " " +
           nStr(head + 4.0) + "Q" + nStr(rail + 42.0) + " " + nStr(head + 6.0) + " " +
           nStr(rail + 39.0) + " " + nStr(head + 6.0) + "H" + nStr(rail + 27.0) + "Q" +
           nStr(rail + 24.0) + " " + nStr(head + 6.0) + " " + nStr(rail + 23.0) + " " +
           nStr(head + 4.0) + "L" + nStr(rail + 21.0) + " " + nStr(head + 2.0) + "Q" +
           nStr(rail + 19.0) + " " + nStr(head) + " " + nStr(rail + 17.0) + " " + nStr(head) + "H" +
           nStr(rail + 4.0) + "Q" + nStr(rail) + " " + nStr(head) + " " + nStr(rail) + " " +
           nStr(head + 4.0) + "V" + nStr(floor - 4.0) + "Q" + nStr(rail) + " " + nStr(floor) + " " +
           nStr(rail + 4.0) + " " + nStr(floor) + "H" + nStr(rail + 17.0) + "Q" +
           nStr(rail + 19.0) + " " + nStr(floor) + " " + nStr(rail + 21.0) + " " +
           nStr(floor + 2.0) + "L" + nStr(rail + 23.0) + " " + nStr(floor + 4.0) + "Q" +
           nStr(rail + 24.0) + " " + nStr(floor + 6.0) + " " + nStr(rail + 27.0) + " " +
           nStr(floor + 6.0) + "H" + nStr(rail + 39.0) + "Q" + nStr(rail + 42.0) + " " +
           nStr(floor + 6.0) + " " + nStr(rail + 43.0) + " " + nStr(floor + 4.0) + "L" +
           nStr(rail + 45.0) + " " + nStr(floor + 2.0) + "Q" + nStr(rail + 47.0) + " " +
           nStr(floor) + " " + nStr(rail + 49.0) + " " + nStr(floor) + "H" + nStr(w - 5.0) + "Q" +
           nStr(right) + " " + nStr(floor) + " " + nStr(right) + " " + nStr(floor + 4.0) + "V" +
           nStr(h - 11.0) + "Q" + nStr(right) + " " + nStr(h - 7.0) + " " + nStr(w - 5.0) + " " +
           nStr(h - 7.0) + lower(h - 7.0) + "V5Q1 1 5 1Z";
  }

  return top + "H" + nStr(w - 5.0) + "Q" + nStr(right) + " 1 " + nStr(right) + " 5V" +
         nStr(h - 11.0) + "Q" + nStr(right) + " " + nStr(h - 7.0) + " " + nStr(w - 5.0) + " " +
         nStr(h - 7.0) + lower(h - 7.0) + "V5Q1 1 5 1Z";
}

// ============================================================================
// XYO Monochrome Geometric Outline Renderer (style: "xyo")
// Matches apps/web/src/components/ScratchBlock.astro & ScratchScript.astro
// ============================================================================

namespace xyo_style {

constexpr std::string_view kXyoCss = R"XYO_CSS(
.xyo-sb-outline {
  fill: none;
  stroke: var(--sb-stroke, currentColor);
  stroke-width: 1.5;
  stroke-linecap: round;
  stroke-linejoin: round;
  vector-effect: non-scaling-stroke;
}
.xyo-sb-field {
  fill: none;
  stroke: var(--sl-color-gray-3, var(--sb-stroke, currentColor));
  stroke-width: 1.5;
  stroke-linecap: round;
  stroke-linejoin: round;
  vector-effect: non-scaling-stroke;
}
.xyo-sb-inline {
  fill: none;
  stroke: var(--sb-stroke, currentColor);
  stroke-width: 1.5;
  stroke-linecap: round;
  stroke-linejoin: round;
  vector-effect: non-scaling-stroke;
}
.xyo-sb-label {
  fill: var(--sl-color-white, currentColor);
  font-family: var(--sl-font, 'Geist', 'Helvetica Neue', Helvetica, Arial, sans-serif);
  font-size: 14px;
  font-weight: 500;
}
.xyo-sb-field-label {
  fill: var(--sl-color-white, currentColor);
  font-family: var(--sl-font, 'Geist', 'Helvetica Neue', Helvetica, Arial, sans-serif);
  font-size: 14px;
  font-weight: 500;
  font-variant-numeric: tabular-nums;
}
.xyo-sb-icon {
  fill: none;
  stroke: var(--sl-color-white, currentColor);
  stroke-width: 1.5;
  stroke-linecap: round;
  stroke-linejoin: round;
}
.xyo-sb-comment-box {
  fill: none;
  stroke: var(--sl-color-gray-3, currentColor);
  stroke-width: 1.25;
  stroke-dasharray: 4 3;
}
.xyo-sb-comment-line {
  stroke: var(--sl-color-gray-3, currentColor);
  stroke-width: 1.25;
}
.xyo-sb-comment-label {
  fill: var(--sl-color-gray-2, currentColor);
  font-family: var(--sl-font-mono, 'Geist Mono', monospace);
  font-size: 12px;
  font-weight: 400;
}
.xyo-sb-diff-del {
  stroke: var(--sl-color-white, currentColor);
  stroke-width: 2;
}
.xyo-sb-diff-ins {
  fill: none;
  stroke: var(--sl-color-white, currentColor);
  stroke-width: 2.5;
}
@media print {
  .xyo-sb-outline, .xyo-sb-inline { stroke: #444; }
  .xyo-sb-field { stroke: #666; }
  .xyo-sb-label, .xyo-sb-field-label { fill: #111; }
}
)XYO_CSS";

constexpr std::string_view kXyoFont = "500 14px Geist, Helvetica Neue, Helvetica, sans-serif";
constexpr double kOverlap = 8.0;
constexpr double kGap = 6.0;
constexpr double kRail = 18.0;

struct Box {
  double width = 0;
  double height = 0;
  double headHeight = 46;
  std::vector<std::string> outlinePaths; // Combined into single stroke path per script
  std::vector<svg::Elem> content;        // Labels, inline outlines, icons
};

class XyoRenderer {
 public:
  XyoRenderer(double scale, bool includeStyle, const TextMeasureFn& measureFn)
      : scale_(scale > 0 ? scale : 1.0), includeStyle_(includeStyle), measureFn_(measureFn) {}

  RenderResult render(const Document& doc) {
    double totalW = 0.0;
    double totalH = 0.0;
    std::vector<svg::Elem> scriptGroups;

    for (std::size_t i = 0; i < doc.scripts.size(); ++i) {
      if (!doc.scripts[i]) continue;
      if (totalH > 0.0) totalH += 24.0;
      Box sb = layoutScript(*doc.scripts[i], 0.0, 0.0);

      svg::Elem grp = svg::group();
      if (!sb.outlinePaths.empty()) {
        std::string combined;
        for (std::size_t p = 0; p < sb.outlinePaths.size(); ++p) {
          if (p > 0) combined.push_back(' ');
          combined += sb.outlinePaths[p];
        }
        grp.addChild(svg::pathEl(std::move(combined), "xyo-sb-outline"));
      }
      for (auto& el : sb.content) {
        grp.addChild(std::move(el));
      }
      scriptGroups.push_back(svg::moved(2.0, totalH + 2.0, std::move(grp)));
      totalW = std::max(totalW, sb.width + 4.0);
      totalH += sb.height + 4.0;
    }

    svg::Elem root = svg::Elem::make("svg");
    root.attr("xmlns", "http://www.w3.org/2000/svg")
        .attr("version", "1.1")
        .attrNum("width", totalW * scale_)
        .attrNum("height", totalH * scale_)
        .attr("viewBox", "0 0 " + svg::fmtNum(totalW) + " " + svg::fmtNum(totalH))
        .attr("class", "scratchblocks-style-xyo");

    if (includeStyle_) {
      svg::Elem defs = svg::Elem::make("defs");
      svg::Elem styleEl = svg::Elem::make("style");
      styleEl.rawXml = std::string(kXyoCss);
      defs.addChild(std::move(styleEl));
      root.addChild(std::move(defs));
    }

    root.addChild(svg::group(std::move(scriptGroups)));
    return RenderResult{root.serialize(), totalW, totalH};
  }

 private:
  double measure(std::string_view text) {
    return measureTextWidth(text, kXyoFont, false, measureFn_);
  }

  struct InlineItem {
    double width = 0;
    double height = 30;
    svg::Elem el;
  };

  InlineItem layoutIcon(std::string_view name) {
    InlineItem item;
    if (name == "greenFlag") {
      item.width = 22.0;
      item.height = 22.0;
      svg::Elem g = svg::group();
      g.addChild(svg::pathEl("M5 19V4M6 4Q9.5 1.5 13 4T20 4V13.5Q16.5 16 13 13.5T6 13.5", "xyo-sb-icon"));
      item.el = std::move(g);
    } else if (name == "turnRight") {
      item.width = 18.0;
      item.height = 18.0;
      svg::Elem g = svg::group();
      g.addChild(svg::pathEl("M9 3A6 6 0 1 1 3 9M9 3L13 3M9 3L9 7", "xyo-sb-icon"));
      item.el = std::move(g);
    } else if (name == "turnLeft") {
      item.width = 18.0;
      item.height = 18.0;
      svg::Elem g = svg::group();
      g.addChild(svg::pathEl("M9 3A6 6 0 1 0 15 9M9 3L5 3M9 3L9 7", "xyo-sb-icon"));
      item.el = std::move(g);
    } else if (name == "loopArrow") {
      item.width = 16.0;
      item.height = 14.0;
      item.el = svg::pathEl("M2 10H11V4M8 7L11 4L14 7", "xyo-sb-icon");
    } else {
      item.width = 14.0;
      item.height = 14.0;
      item.el = svg::textEl(0, 12, "●", "xyo-sb-label");
    }
    return item;
  }

  InlineItem layoutInlineNode(const Node& node) {
    InlineItem item;
    if (node.isLabelNode()) {
      item.width = measure(node.value);
      item.height = 20.0;
      item.el = svg::textEl(0, 14.5, node.value, "xyo-sb-label");
      return item;
    }
    if (node.isIconNode()) {
      return layoutIcon(node.iconName);
    }
    if (node.isInputNode()) {
      if (node.isBoolean) {
        item.width = 44.0;
        item.height = 30.0;
        item.el = svg::pathEl(astroBlockPath("boolean", item.width, item.height), "xyo-sb-field");
        return item;
      }
      if (node.isColor) {
        item.width = 36.0;
        item.height = 30.0;
        svg::Elem g = svg::group();
        g.addChild(svg::pathEl(astroBlockPath("field", item.width, item.height), "xyo-sb-field")
                       .attr("fill", node.value));
        item.el = std::move(g);
        return item;
      }
      std::string text = node.value;
      double tw = measure(text);
      double arrowW = node.hasArrow ? 14.0 : 0.0;
      item.width = std::max(36.0, tw + 20.0 + arrowW);
      item.height = 30.0;
      svg::Elem g = svg::group();
      g.addChild(svg::pathEl(astroBlockPath("field", item.width, item.height), "xyo-sb-field"));
      double tx = node.hasArrow ? 10.0 : (item.width - tw) / 2.0;
      g.addChild(svg::textEl(tx, 19.5, text, "xyo-sb-field-label"));
      if (node.hasArrow) {
        g.addChild(svg::pathEl(
            "M" + nStr(item.width - 14.0) + " 13L" + nStr(item.width - 10.5) + " 17L" +
                nStr(item.width - 7.0) + " 13",
            "xyo-sb-icon"));
      }
      item.el = std::move(g);
      return item;
    }
    if (node.isBlockNode()) {
      // Inline reporter / boolean / outline
      std::string kind = node.isBlockBoolean ? "boolean" : "reporter";
      double padX = node.isBlockBoolean ? 18.0 : 12.0;
      std::vector<InlineItem> subItems;
      double rowW = 0.0;
      double rowH = 30.0;
      for (const auto& c : node.children) {
        if (!c || c->isIconNode() && c->isArrow) continue;
        auto sub = layoutInlineNode(*c);
        if (!subItems.empty()) rowW += kGap;
        rowW += sub.width;
        rowH = std::max(rowH, sub.height + 6.0);
        subItems.push_back(std::move(sub));
      }
      item.width = std::max(node.isBlockBoolean ? 52.0 : 36.0, rowW + padX * 2.0);
      item.height = rowH;
      svg::Elem g = svg::group();
      g.addChild(svg::pathEl(astroBlockPath(kind, item.width, item.height), "xyo-sb-inline"));
      double cx = (item.width - rowW) / 2.0;
      for (auto& sub : subItems) {
        double cy = (item.height - sub.height) / 2.0;
        g.addChild(svg::moved(cx, cy, std::move(sub.el)));
        cx += sub.width + kGap;
      }
      item.el = std::move(g);
      return item;
    }
    return item;
  }

  Box layoutBlock(const Node& node, double ox, double oy) {
    Box box;

    // Standalone reporter / boolean
    if (node.isReporter || node.isBlockBoolean) {
      auto inl = layoutInlineNode(node);
      box.width = inl.width;
      box.height = inl.height;
      box.content.push_back(svg::moved(ox, oy, std::move(inl.el)));
      return box;
    }

    // Separate header children and nested scripts
    std::vector<NodePtr> headNodes;
    std::vector<NodePtr> nestedScripts;
    std::vector<std::vector<NodePtr>> elseLabels;
    bool seenScript = false;
    std::vector<NodePtr> curLabels;

    for (const auto& c : node.children) {
      if (!c) continue;
      if (c->isIconNode() && c->isArrow) continue;
      if (c->isScriptNode()) {
        if (seenScript) {
          elseLabels.push_back(std::move(curLabels));
          curLabels.clear();
        }
        seenScript = true;
        nestedScripts.push_back(c);
      } else {
        if (!seenScript) {
          headNodes.push_back(c);
        } else {
          curLabels.push_back(c);
        }
      }
    }

    // Measure header row
    std::vector<InlineItem> headItems;
    double headRowW = 0.0;
    double headRowH = 22.0;
    for (const auto& hn : headNodes) {
      auto hi = layoutInlineNode(*hn);
      if (!headItems.empty()) headRowW += kGap;
      headRowW += hi.width;
      headRowH = std::max(headRowH, hi.height);
      headItems.push_back(std::move(hi));
    }

    bool isHat = node.isHat;
    bool isCap = node.isFinal;
    bool isC = !nestedScripts.empty();

    double padTop = isHat ? 24.0 : 10.0;
    double padBottom = isCap ? 10.0 : 16.0;
    double padX = 14.0;
    double minW = isHat ? 152.0 : 112.0;

    if (!isC) {
      box.width = std::max(minW, headRowW + padX * 2.0);
      box.height = std::max(isHat ? 60.0 : 48.0, headRowH + padTop + padBottom);
      std::string kind = isHat ? "hat" : (isCap ? "cap" : "stack");
      std::string d = astroBlockPath(kind, box.width, box.height);
      box.outlinePaths.push_back(astroTranslatePath(d, ox, oy));

      double contentTop = isHat ? 22.0 : 8.0;
      double contentBottom = box.height - (isCap ? 8.0 : 14.0);
      double cx = ox + padX;
      for (auto& hi : headItems) {
        double cy = oy + contentTop + (contentBottom - contentTop - hi.height) / 2.0;
        box.content.push_back(svg::moved(cx, cy, std::move(hi.el)));
        cx += hi.width + kGap;
      }
    } else {
      // C-block (and if/else blocks)
      double headH = std::max(46.0, headRowH + 20.0);
      double bodyY = oy + headH - kOverlap;
      double bodyH = 0.0;
      double maxW = std::max(minW, headRowW + padX * 2.0);

      for (std::size_t si = 0; si < nestedScripts.size(); ++si) {
        if (si > 0) {
          // Else arm
          double elseY = bodyY + bodyH;
          double elseH = 34.0;
          if (si - 1 < elseLabels.size()) {
            double ex = ox + padX;
            for (const auto& eln : elseLabels[si - 1]) {
              auto ei = layoutInlineNode(*eln);
              box.content.push_back(svg::moved(ex, elseY + (elseH - ei.height) / 2.0, std::move(ei.el)));
              ex += ei.width + kGap;
            }
          }
          bodyH += elseH;
        }
        Box sub = layoutScript(*nestedScripts[si], ox + kRail, bodyY + bodyH);
        double subH = std::max(28.0, sub.height);
        for (auto& p : sub.outlinePaths) box.outlinePaths.push_back(std::move(p));
        for (auto& c : sub.content) box.content.push_back(std::move(c));
        maxW = std::max(maxW, kRail + sub.width + 12.0);
        bodyH += subH;
      }

      double tailH = 26.0;
      box.width = maxW;
      box.headHeight = headH;
      box.height = std::max(70.0, headH - kOverlap + bodyH + tailH);

      std::string d = astroBlockPath("c", box.width, box.height, box.headHeight);
      box.outlinePaths.insert(box.outlinePaths.begin(), astroTranslatePath(d, ox, oy));

      double contentTop = 8.0;
      double contentBottom = headH - 12.0;
      double cx = ox + padX;
      for (auto& hi : headItems) {
        double cy = oy + contentTop + (contentBottom - contentTop - hi.height) / 2.0;
        box.content.push_back(svg::moved(cx, cy, std::move(hi.el)));
        cx += hi.width + kGap;
      }
    }

    // Comment attachment
    if (node.comment && node.comment->label) {
      std::string ctext = node.comment->label->value;
      double cw = measure(ctext) + 18.0;
      double ch = 26.0;
      double cx = ox + box.width + 16.0;
      double cy = oy + (box.headHeight > 0 ? std::min(box.height, box.headHeight) : box.height) / 2.0 - ch / 2.0;
      svg::Elem line = svg::Elem::make("line");
      line.attr("class", "xyo-sb-comment-line")
          .attrNum("x1", ox + box.width)
          .attrNum("y1", cy + ch / 2.0)
          .attrNum("x2", cx)
          .attrNum("y2", cy + ch / 2.0);
      box.content.push_back(std::move(line));
      box.content.push_back(svg::moved(cx, cy, svg::roundRect(cw, ch).attr("class", "xyo-sb-comment-box")));
      box.content.push_back(svg::textEl(cx + 9.0, cy + 17.0, ctext, "xyo-sb-comment-label"));
      box.width = (cx - ox) + cw;
    }

    // Diff strikethrough
    std::string d = !node.diff.empty() ? node.diff : node.info.diff;
    if (d == "-") {
      double cy = oy + std::min(box.height, box.headHeight) / 2.0;
      box.content.push_back(
          svg::pathEl("M" + nStr(ox) + " " + nStr(cy) + "H" + nStr(ox + box.width), "xyo-sb-diff-del"));
    }

    return box;
  }

  Box layoutScript(const Node& node, double ox, double oy) {
    Box box;
    double y = 0.0;
    for (std::size_t i = 0; i < node.blocks.size(); ++i) {
      const auto& blk = node.blocks[i];
      if (!blk) continue;
      if (i > 0) y -= kOverlap;
      if (blk->isBlockNode()) {
        Box bb = layoutBlock(*blk, ox, oy + y);
        for (auto& p : bb.outlinePaths) box.outlinePaths.push_back(std::move(p));
        for (auto& c : bb.content) box.content.push_back(std::move(c));
        box.width = std::max(box.width, bb.width);
        y += bb.height;
      } else if (blk->isGlowNode() && blk->glowChild) {
        Box bb = blk->glowChild->isScriptNode()
                     ? layoutScript(*blk->glowChild, ox, oy + y)
                     : layoutBlock(*blk->glowChild, ox, oy + y);
        for (auto& p : bb.outlinePaths) box.outlinePaths.push_back(std::move(p));
        for (auto& c : bb.content) box.content.push_back(std::move(c));
        box.width = std::max(box.width, bb.width);
        y += bb.height;
      } else if (blk->isCommentNode() && blk->label) {
        double cw = measure(blk->label->value) + 18.0;
        double ch = 26.0;
        box.content.push_back(svg::moved(ox, oy + y, svg::roundRect(cw, ch).attr("class", "xyo-sb-comment-box")));
        box.content.push_back(svg::textEl(ox + 9.0, oy + y + 17.0, blk->label->value, "xyo-sb-comment-label"));
        box.width = std::max(box.width, cw);
        y += ch + kOverlap;
      }
    }
    box.height = std::max(0.0, y);
    return box;
  }

  double scale_;
  bool includeStyle_;
  const TextMeasureFn& measureFn_;
};

} // namespace xyo_style

// ============================================================================
// Public Render Dispatch & Style CSS
// ============================================================================

RenderResult renderDocument(
    const Document& doc,
    const RenderOptions& options,
    const TextMeasureFn& measureFn) {
  if (options.style == "scratch2") {
    return renderScratch2(doc, options, measureFn);
  }
  if (options.style == "xyo" || options.style == "astro") {
    xyo_style::XyoRenderer r(options.scale, options.includeStyle, measureFn);
    return r.render(doc);
  }
  // Default and "scratch3" / "scratch3-high-contrast"
  return renderScratch3(doc, options, measureFn);
}

RenderResult renderCode(
    std::string_view code,
    const RenderOptions& options,
    const TextMeasureFn& measureFn) {
  ParseOptions po;
  po.inlineMode = options.inlineMode;
  po.languages = options.languages;
  auto doc = parse(code, po);
  return renderDocument(*doc, options, measureFn);
}

std::string_view styleCss(std::string_view styleName) {
  if (styleName == "scratch2") return assets::kScratch2Css;
  if (styleName == "xyo" || styleName == "astro") return xyo_style::kXyoCss;
  return assets::kScratch3Css;
}

} // namespace xyo::render
