# Shaderpaper

Paste code from [Shadertoy](https://www.shadertoy.com/) and it becomes your live wallpaper, on Windows 10 and 11 and on Omarchy (Hyprland).

![Shaderpaper with its sample shader](share/screenshot.png)

## Install

**Windows:** download `shaderpaper-windows-x64.zip` from [Releases](https://github.com/VishnupiriyanV/shaderpaper/releases), unpack it where it can stay, and run `shaderpaper.exe`. The app isn't signed, so Windows may warn about it the first time.

**Omarchy, Arch with Hyprland:** see [Build](#build).

## Use

1. Copy the code of a shader's **Image** tab into the Image tab here. If it has Common or Buffer tabs, copy those too.
2. Press Ctrl+Enter.

A shader that doesn't compile never replaces the wallpaper: the error is shown with its line number instead.

Shadertoy keeps the iChannel inputs outside the code. **Auto** guesses them; if a shader looks wrong, set them as they are under the shader on the site.

Not supported: textures other than noise, cubemaps, video, sound, keyboard, mouse, and VR.

| Key | Action |
| --- | --- |
| Ctrl+Enter | Set as wallpaper |
| Ctrl+. | Stop |
| Ctrl+N | New shader |
| Ctrl+Tab | Next tab |
| F1 | Shortcuts |
| Ctrl+Q | Quit |

## Battery

Frame rate and resolution are the two settings that save power. The wallpaper pauses under a fullscreen window, and on Windows also under a maximized one and while the screen is locked or off. On Linux it runs on the integrated GPU.

`shaderpaper-battery` (`shaderpaper-battery.exe` on Windows) measures the real cost on battery, in 4 minutes.

## Build

`bin/test` builds and tests; `cmake --install build --prefix ~/.local` installs it for this user.

`bin/build-windows` cross-compiles the Windows version on Arch and packs it into `dist/`. It downloads a compiler, Qt, and ANGLE for that, about 1 GB unpacked, into `~/.cache/shaderpaper-windows`.

## License

[MIT](LICENSE). It started from the Omarchy app templates (Omacut, Monologue, and the other Omarchy apps), which are David Heinemeier Hansson's under the same license. The Windows zip also carries Qt (LGPL 3), ANGLE, and LLVM's runtime, with their licenses in its `licenses` folder.
