---
title: xyo dump
description: Load a Scratch project and print its structure without executing it.
---

`xyo dump` loads a Scratch project (`.sb3` or `.sb2`) and prints its parsed structure without executing any scripts.

```text
xyo dump <project.sb3>
```

Use `xyo dump` for quick one-shot inspection of targets, variables, lists, and scripts, or [`xyo analyze`](/plus/xyo-analyze/) when you want static optimization and parallelism diagnostics.
