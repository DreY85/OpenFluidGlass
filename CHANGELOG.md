# Changelog

## Unreleased

The current public release is 1.0.6. The next planned public release is 1.0.7. The 1.0.6.x-dev builds below are for testing.

### 1.0.6.7-dev

- Addressed a Start close regression in 1.0.6.6-dev. The first native slide frame or a delayed hide confirmation no longer cancels the selected fold. Start handles the case where Windows reports the parked position without intermediate frames.
- When the visual handoff is timely, the full snapshot folds toward Start. If Windows is already moving its icons, the same effect uses softened colors from the resting menu without displaying another set of icons. Both paths use one 340 ms timeline.
- Extended the Start press area through the small gap below the taskbar pill. A cancelled press still returns to the live menu.
- Corrected alpha coverage of bright highlights on the Start composition surface for the seven original optical effects. Random Motion selection is unchanged.
- Added tests for late and missing replies, cached and uncached slides, and off-screen Direct3D rendering of all 15 styles. Live shell validation is pending.

### 1.0.6.6-dev

- Random Motion now draws from all 15 styles when no favorites are selected. With two or more eligible styles, a new draw skips the previous choice. A single favorite remains a deliberate single-style selection, with a hint in the GUI.
- Start prepares the full menu snapshot on a primary button press over Start. Folding waits for dismissal. Dragging away, holding too long or cancelling returns control to the live menu.
- Reworked the 1.0.6.5-dev close fallback after the 14 December recording showed the icons leaving before a second, empty glass animation. A late handoff now follows the native close using its original start time. It never recaptures and folds an empty background.
- Added regression coverage for random pools, paired gestures, cancelled presses and delayed compositor acknowledgements. Live shell validation is pending.

### 1.0.6.5-dev

- Fixed the early duplicate search bar and icons introduced in 1.0.6.4-dev. Start keeps the original glass under the live menu while preparing the close animation off screen.
- Start can request a visibility commit on deactivation. If the native slide has already removed the icons, the selected effect folds the remaining glass without bringing the icons back.
- A missing confirmation now cancels the pending overlay after 220 ms instead of forcing a second menu onto the screen.

### 1.0.6.4-dev

- Addressed a double Start menu on close. A full-size snapshot now covers the native menu until the Start compositor confirms the hide for that gesture or the menu leaves the screen. A 220 ms timeout keeps the transition moving if confirmation is unavailable.
- Reversing an opening now continues from its exact animation phase without waiting for another handoff.

### 1.0.6.3-dev

- Added Fluid Collection with Tidal Curl, Silk Current, Frost Bloom and Amber Echo.
- Added Signature Collection with Opal Wings, Gyro Glass, Pearl Drift and Molten Gold. The original seven styles retain their IDs under Classic Glass.
- Added Favorites and opt-in Random Motion to the Fluid Glass tab. With no favorites, the selected style is used. Changing the collection selects its first style.
- Random Motion pairs open with close and minimize with restore separately for each window. Start keeps the same style when reversing direction. Removing a favorite excludes it from subsequent selections.
- Fixed missing backgrounds on the compatibility overlay for app openings beyond the first two styles. Explorer and app overlays now keep one style for the entire animation.
- Changed style notifications to invalidate the DWM motion cache for the next gesture. Added the favorites and random preferences to optional uninstall cleanup.

### 1.0.6.2-dev

- Start now uses the selected animation style for both opening and closing, including the first open and the first open after a pause.
- When no recent, matching preview exists, the selected effect animates a tinted glass surface and fades into the live menu. A recent preview includes the menu content throughout the animation.
- Fixed missed openings when Windows skips the first frame of the slide. The last few pixels of motion no longer invalidate an otherwise matching preview.
- Reduced the transparent lead-in when Start opens with Iridescent Film Unzip. The full opening still lasts 360 ms.
- Start reads the animation style at the beginning of each gesture. Reversing an opening keeps the same style and continues from the current frame.

### 1.0.6.1-dev

- Aligned the app window animation switch with the native DWM renderer on supported Windows builds. Existing app animation preferences are used when no native preference is set.
- The master animation switch and Windows animation preference now apply to native window motion. Active window animations keep their initial style and duration.
- Fixed delayed taskbar ripples after a quick minimize and restore.
- When two windows match the same cached image, Explorer keeps normal glass drawing instead of assigning the image to both windows.
- Start discards previews after display, theme, scale or menu host changes. It checks presentation and overlay errors before handing off to the animation.
- On detection of an incompatible floating-point desktop target, window motion temporarily returns to the Windows animation path.
- Large rendering textures are released on the next glass draw after 30 seconds of inactivity. Start reuses preview storage and verbose motion logging is off by default.
- Uninstall cleanup includes the animation style, native window animation, duration and diagnostics preferences.

