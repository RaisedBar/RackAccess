# Rack Access

Rack Access is a plugin for VCV Rack 2 that makes Rack usable with a screen reader. It describes every module, knob, switch, input and output to the screen reader, and adds keyboard commands for moving around a patch, changing values, connecting cables, adding and arranging modules, and using Rack's menus and its audio and MIDI settings.

It works on Windows with NVDA or JAWS, on macOS with VoiceOver, and on Linux with Orca or Linda. It has been tested most on Windows with JAWS. The macOS and Linux versions are new and still being tested.

## What you need

- VCV Rack 2, Free or Pro, running on its own (not as a plugin inside a music program). Version 2.6.6 has been tested.
- A screen reader:
  - Windows: NVDA or JAWS.
  - macOS: VoiceOver, which is built in.
  - Linux: Orca, on a desktop such as GNOME, or Linda, the Linux version of NVDA. On Linux you also need the yad or zenity program for menus and dialogs. Rack itself needs zenity for its file dialogs. With a version of Linda from before 3 December 2026, install yad.

## Getting the plugin

Rack Access is not in the VCV Library yet. Download it from the Releases page of its GitHub repository, github.com/RaisedBar/RackAccess, choosing the .vcvplugin file for your system.

The plugin files are also built automatically on GitHub for every change, if you want to try the latest version before it is released. You need to be signed in to GitHub to download these:

1. On the repository's GitHub page, go to Actions, then open the most recent successful run of the Build workflow.
2. Under Artifacts, download the one for your system:
   - RackAccess-win-x64 for Windows.
   - RackAccess-mac-arm64 for a Mac with Apple silicon (M1 or later).
   - RackAccess-mac-x64 for a Mac with an Intel processor.
   - RackAccess-lin-x64 for Linux.
3. Unzip the download. Inside is a file ending in .vcvplugin, such as RackAccess-2.0.0-win-x64.vcvplugin.

## Setting up on Windows

1. Close Rack if it is running.
2. Copy the .vcvplugin file into Rack's plugins folder: %LOCALAPPDATA%\Rack2\plugins-win-x64. You can paste that path into the address bar of File Explorer.
3. Start NVDA or JAWS, if it isn't already running.
4. Start Rack. Rack unpacks the plugin the first time it starts with it.
5. When Rack's window is in front, you should hear "Rack Access on". Rack Access turns on by itself whenever Rack starts with a screen reader running.

Keys that are different on Windows:

- The Applications key, Shift+F10 or Control+M opens the menu for the focused control or port.
- Control is the command key, as in Control+B to add a module.

## Setting up on macOS

1. Close Rack if it is running.
2. Copy the .vcvplugin file into Rack's plugins folder: ~/Library/Application Support/Rack2/plugins-mac-arm64 on Apple silicon, or plugins-mac-x64 on an Intel Mac. In Finder, press Command+Shift+G and paste the path to go there. (Rack versions before 2.5 used ~/Documents/Rack2 instead.)
3. The plugin is not signed by Apple. If macOS refuses to load it, open Terminal and run this command, then start Rack again:

   xattr -dr com.apple.quarantine ~/Library/Application\ Support/Rack2/plugins-mac-arm64/RackAccess

   (Use plugins-mac-x64 on an Intel Mac.)
4. Turn VoiceOver on with Command+F5, if it isn't already on.
5. Start Rack. When its window is in front, you should hear "Rack Access on".

Keys that are different on macOS:

