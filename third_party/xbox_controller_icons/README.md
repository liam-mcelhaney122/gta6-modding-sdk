# Xbox controller icons (local, not committed)

The Mods menu prefers these controller glyphs over Kenney's when they are here. Source: "Xbox controller icons
(free)", Figma Community, https://www.figma.com/community/file/1271153059120916114/xbox-controller-icons-free.

Make them from a 1920 x 960 screenshot of the file's sheet:

    python tools/glyphs/slice_xbox_sheet.py <sheet.png> sdk/third_party/xbox_controller_icons/glyphs

`runtime\loader\build_ui.cmd` copies `glyphs\*.png` into `build\g6modmenu\glyphs\` after Kenney's, so they win.

`glyphs/` is not committed. Figma publishes free community files under CC BY 4.0 by default, which allows use but
requires crediting the author; the author's name and the file's own licence line could not be read automatically
(the page refuses scripted access). Once they are confirmed from the page, the glyphs can be committed with a
LICENSE note crediting the author, like `../kenney_input_prompts/G6_VENDOR.txt`.