## 1.0.6

### Glass shapes

- Eighteen new bezel shapes next to Squircle, Circle and Lip. An info icon next to the list describes every shape.
- Bevel has straight slopes from every edge to the middle.
- Lens is a magnifier. The middle shows the backdrop 2 times larger, and the edge keeps the Squircle bezel.
- Reeded lays vertical ribs over the glass, each showing a narrow, squeezed strip of the backdrop.
- Concave is thin in the middle and shows the backdrop smaller.
- Cylinder is a glass rod along the long side. It magnifies the backdrop across the short side, and the edge keeps the Squircle bezel.
- Fresnel is a lens cut into rings. Each ring is a small lens too, with a thin dark step and a lit line.
- Aurora makes bright parts of the backdrop glow into a spectrum along the light angle, like the northern lights.
- Waves spreads soft round ripples from the middle.
- Frosted is fine etched glass. Only the colours behind it come through, with small sparkles toward the light.
- Bubbles shows air bubbles at three depths, blurred at the back and larger with soft shadows at the front.
- Kaleidoscope mirrors the backdrop into small six-sided rosettes. Kaleidoscope, large, 12 slices makes one kaleidoscope as big as the window and costs more GPU time.
- Cracked glass is a web of cracks with depth. Each crack shows a bright fracture face that catches the light and bends the backdrop.
- Fluted cuts the glass into narrow strips, each lit on one side and shaded toward the other.
- Ondulating has horizontal ribs that wave up and down, so edges behind the glass break into steps.
- Molten iridescent has melted swells, a rainbow film like oil or soap, and glints from a light fixed to the screen.
- Starfield shows stars at three depths and the Milky Way behind the glass, over dark backdrops. Dragging a window slides the depths over each other.
- Winter lays snow on the top edge, drifts and sparkling ice crystals in the bottom corners, and snowflakes at three depths that slide over each other as a window moves.

### Glass

- Realistic glass, on by default. The edge and the steep bezel turn slightly green, the bezel reflects more at a grazing angle, and slow swells move the backdrop by up to 2 px.
- The optics, the corner radius and the softness follow the display scale of the monitor the glass is on, so the glass keeps its size at 125%, 150% and above, also with monitors at different scales.
- On Windows 11 24H2 and later the glass takes each window's own corner radius. Maximized, snapped and full-screen windows get square glass.
- Fixed: the glass could show two tones, lighter at the top and darker at the bottom, with a seam across the middle.
- The two corners side-on to the light no longer show a dark wedge across the bezel.
- The glass shader does a little less work for every pixel.

### Settings app

- A Crash guard card on the System tab. When the guard has turned the glass off after repeated DWM crashes, the app says so at startup, and Try the glass again clears the guard and restarts the service.
- The two presets are named Fluid Clear and Fluid Regular.

### File Explorer

- New text style Etched with rim: a one pixel rim all around the letters, a shadow around light text and a light edge around dark text.
- A wallpaper change no longer flashes the navigation pane white.

### Taskbar, Start and Search

- Pills and the Start glass that another program minimizes or maximizes are put back at once.
- The pills no longer stay frozen when the taskbar is not the first XAML host the module finds.
- The Start and Search flyouts round their own fill and outline to the glass corner radius, so their 8 px corners no longer show past the glass.
- The taskbar reads its settings again only after they change, instead of twice a second.

### Title bars

- Title text edges are kept by their letters, so equal titles get equal edges and a title is not rebuilt each time it is drawn.

### Installer

- The installer waits for the glass service to stop before it replaces files, and clears the crash guard on install and uninstall.

## 1.0.5

### Update check

- Once a day and at sign-in, Open Fluid Glass asks GitHub for the latest release. When it is newer than yours, Windows shows a notice with a link to the release page. Nothing is downloaded or installed, and GitHub sees only your IP address.
- The settings app has an Updates card on the System tab: Check for updates daily (on by default) and Check now. When a newer release is known, an Update button appears next to More, with Open release page and Skip this version.

### Smoother dragging

- Moving the mouse and dragging windows no longer stutters when the taskbar has its own glass settings and windows use Clarity 0. A screen-sized texture was created and freed almost every frame. It is now kept while Fluid Glass is on. In a 20 second window drag, frames longer than 33 ms went from 7 to 0.