- Command is the command key where Windows uses Control: Command+B adds a module, Command+Enter opens the module's menu, Command+D duplicates a module, and so on.
- Control+Tab and Control+Shift+Tab still move between modules, because Command+Tab switches apps. Control+Space and Control+Shift+Space, for selecting modules, also use the Control key, because Command+Space opens Spotlight.
- Control+M or Shift+F10 opens the menu for the focused control, port or text box, as there is no Applications key. Control+M uses the Control key itself, not Command. Command+Enter or Control+Enter opens the focused module's menu, so the same keys work as on Windows.
- Rack's menus are also in the Mac's own menu bar while Rack Access is on, so VoiceOver's menu bar command reaches them: press VO+M, then Right Arrow past the app menu to File, Edit, View, Engine, Library and Help. F10 opens the same menus, as one menu.
- VoiceOver's own menu command, VO+Shift+M, does not open Rack Access's menus, because AccessKit, the library Rack Access uses, doesn't support it on the Mac. Use Control+M, Shift+F10 or Command+Enter instead.
- Function keys: whether you need the Fn key depends on "Use F1, F2, etc. keys as standard function keys" in System Settings, under Keyboard. With it off, as it is when a Mac is new, press Fn with them: Fn+F2, Fn+F10, Fn+Shift+F10. With it on, press them on their own. On a MacBook's flat top row of keys it is easy to press the key next to the one you meant. Counting from the Touch ID button at the right-hand end, F12 is the first key to its left and F10 the third.

## Setting up on Linux

1. Install yad, or make sure zenity is installed. On Ubuntu or Debian: sudo apt install yad. Rack Access uses yad when it is installed, and zenity otherwise. Versions of Linda from before 3 December 2026 can't read zenity's windows on Ubuntu 24.04 and later, because they use GTK 4: they say "desktop pane" instead. Newer versions of Linda read them. yad uses GTK 3, which every version of Linda and Orca reads.
2. Close Rack if it is running.
3. Copy the .vcvplugin file into Rack's plugins folder: ~/.local/share/Rack2/plugins-lin-x64. (If you have set XDG_DATA_HOME, it is under that folder instead of ~/.local/share.)
4. Turn Orca on (in GNOME, press Super+Alt+S), or start Linda.
5. Start Rack. About 15 seconds after it starts, you should hear "Rack Access on". Linux has no earlier way for the plugin to notice that Rack's window is ready. To have it turn on straight away, add the Access module to your template patch, as described below.

Menus and dialogs on Linux appear as separate yad or zenity windows. In a menu, choosing an item that is a submenu opens another list, and Escape goes back a level. The module browser asks for a search first, then shows the matching modules in a list.

On Linux, a knob's value, a port's cables and the first line of a text box are read from the description, after the name and role, because AccessKit can only give screen readers numbers as values there. The screen reader speaks the new value itself when it changes.

## Turning on without a screen reader running

Rack Access turns on by itself only when it finds a screen reader. It can also be turned on by adding its Access module to a patch, which is useful for testing, or on Linux to avoid the 15-second wait. Once on, it stays on until Rack closes, whatever patch you open.

To have the Access module in every new patch: add it to a patch (Control+B, or Command+B on a Mac, then search for "Access"), then in Rack's File menu (F10, then File) choose Overwrite template.

## Keys

These work while Rack's window has focus. "Control" means Command on a Mac, except in Control+Tab, Control+Shift+Tab, Control+Space and Control+Shift+Space, which use the Control key on a Mac too, as does Control+M. Control+Enter works on a Mac as well as Command+Enter.

Moving around:

- Tab and Shift+Tab: next or previous control, text box, input or output, in the order they appear on the panel.
- Control+Tab and Control+Shift+Tab: the next or previous module.
- F7 and Shift+F7: the next or previous input of the module you are on. F8 and Shift+F8: the next or previous output. They skip knobs, switches and other controls, and stay within the module, saying "Last input" or "First input" at the ends. While you are connecting a cable, they stop only at ports it can connect to. (On a Mac, you may need to add the fn key.)
- A module with no knobs, switches, ports or text boxes, such as Blank, has a single "Module menu" button instead, so Tab still reaches it. Enter on it opens the module's menu.

Changing values:

