---
title: "Themes and Theme Editor"
slug: "/themes-and-theme-editor"
description: "Every color, font and size in AetherSDR comes from the active theme."
---

Every color, font and size in AetherSDR comes from the active **theme**. You can switch themes live, with no restart, and create your own in the built-in Theme Editor.

## Choosing a theme

**View → Theme** lists every installed theme, with a check mark on the active one:

<img src="/img/screens/default-light-theme.png" width="1600" alt="AetherSDR main window in the Default Light theme: a light title bar and status bar, with the panadapter, waterfall and applets." />

*The main window in the Default Light theme.*

- **AetherSDR 2027**: the default for new installs — Canon Light title bar and footer lighting, Frosted Obsidian applet and pop-out window headers, a smooth lit 3D view without lines between the traces, Canon light meter faces, glass VFO flags, and Clear Obsidian glass on menus, windows, applets, pop-up messages, net reminders, the value shown over a slider, the color picker, AetherRX, AetherTX, the stage editors, CWX, the band stack, Copy Assist, the noise reduction pop-ups, the voice keyer, the Wideband Bandscope's graph, the Net Scheduler's table, AetherMap's status bar, the CW and RTTY decoder strips and the panadapter's button strip and panels. Drop-downs, check boxes and buttons look the same everywhere in the app. The ground behind popped-out panadapters and applets is glass too, and so are the strip behind the applets' scroll bar and the top left corner of tables with row numbers.
- **AetherSDR 2026**: the classic flat dark look. Existing installs that used Default Dark stay on AetherSDR 2026 automatically. The OpenStreetMap credit link on maps uses the theme's accent color, so you can read it on the dark background.
- **Default Light**: a light theme for bright rooms. AetherRX and AetherTX have light glass panes and keys here.
- Any themes you have created, imported or installed.
- On Linux, **Plasma Color Schemes** lists the color schemes already installed for KDE Plasma.

Colors and button icons change immediately. An open pop-up keeps its current frame until you close it. Reopen it to use the new theme’s frame. On glass, the title bar has only a **Close** button. You can still drag the edges of resizable pop-ups. The panadapter background isn't part of the theme: every theme uses the same default until you choose your own (see [Panadapter Controls](./panadapter-controls.md)).

In the built-in themes, checked toggles such as **Enable** in the CAT applet use a text contrast ratio of at least 4.5:1. If you customize a theme, check the label against the checked background as well as the unchecked one.

## Installing a KDE theme

