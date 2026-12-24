# Shaderpaper

Paste code from [Shadertoy](https://www.shadertoy.com/) and it becomes your live wallpaper on Omarchy (Hyprland).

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

The wallpaper runs on the integrated GPU, and pauses under a fullscreen window. Frame rate and resolution are the two settings that save power.

`shaderpaper-battery` measures the real cost on battery, in 4 minutes.

## Build

`bin/test` builds and tests; `cmake --install build --prefix ~/.local` installs it for this user.