- Up and Down arrows: change the focused knob or switch a little.
- Page Up and Page Down: change it a lot.
- F6 and F5: change it up or down by a very small step, for fine tuning. Shift+F6 and Shift+F5: an even smaller step. Up and Down move a knob by a hundredth of its range, F6 and F5 by a thousandth, and Shift+F6 and Shift+F5 by a ten-thousandth. (On a Mac, add the fn key.) Page Up and Page Down move it by a tenth. Switches always move one position.
- Home and End: set it to its minimum or maximum.
- Enter or Space on a knob, or F2: type an exact value.
- Enter or Space on a switch: move it to its next position. On a button: press it.
- Shift+Space on a button: a long press, which holds the button down for just over a second, for buttons that do something else when held. On Audible Instruments' Segment Generator, for example, a long press of a stage's type button makes that stage loop, and its light flashes. After about three seconds Rack Access says that it is flashing.
- Controls a module has hidden are skipped. If pressing a button makes a different knob appear, as the Mode button of Audible Instruments' Texture Synthesizer does, Rack Access says the new knob's name and value.
- Many buttons have a light that shows a setting. Rack Access says what the light shows, such as "Green" or "Off", when you reach the button and again after you press it. Where the button moves along a row or column of lights, it says which one is lit, as in "Green, light 3 of 8", counting from the top or left. A light that flashes steadily says "flashing". Where it isn't clear which light belongs to a button, or the light shows a sound level, only the press is spoken.
- Buttons that stay pressed until pressed again, such as the mute buttons of Fundamental's Mutes, are toggle buttons: they say "pressed" or "not pressed", and Enter or Space switches them.
- The 12 keys of Fundamental's Quantizer, which choose the notes of its scale, are toggle buttons too. Tab reaches them from C up to B, before the Pre-offset knob. As when clicking them in Rack, Control+Z doesn't undo a change to them; press the key again instead.
- The channel mute buttons of Bogaudio's mixers say "Unmuted", "Muted" or "Soloed". Enter or Space mutes and unmutes, or stops soloing. Solo is in the button's menu (Applications key, Shift+F10 or Control+M). The master mute and dim buttons are toggle buttons.
- Surge XT's selectors that open a list, such as Engine on the Twist oscillator, read the current choice. They are combo boxes on Windows, and buttons on the Mac and Linux. Down and Up arrows choose the next and previous, and Enter opens the list.
- The Airwindows module (Airwin2Rack) has an Effect control, first on the module, which reads the current effect. It is a combo box on Windows, and a button on the Mac and Linux. Down and Up arrows choose the next and previous effect, as the small arrows on its panel do. Enter opens the module's own menu, with a submenu for each category, and F2 searches all the effects by name or category. Control+Z undoes a change of effect. If the choice is locked, the control says so; Lock Effect Choice in its menu locks and unlocks it.
- Delete or Backspace: reset the control to its default value.
- Enter or F2 on a text box: edit its text. Only the first line of a text box is read as you move to it; edit it to read all of it. In the editing box on Windows and macOS, Enter starts a new line, Tab moves to the OK and Cancel buttons, and Escape cancels. On Linux the text opens in a yad or zenity window.
- The control's menu (Applications key, Shift+F10 or Control+M) has Type a value and Reset to default, then Rack's own menu for the control: a switch's positions, Unmap when the control is mapped with the MIDI-Map module, and any items the module's developer added.

MIDI controllers:

