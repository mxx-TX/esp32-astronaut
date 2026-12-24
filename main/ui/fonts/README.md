# UI fonts

`ui_font_ai_zh_16.c` is generated from LVGL's bundled
`scripts/built_in_font/SourceHanSansSC-Normal.otf` (SIL Open Font License).

The generated font is RLE-compressed, so `CONFIG_LV_USE_FONT_COMPRESSED=y`
must stay enabled. Regenerate it with `lv_font_conv`; the exact options and
symbol list are recorded in the generated C file's header comment.
