# Windows controls

Press **F1** to view the controls. **F2** changes the guide between keyboard, Xbox and PlayStation labels. Press F1 or Esc to dismiss it. The game keeps running while the guide is open. The labels appear in the Windows guide, leaving the game's original artwork intact. Exclusive fullscreen may obscure the guide.

Copy [the example sections](config.example.ini) into `config.ini` beside the executable and restart to apply changes. An absolute `MCLA_CONFIG` path selects another file.

## Default driving layout

| Action | Keyboard or mouse | Xbox | PlayStation |
| --- | --- | --- | --- |
| Steer | A / D | Left stick | Left stick |
| Accelerate / brake | W / S | Right stick up / down | Right stick up / down |
| Handbrake | Space | RB | R1 |
| Nitrous | Shift | Right stick click | R3 |
| Challenge a nearby racer | Z or left click | A | Cross |
| Special ability | F | Left stick click | L3 |
| Weight transfer | Ctrl | LB | L1 |
| Look left / right | Q / E or horizontal mouse motion | LT / RT | L2 / R2 |
| Look back | X or downward mouse motion | X | Square |
| Change camera | C | Y | Triangle |
| Confirm / back | Z / Backspace or mouse buttons 1 / 2 | A / B | Cross / Circle |
| GPS / pause | Tab / Enter | View / Menu | Select / Start |
| Map, hydraulics and music | Arrow keys | D-pad | D-pad |

The [PS3 manual, page 3](https://media-rockstargames-com.akamaized.net/rockstargames-newsite/img/manuals/en_us/MCLA_CE_PS3_ESSENTIALS_MANUAL_ENG.pdf#page=3) specifies right-stick Y for the pedals. With `drive_with_triggers=1`, the right trigger accelerates and the left trigger brakes. The right stick then controls side views. This change applies everywhere, including menus. The guide assumes the default driving layout. A different in-game layout may assign another action to each button.

## First race

Drive toward Henry's green marker. When **Challenge Racer** appears, press **Z** or **left click** to flash your headlights. Follow the checkpoint arrows. If you get stuck, press **Enter** and choose **Restart Race**. After the results, press **Tab** for the mission log and **Z** to set the next race as your active target.

With the guide open, Esc dismisses it. With the guide closed, an unbound Esc requests a clean exit. Alt+F4 also closes the game. Allow the save queue to finish.

## Customization

* Bind up to four alternatives per PS3 input with `|` or a comma. Use letters, single digits, F1 through F24, the named keys in the example, Mouse1 through Mouse5 or a hexadecimal [Windows virtual key](https://learn.microsoft.com/windows/win32/inputdev/virtual-key-codes). `None` clears a binding. The guide shows the first binding. Set `guide=0` to reclaim F1 and F2. Esc normally closes the game unless you bind it to a control.
* Use `prompts=keyboard`, `prompts=xbox` or `prompts=playstation` for the initial labels. The guide uses text and system fonts.
* `mouse_camera=look` converts raw horizontal movement and downward movement to the default view controls. `stick` sends both axes to the right stick for alternate control layouts. On the default layout, stick mode can accelerate or brake. `off` disables motion. Mouse buttons have independent bindings.
* The sensitivity settings accept 0.01 through 20. Higher values turn more readily. `mouse_smoothing_ms` accepts 0 through 200. `invert_y` reverses vertical mouse and gyro motion.
* Stick and trigger deadzones range from 0 through 0.95. The mapper rescales the remainder of each axis. Keyboard actions merge with the first physical pad. Opposite keys cancel.
* `xinput` and `playstation` select controller families. Disable one if a remapper exposes a device twice. With SDL3, `gyro=1` adds supported angular motion to the camera controls. `vibration` toggles the game's two motors. Adaptive triggers and native PS3 motion packets are outside this mapping. [SDL enhanced reports](https://wiki.libsdl.org/SDL3/SDL_HINT_JOYSTICK_ENHANCED_REPORTS) use auto mode. Bluetooth enhanced mode can persist until a controller power cycle after rumble or gyro use.
* Keyboard, mouse and vibration require focus. `background_controller=1` allows controller buttons and axes when another app is active. `enabled=0` falls back to the SDK's stock Windows controls. `MCLA_HEADLESS=1` takes priority over both options and supplies a neutral virtual port without opening a controller or registering mouse input. SDK `PAD_SCRIPT`, `PAD_FILE` and `PAD_STICK` remain available.

## Build and verification

Call `mcla_input_attach(nullptr)` from the window thread after Vulkan initialization. Custom window classes can pass the HWND. Call `mcla_input_shutdown()` on normal exit. The CMake integration connects the host report to the SDK's libio code in the private build tree. It retains analog trigger pressure even when the digital bit is set.

The base build uses Windows XInput 1.4. Set `-DMCLA_INPUT_SDL3=ON` for direct DualShock 4 and DualSense support. CMake builds [SDL 3.4.22](https://github.com/libsdl-org/SDL/releases/tag/release-3.4.22) statically from a hash-pinned release. Offline builders can set `-DFETCHCONTENT_SOURCE_DIR_MCLA_SDL3=<absolute extracted SDL source directory>`. No SDL source is included here.

With `-DMCLA_INPUT_TESTS=ON`, build target `mcla_input_tests`, then run `ctest --test-dir <build> -R mcla_input --output-on-failure`. Tests supply synthetic controls to the SDK and inspect the resulting guest memory. An SDL virtual pad exercises the PlayStation mapping in SDL builds. The headless test checks for one neutral port, no physical input probes and working scripted controls. Physical controllers, actual Bluetooth transport and driving require separate verification.