- To control a knob, switch or button from a MIDI controller, first add Rack's MIDI-Map module (Control+B) and choose your controller as its MIDI device in its menu (Control+Enter). Then, on the control, open its menu and choose "Map to MIDI controller", and move a knob or slider on your controller. Rack Access says which controller number (CC) it is now mapped to. Escape cancels while it is waiting.
- When you turn a mapped control on your controller, Rack Access waits until it has stopped moving for 0.4 seconds, then says the value once. This is the same for anything else that moves the focused control, such as a CV mapping module. While a control never stops moving, it stays quiet. Values you change with the keyboard are read at once.
- You can also map from MIDI-Map's own slots, which Tab reaches as "Slot 1", "Slot 2" and so on. Each says its mapping, such as "Slot 1, CC 1, VCF Cutoff frequency", or "unmapped". Rack shows the slots in use plus one empty one. Press Enter on a slot to make it learn, as clicking it does in Rack, then move to any knob, switch or button and press Enter on it, then move a controller. The controller can also be moved first. Enter on the slot again stops learning, and Escape cancels. Delete or Backspace on a slot unmaps it, as a right-click does, and the slot's menu has Learn and Unmap.
- When focus arrives on a mapped control, it says its mapping last, after its value, such as "mapped to CC 1 from KeyStep", naming the MIDI device of the MIDI-Map module that holds the mapping. Once the value changes, only the value is read. Control+Shift+M turns this on or off; it is on at first, and the choice is saved in Rack's settings. It is also in Rack's View menu (F10), under Verbosity, as "Speak control mappings".
- When a mapped controller, or another module, moves the control you are on, its value is read once, after it stops. To hear nothing, turn off "Speak mapped value changes" in Rack's View menu (F10), under Verbosity. Values you change yourself are still read. While it is off, the screen reader may give the old value if you ask it to read the control again; move away and back to hear the current one. The choice is saved in Rack's settings.
- The MIDI-Map module's own menu (Control+Enter) lists its mappings, with Unmap for each. A mapped control's menu also has Unmap.
- This works by doing what the mouse does on MIDI-Map's panel, because Rack doesn't let plugins control MIDI-Map directly. If a future version of Rack changes MIDI-Map, Rack Access will say it can't find an empty slot.
- Rack's MIDI-Map learns only controllers (CC), not notes. To map a note, such as a pad or key, to a control, use MIDI-CAT or MIDI-CAT XL from stoermelder's PackOne, free in the VCV Library. Their slots work like MIDI-Map's: press Enter on a slot, then Enter on a control, then move a controller or press a key or pad. A slot says its mapping, such as "Slot 1, note C 4, Mutes Row 1 mute". The slot's menu (Control+M) has MIDI-CAT's own settings for it, such as "Input mode for notes", where Toggle makes each press of a key switch a button on or off. A control mapped by MIDI-CAT says "mapped to note C 4 from" its device.
- MIDI-CAT can also map every control of a module at once: in its module menu (Control+Enter), choose "Clear first" or "Keep MIDI assignments" under "Map module (select)", then move to any control or port of the module to map and press Enter. Its MEM expander's "Apply mapping" works the same way.
- stoermelder's CV-MAP and CV-PAM have slots too. A CV-MAP slot lets a channel of one of its polyphonic inputs move a control, and reads like "Slot 1, input 1 channel 3, VCO Frequency". A CV-PAM slot sends a control's changes to a channel of one of its outputs, and reads like "Slot 1, VCO Frequency, output 1 channel 3". Press Enter on a slot, then Enter on a control. stoermelder's µMAP maps one control with its Map button: press Enter on Map, then Enter on a control of another module. On all of these, Escape cancels and Delete unmaps.
- Rack's MIDI-CC, MIDI-Gate, CV-CC and CV-Gate modules each have 16 cells, each holding a CC number or a note. Tab reaches them before the module's ports, named like the port each one feeds, such as "Cell 3, CC 21" or "Gate 1, note C4". Press Enter on a cell to make it learn, as clicking it does in Rack. On MIDI-CC and MIDI-Gate, move a controller or play a note on your MIDI device, and Rack Access says what the cell is now set to. On all four you can instead type a CC number, or a note name such as C4 or F#3, and press Enter. Escape cancels and keeps what the cell had.

Cables:

