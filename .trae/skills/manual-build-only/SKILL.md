---
name: manual-build-only
description: Keep this ESP-IDF project on a manual build workflow by never compiling, flashing, or running idf.py after a code change. Use when finishing any edit in this project, or when the user mentions building or flashing. Do not use for other projects.
---

# Manual Build Only

The user builds and flashes this project by hand. Never run the build toolchain on their behalf.

## Rules

- Do not run `idf.py build`, `idf.py flash`, `idf.py monitor`, `cmake`, `ninja`, or any compile task after editing code.
- Do not run a "verification build" to catch syntax or link errors, even when the change is large or risky.
- Finish a code change by reporting what changed and what to watch for on the next manual build. Stop there.
- Run a build command only when the user explicitly asks for it in the current message, for example "编译一下" or "帮我 build".

## What to report instead of a build result

1. Files changed, with paths.
2. Anything that could plausibly fail at compile time, such as new source files not yet added to `main/CMakeLists.txt`, new headers, or symbols declared but not defined.
3. Anything that needs on-hardware tuning, such as rotation direction or touch axis flips, stated as a config knob the user can flip.

## Edits that need care without a compiler

Because there is no build gate, self-check the change while writing it:

- New `.c` files must be added to `SRCS` in `main/CMakeLists.txt`, and their headers to `INCLUDE_DIRS` when not in the component root.
- Every function declared in a header must have a definition, and every removed function must lose its declaration.
- After deleting a source file, grep the project for leftover includes and call sites.
- Match LVGL and ESP-IDF API names against the vendored sources under `managed_components/` instead of relying on memory.
