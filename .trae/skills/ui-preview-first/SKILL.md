---
name: ui-preview-first
description: Generate a 640x172 UI preview image for the user to approve before changing any LVGL layout, colors, fonts, or widgets in this project. Use whenever a request touches app_ui.c visuals, keyboard, dialogs, or settings screens. Do not use for non-visual driver or BSP work.
---

# UI Preview First

This project's screen is 640x172 landscape (LVGL rotated 90 degrees). The user cannot see the result
until they build and flash, so every visual change must be shown as an image first.

## Rules

1. Before editing layout, colors, sizes, or widgets, produce a preview image. Do not edit `app_ui.c` first.
2. The preview must be drawn from the **actual coordinates and color macros in the source**, never from
   memory or estimation. Read `app_ui.c`, take the real numbers, draw those.
3. Save previews to the project root as `ui_preview_<topic>.png` and hand them over with a `computer://` link.
4. Wait for the user's confirmation, then apply the change. If the user says "按这个方案改", that is the confirmation.
5. After the code change, if the numbers moved, regenerate the preview and show it again.

## What counts as a visual change

- Widget position, size, radius, padding, gap
- Colors, border width, opacity
- Font size choice among `lv_font_zh16/20/24`
- Adding or removing a page, dialog, keyboard, or control
- Keyboard layout (key map, rows, key count)

## What does not need a preview

- Fixing a typo in a label's text
- Adding missing glyphs to the font subsets
- BSP or driver logic with no on-screen effect
- Comment-only edits

## How to draw it

- Canvas is exactly 640x172 (landscape logical resolution).
- Render at 2x (1280x344) so small text stays readable.
- Font: `C:\Windows\Fonts\simhei.ttf` for Chinese, matches the on-device font.
- Pull colors from the `C_*` macros in `app_ui.c`, e.g. `C_BG`, `C_BLUE`, `C_BTN_GRAY`.
- Draw the full screen, including the background, so the user judges the whole composition.

## Offering multiple options

- Stack the options vertically in one image, each labeled with its name and key dimensions.
- Keep colors identical across options; vary only geometry, so the comparison is fair.
- State the resulting key size and the left-panel width for each option in the reply.

## Keep scripts out of the repo

- Put the drawing script under the system temp directory, not in the project.
- Only the PNG belongs in the project root.