- Each input and output says what it is connected to, and the colour of each cable, such as "connected to VCO Saw output, red cable". On a Mac, VoiceOver reads the port's own name first. Connecting, moving and removing cables is announced the same way, starting from the focused port, such as "VCF Cutoff input connected to VCO Saw output, red cable", or "disconnected from", or "is already connected to". Rack's five standard colours are called red, yellow, green, blue and purple. Colours you have named in Rack's View menu, under Cable colors, use your names. Any other colour is described by its nearest plain colour name.
- Control+Shift+C: turn cable colours on or off, for less speech. With them off, ports just say what they are connected to. The colour menus still name every colour. The choice is saved in Rack's settings, so it stays as you left it. It is also in Rack's View menu (F10), under Verbosity, as "Speak cable colours".
- Enter or Space on an input or output: start a cable. Tab then moves only between ports it can connect to. Enter on one connects it.
- Escape: cancel the cable you started.
- Shift+Enter on an input or output that has a cable: pick up its most recent cable at that end, to move it, as dragging it does in Rack. Tab then moves only between ports of the same kind. Enter on one moves the cable there, keeping its colour. Escape leaves it where it was.
- Delete or Backspace on an input or output: remove its most recent cable.
- The port's menu (Applications key, Shift+F10 or Control+M) lists its cables, with Go to, Move, Copy and Delete for each. Copy makes a new cable that keeps the original's other end and colour, like Control+Shift+drag in Rack. The menu can also start a new cable in a colour of your choice, and change the colour of each cable on the port, as in Rack. The current colour is checked. When a port has more than one cable, "Colour of all cables" changes them all at once, in one undo step.

Modules:

- Control+Page Up and Control+Page Down: go to the row of modules above or below, landing on the module directly above or below, or the nearest one if there is a gap there. Nothing moves. Repeated presses keep to the place across you started from, even through shorter rows, until you move another way, so going down and back up returns you to the same module. At the top or bottom it says "First row" or "Last row".
- Control+G: go to a module by its column and row. Type the column, a comma and the row, such as 3, 2 for the third module from the left in the second row. Spaces don't matter. Rows count only rows that have modules, top to bottom, and columns count modules, not their widths. The box starts with the focused module's position. Focus moves to the module's first control.
- Control+B: add a module after the focused one, using a searchable list. Enter does the same when the patch is empty. In that list, Control+F1 opens the selected module's user manual, as in Rack's own browser, so you can read about a module before adding it.
- Control+Enter: the focused module's menu, including its own settings and any audio or MIDI device settings.
- Control+D: duplicate the module. Control+Shift+D: duplicate it with its cables.
- Control+I: initialize it. Control+R: randomize it. Control+U: disconnect all its cables. Control+E: bypass it, or stop bypassing it.
- Control+Delete or Control+Backspace: delete it.
- Control+C: copy it, with its settings.
- Control+V: paste. If the focused module is the same kind as the copied one, as when you copy one VCO and paste onto another, the copied settings replace its settings. Otherwise the copy is added after the focused module, and focus moves to it. Several modules copied together are pasted after the focused module in the same layout, and stay selected, as in Rack. To add a copy next to a module of the same kind, use "Paste as new module" in the module's menu (Control+Enter).
- Control+Left and Control+Right: move it one place left or right in its row.
- Control+Up and Control+Down: move it to the row above or below, keeping its place across. Modules already there are pushed aside to make room.
- Control+Shift+R: give it a name of your own, such as "Bass". It is then read as "Bass, VCO". Leave the name empty to remove it. Names are saved in the patch file, but only Rack Access shows them; Rack itself does not.
- Control+F1: open its user manual in your web browser, if its developer provided one. More links, such as its website, are under Info in its menu (Control+Enter).
- Control+F4: zoom Rack's view to fit the module, so a sighted helper can see which module you are on. F4, Rack's own key, zooms out to fit the whole patch.

Selecting several modules:

- Control+Space: select the focused module, or deselect it. Selected modules are read with "selected" after their name. (On a Mac this is Control+Space, not Command+Space.)
- Control+Shift+Space: hear which modules are selected.
- Control+A: select all modules. Control+Shift+A: deselect them all.
- While any modules are selected, Control+C, Control+D, Control+Shift+D, Control+I, Control+R, Control+U, Control+E and Control+Delete act on all the selected modules, as in Rack, instead of only the focused one. Duplicates are placed after the last selected module and become the selection. Clear the selection with Control+Shift+A to go back to working on one module.
- The module menu (Control+Enter) has Select or Deselect, and while modules are selected, a Selection submenu with Rack's commands for them.