AetherSDR can use the color schemes and Plasma Styles on [store.kde.org](https://store.kde.org/browse?cat=112), on Windows and macOS as well as Linux.

1. Download a color scheme or Plasma Style with your web browser. Leave the `.colors`, `.tar.gz`, `.tar.xz` or `.zip` file as it is; there is no need to unpack it.
2. Choose **View → Theme → Install Theme…** and pick the file, or drag the file onto the main window.

The theme is applied at once and stays in **View → Theme**. A download that holds several schemes, such as a light and a dark one, installs them all.

- **Plasma Styles** (also called Plasma Themes) change the colors and the controls: buttons, text and number fields, drop-downs, sliders, checkboxes, radio buttons, scroll bars, tabs and progress bars. Applets, windows and dialogs sit on the style's own panels, and a soft backdrop in the style's colors shows through them. The main window's title bar and status bar are drawn as the style's taskbar, and applet headers get the style's heading strip if it has one. A few small system-style dialogs keep a plain background. A style with no colors of its own gets AetherSDR's dark ones. If a style has no artwork for a control, that control keeps AetherSDR's look.
- **Panel transparency is yours to set.** While a Plasma Style is active, choose **View → Theme → Panel Transparency…** and drag the slider: 0% is solid and 100% is clear. It covers applets, windows, the title bar and the status bar. The change shows at once and is kept for that style. **Theme default** goes back to what the style's designer chose, which in some styles is solid.
- **Controls with a meaning keep it.** A button that is green for *on*, amber for a caution or red for transmit takes the style's shape and keeps our color.
- **The VFO flag and the panels over the spectrum** use a style's colors, never its artwork, so they stay readable over a moving waterfall.
- **Global Themes, window decorations, icons and cursors** can't be used. AetherSDR tells you if you pick one.
- **Radio colors stay ours.** A downloaded theme never changes the transmit, warning and error colors, the slice colors, the meters, the spectrum or the waterfall. Those come in a dark and a light set, and AetherSDR picks the one that suits the theme.
- **Text stays readable.** Where a theme's colors are too close together, AetherSDR makes the text or border lighter or darker until it can be read. That includes warning and error text, which keeps its hue. Where a style's own artwork is hard to see, such as a button the same color as the window or an *on* state that looks like *off*, AetherSDR adds a thin outline.
- **Some areas stay dark under a light theme**: the VFO flag, and the panes that show decoded CW and RTTY.
- **Transmit is always a solid red "TX"**, whatever the theme's highlight color is. In minimal mode it appears in the title bar.

Downloaded themes can't be edited directly. If you change one in the Theme Editor, it asks you to save a copy first.

To remove a theme, choose **View → Theme → Remove Theme** and then its name. Plasma's own color schemes are not in that list, because they belong to your desktop.

## Using the Theme Editor

**View → Theme Editor…** opens the editor for the active theme. It is a window of its own, so you can keep it open while you look at the result, and choosing **Theme Editor…** again brings it to the front. Close it with the round **✕** in its top-right corner, **Esc**, or **⌘W** (**Ctrl+W** on Windows and Linux). The controls are listed under [Reference](#reference).

The editor's own frame and buttons use the AetherSDR window style and do not change as you edit; the swatches and values always show the theme you are editing. **Delete** and overwriting an existing theme ask first, with **Cancel** as the default.

Edits are saved as you make them.

<img src="/img/screens/theme-editor.png" width="622" alt="Theme Editor window for Profile: Default Dark, with a round close button in its top-right corner. A color picker with Flat color and Gradient types, a hue strip, RGB and hex fields and recent colors fills the top, beside a gradient stops preview. Font controls sit below, then a Scope selector with Inspect and Reset to default, a token filter, and a list of color tokens with their values, such as color.accent #00b4d8. Theme actions and Save As… buttons run along the bottom." />

*The Theme Editor, editing the built-in Default Dark theme.*

### Built-in themes are protected

AetherSDR 2027, AetherSDR 2026 and Default Light can't be changed, renamed or deleted. When you edit a built-in theme, the editor asks you to **Save As** a copy (suggested name "My &lt;theme name>") and your changes go there. Deleting the theme you are using switches back to AetherSDR 2027.

### Sharing theme files

- Exported themes use the `.aethertheme` extension (a JSON file). **Import from file…** accepts `.aethertheme` and `.json`, and you can also drag a theme file onto the editor window.
- If a theme contains an invalid stylesheet value, controls that use it inherit the value from a parent scope or the bundled base theme when available. The application log names the affected token.
- Your own themes are stored in a `themes` folder inside the AetherSDR configuration folder (on Linux, `~/.config/AetherSDR/themes/`). A user theme with the same name as a built-in one is ignored, so use Save As with a new name.

## What a theme controls

Themes cover the whole interface, including:

- **Slice colors**: the default colors for slices A–H (see [Slice Colors](./slice-colors.md)).
- **Waterfall color schemes**: the palettes chosen under the panadapter's **Display → Scheme** (see [Panadapter Controls](./panadapter-controls.md)). Switching theme or scheme recolors the waterfall already on screen, including scrollback.
- **Windows with no title bar** (About, AetherRX, AetherTX and the other windows with rounded corners and a round close button) use the `color.canon.*` tokens. Inside AetherRX and AetherTX, the theme's `canon` scope points the usual background, text, border, accent, knob and slider tokens at them.
- **Selected text in shared window fields and tables**, including editable drop-downs, number fields and time fields, uses `color.canon.ink` on `color.canon.nested`, keeping selections readable in Default Light, AetherSDR 2026 and AetherSDR 2027. A few windows, such as Profile Manager, keep their own cyan selection.
- The 7- and 14-segment display fonts used for frequency readouts (the DSEG fonts, under the SIL Open Font License).

Analog meter faces have their own **Face theme** choice on each meter (see [Meters](./meters.md)).

## Reference

| Control | What it does |
|---------|-------------|
| **Scope:** | Which part of the interface you are editing. "(root)" is the whole application; a nested scope (for example one applet) applies your change only inside that container. |
| **🎯 Inspect** | Click it, then point at any part of the main window to find the tokens that paint it. Esc cancels. |
| **Filter tokens…** | Narrows the token list (for example *accent*, *slice*, *meter*). |
| Token editors | Change colors (with transparency), gradients, fonts and sizes. Changes show live. |
| **Clear override** | Puts one token back to the theme's value. |
| **Theme actions** | Rename theme…, Delete theme…, Export to file…, Import from file…. |
| **Save As…** | Saves the current edits as a new theme. |

Theme authors can find the token names and their meanings in the repository:

- [docs/theming/](https://github.com/aethersdr/AetherSDR/tree/main/docs/theming): the token reference
- [docs/style/theme-style-guide.md](https://github.com/aethersdr/AetherSDR/blob/main/docs/style/theme-style-guide.md): how the interface uses tokens

Contributors writing new interface code take every color from theme tokens rather than hard-coded values; see [Contributing Guide](./contributing-guide.md).

## Troubleshooting

### A downloaded theme was not installed

The message says why. The current theme stays in use.

- *not a theme AetherSDR can open*: the file is damaged or is something else. Download it again.
- *has no Plasma Style or color scheme in it*: the download is another kind of KDE theme. Look for the same name under **Plasma Color Schemes** in the store.
- *a link, or a file that points outside its own folder*, or *too large to open safely*: AetherSDR refuses these to protect your computer.

### Import says the theme matches a built-in theme name

The theme file's `"name"` field matches a built-in theme (`AetherSDR 2027`, `AetherSDR 2026`, `Default Dark` or `Default Light`). Built-in names are reserved, and a user theme with one of them is ignored.

1. Open the theme file in a text editor and change its `"name"` field to a new name.
2. Import it again with **Theme actions → Import from file…**.

### Your edits to a built-in theme went into a new theme

Built-in themes are protected, so the editor saved your changes to a copy named "My &lt;theme name>".

1. Pick the copy from **View → Theme** to use it.
2. Rename it with **Theme actions → Rename theme…** if you like.

### A panel ignores colors you set in your own theme

Some panels now read their colors from a different scope, so colors a custom theme set in the old scope no longer reach them:

| Part of the app | Old scope | New scope |
|---|---|---|
| CWX panel | `panel/cwx` | `applet/cwx` |
| Band stack | `panel/bandStack` | `applet/bandStack` |
| Voice keyer | `panel/dvk` | `applet/dvk` |
| Station name in the status bar | `statusbar` | `applet/station` |
| Buttons on messages over the panadapter | `spectrum` | `applet/message` |
| Wideband Bandscope's graph, only on themes with glass menus | `dialog/bandscope` | `applet/bandscope` |

1. Pick your theme from **View → Theme**, then open **View → Theme Editor…**.
2. In **Scope**, choose the old scope and note the colors you changed.
3. Choose the new scope and set the same colors there.

### A color you set on a copy of AetherSDR 2027 changes nothing

The glass parts of AetherSDR 2027 take most of their colors from tokens whose names start with `color.tile.`, which Theme Editor doesn't list yet. You can set them in the theme's file. For example, to change the text in the radios list that opens from the **⋯** button in the title bar:

1. Save your theme with **Theme actions → Export to file…** and open the file in a text editor.
2. Go to `scopes` → `root` → `scopes` → `applet` → `scopes`. Add `"radios": { "tokens": { "color.tile.ink": "#be1234" } }` there, with your color.
3. Save the file and load it with **Theme actions → Import from file…**.

## See also

- [Slice Colors](./slice-colors.md)
- [Panadapter Controls](./panadapter-controls.md)
- [Meters](./meters.md)
- [Accessibility](./accessibility.md)
- [docs/theming/](https://github.com/aethersdr/AetherSDR/tree/main/docs/theming)