### Glass

- Grain adds a fine static noise over the glass, like frosted or sandblasted glass. Grain in light mode has its own value. Both start at 0, which is off.
- Shadow lift for light mode readability: Readability in light mode brightens only the dark parts of the backdrop, tinted toward the wallpaper around them, and fades out across the curved edge. Bright areas stay clear instead of milky. Off keeps the classic lift.
- Glass tint in light mode sets how far the glass is lifted toward white in light mode. 0 keeps the dark mode color. The default keeps the old look.
- Clear glass for File Explorer in light mode gives File Explorer windows the same glass color as in dark mode, without the milky white layer. The text halo, outline and colors keep the names readable. Other apps and Start follow Glass tint in light mode. It is off by default.
- Clear empty space below Explorer items shows clear glass in the empty part of the file view in light mode. With Shadow lift on, the last visible row fades into it. The navigation pane and the status bar keep their material.
- Local edge glint in Explorer lets the rim of File Explorer windows catch the color of the backdrop where a colorful area crosses it. It works in light and dark mode and is off by default.

### Text

- File Explorer text style has two new looks. Engraved adds a single edge, under dark text in light mode and above light text in dark mode. Etched adds a fine upper shadow and a lower reflection and keeps your text color. Standard uses the halo, glow and outline settings as before.
- Title bars that Windows draws for other apps, such as classic Notepad, Regedit and Control Panel, take the File Explorer text color of their mode while the window is active. Inactive titles stay dimmed. Title bar text style picks Standard, Engraved or Etched. Apps that draw their own title bars are not affected. The color card is now called Text colors and title bars.
- Title bar text style has a fourth look, Directional incision. The letters look cut into the glass, with the lit wall facing the glass light angle. With light text, as in dark mode, the shadow wall is drawn inside the letters, on the side that faces the light. The Engraved and Etched edges now follow the transparency of the title text.
- In light mode, the column headers in File Explorer (Name, Date modified and the rest) get the text color, halo and outline too.
- The outline and glow of a row scrolled under the column headers no longer show through them as a dark ghost.

### Taskbar

- Use separate blur and readability gives the floating taskbar its own blur and readability for light and dark mode.
- Tray text style styles the clock, the date and the system icon glyphs on the floating taskbar.
- The taskbar text effects reuse cached glyph masks.

## 1.0.4

### File Explorer colors

- You can pick your own colors for File Explorer text, separately for Light and Dark mode. There are three colors per mode: text (file and folder names, the header and the command bar), details (descriptions, sizes and dates), and icons (the arrows, refresh, search and the other command bar glyphs). Colorful command bar icons and file icons keep their look.
- Each mode has a palette list with ten matched sets. Choosing one fills in all three colors at once.
- Use System Colors puts every color back to the Windows default. Hover, pressed and disabled buttons keep their usual look.

### Text halo in light mode

- In light mode, a soft white halo sits behind the dark and grey text in File Explorer, so names, sizes and dates stay readable over any wallpaper. It covers the file list, the navigation pane and the header with its tabs, address bar, search box and command bar. It is on by default.
- The taskbar tray text, its glyph icons and the clock get the same halo while the floating pills show.
- Text halo in light mode sets how strong it is, and 0 turns it off. Halo size in light mode sets how far it reaches, from a tight outline at 3 pixels up to a wide soft glow like the Windows 7 title bars.
- After a switch from light to dark mode, the tray text and icons turn white again. They used to stay black with a faint halo.

### White flashes

- In light mode, a folder window no longer shows a white sheet for a moment when you restore it from the taskbar or open a new one. The blank surface Windows gives the window is painted as clear glass until File Explorer draws over it.
- Taskbar thumbnails and Alt+Tab no longer show File Explorer as a white sheet in light mode. Readability in light mode now lifts the glass only where something is behind it.

### Glass

- Softness 0 costs less. With Clarity above 0, the glass now reads the background once per pixel instead of 13 times. The picture is the same.
- With Direct3D rendering off, the blur no longer creates its bitmap again on every frame.

### Text glow and outline