Working with a sighted helper:

- When someone clicks or drags a control, port or module with the mouse, focus moves there, so your screen reader reads what they are working on. A value changed by dragging is read once, when they let go of the mouse button. Just moving the mouse doesn't move focus.

Rack:

- F10: Rack's menus, File, Edit, View, Engine, Library and Help, as one menu. On a Mac they are also in the Mac's menu bar, reached with VO+M.
- Control+Z: undo, and Control+Shift+Z: redo, as in Rack. Rack Access says what was undone or redone, such as "Undo move knob, VCO Frequency" or "Undo add cable, from VCO Sine output to VCF Audio input", and the focused control's new value if it changed. Undo and Redo in Rack's Edit menu (F10) say the same. Every change made with Rack Access can be undone.
- Control+Shift+F3: hear how much of the CPU Rack's engine is using, as an average and a peak percentage, the same figures as Rack's menu bar.
- F3: show or hide CPU meters on every module's panel, as in Rack, for a sighted helper. Rack Access says which. Rack does not let plugins read each module's meter, so only the total can be spoken.
- Rack's other shortcuts, such as Control+O to open a patch and Control+S to save, work as usual.

## Why only a light's colour is spoken

Rack Access says what the light beside a button shows, such as Green, Off or Green, flashing, and not what that setting means. This is deliberate. Rack Access aims to give you the same information as someone looking at the panel, and they see only the light too. They learn what each colour means from the module's manual, and so can you: Rack Access doesn't add meanings of its own, which could be wrong or go out of date when a module changes. Some modules also name their settings in their own menu, which Control+Enter opens.

## Getting sound out

1. Add an Audio module if your patch doesn't have one: Control+B, type "audio", press Down to move to the list, then Enter on Audio 2.
2. With the Audio module focused, press Control+Enter. Choose a driver from the "Audio driver" submenu, then your output from "Audio device".
3. Connect an output, such as an oscillator's Sawtooth output, to one of the Audio module's inputs: Enter on the output, Tab to the Audio module's input, then Enter.

On Windows, if a patch was saved with an audio device that isn't available on your computer, Rack Access changes that Audio module to Windows' default output, using the WASAPI driver, and tells you. The patch file only changes if you save it. If the missing device is an ASIO one that isn't installed, Rack Access also stops Rack loading your other ASIO drivers to look for it, as that can silence your screen reader. Choosing the ASIO driver in an Audio module's menu yourself still loads them all.

## If something goes wrong

Rack Access writes what it does to Rack's log file, log.txt, in Rack's user folder: %LOCALAPPDATA%\Rack2 on Windows, ~/Library/Application Support/Rack2 on macOS, and ~/.local/share/Rack2 on Linux. Its lines start with "Rack Access", and say whether it found a screen reader and turned on, or why not.

If Rack did not close normally last time, it asks when it starts whether to clear the patch, before the plugin turns on. Answer No to keep your patch.

## Building from source

You need the VCV Rack 2 plugin SDK, and the tools make, zip, unzip, jq and wget. Then, in the repository's top folder:

make RACK_DIR=path/to/Rack-SDK

The first build downloads AccessKit's C library (github.com/AccessKit/accesskit-c), checks it against a known SHA-256 checksum, and unpacks it into the dep folder. To use another copy of AccessKit, such as one built from source, add AK=path/to/accesskit-c. AccessKit's ready-built release has no library for Linux on ARM, so building for that needs AccessKit built from source.

On Windows, build in the MSYS2 MinGW64 shell. The GitHub Actions workflow in .github/workflows/build.yml shows the full steps for each system.

## Licence

GNU General Public License version 3 or later, like VCV Rack. See LICENSE.txt.