- In dark mode, File Explorer text can glow softly in its own color, like neon. Text glow in dark mode sets how bright it is and Glow size how far it reaches. It works with the colors you pick too. It is off by default, and disabled buttons never glow.
- In dark mode, File Explorer text can also get a thin, crisp black outline, like a stroke in a photo editor, so light text stays readable over bright backgrounds. Text outline in dark mode sets how dark it is and Outline width picks 1 or 2 pixels. It is off by default.
- In light mode, File Explorer text can get a thin white outline too. Text outline in light mode sets how strong it is and Outline width in light mode picks 1 or 2 pixels. It works with the halo or on its own. It is off by default.
- The halo, glow and outline no longer stop in a straight line at the left of the text on This PC and in folders. They now follow the first letter, as they already did in the navigation pane.
- The glow, the outline and the light mode halo are drawn together in one pass and only around the letters, so scrolling large folders stays smooth with them on.

### App

- Card titles are bold.
- A tab page keeps its scroll position when the window loses or regains the focus. It used to jump back to the top.
- Readability in light mode, Text halo and Halo size are locked while Windows uses dark mode for apps, since they only change light mode. The glow and outline settings are locked in light mode the same way.

## 1.0.3

### Windows build 26100.9974

- The glass works again after the Windows update that brings DWM to build 26100.9974. Before, DWM crashed every few seconds once the new debug symbols were in place, and the screen kept flickering. That update changed a few instructions OpenGlass patches inside DWM. The patch now accepts both the old and the new form, and older Windows builds get exactly the same patch as before.
- If a future update changes DWM in a way OpenGlass does not recognise, that one part now switches itself off instead of taking DWM down.

### Crash guard

- If DWM crashes twice in a row right after the glass loads, on the same DWM version, the service stops loading the glass. Windows keeps running with its normal look. The guard resets by itself after a Windows update that changes DWM, or once the glass runs for a minute without a crash. To clear it by hand, delete the registry key `HKLM\SOFTWARE\OpenGlass\CrashGuard`.

### Taskbar

- Light rectangles with cyan edges no longer stay over the tray and clock pills of the floating taskbar. They appeared after a hover over the tray icons, and on the corners of the clock when the minute changed. Small redraws over a pill now keep the glass safety zone, so the glass no longer picks up an old frame.

## 1.0.2

### Updates and uninstall

- Updating no longer asks for a Windows restart. File Explorer keeps two folder extensions loaded, so setup now moves the loaded copies aside and puts the new ones in place. The Explorer restart offered at the end loads the new ones.
- Uninstalling no longer asks for a Windows restart either. A new option on the uninstall page, ticked by default, restarts File Explorer so the glass goes away at once.
- The empty install folder is removed after an uninstall.

### Light and dark mode

- The app follows the Windows light and dark mode live. Titles no longer stay dark on a dark window after Windows switches to Light.
- The taskbar and Start glass follow the Windows mode, the same one their text follows. With Windows in light mode and apps in dark mode, their glass is no longer darkened behind black text.
- Light mode readability now lifts only the brightness and keeps the color. A dark wallpaper no longer turns into a milky gray veil, and mid tones keep their contrast.
- Light mode readability starts at 0.80, the same value the app resets to. The installer used to write 0.40.

### Glass

- At a low highlight focus, two corners no longer show a hard diagonal line where the rim light turns away from the light.

### App

- The app icon shows the refraction through the glass rim more clearly.

## 1.0.1

### Faster glass

- The refraction shader does less work for the same picture. Past the bezel nothing bends, so the optics now run only inside it. And where red, green and blue bend alike, the backdrop is sampled once instead of three times. The output is identical pixel for pixel. Measured on a GTX 980M, each of the two changes made the glass pass 15 to 33% faster on its own.
- The taskbar and Start glass wake up less often when nothing changes.

### Start and Search

- Start's glass stays when you right-click the taskbar while Start is open, and when you pick an item from that menu.
- The glass leaves together with Start, whether you close it with the Win key, Esc, the Start button or a click outside.
- Hover and pressed fills in Start are stronger while the glass shows, and a tile hover no longer flashes grey.

### Taskbar

- Hover, pressed and running app fills on the pills are stronger while the glass shows.
- A tiny hidden window that Explorer sometimes leaves under the taskbar no longer makes the pills redraw all the time.
- Tooltips with dark text keep their own look.

### File Explorer

- A folder window is glass from its first frame. It no longer flashes dark the first time you open one after a reboot.

### App and installer

- New app icon.
- The blur mix slider is now called Clarity, the name of the setting it changes.
- The installer is in English only for now. The other languages were never translated for Fluid Glass.

### Building

- `OpenGlassTaskbar\build.cmd` finds Visual Studio through `vswhere` instead of a fixed folder.

## 1.0.0

First public release.
