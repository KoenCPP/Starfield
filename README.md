# Starfield

A 3-D starfield that flies through the Windows console, rendered in 24-bit
colour with nothing but the Win32 console API. Single source file, no external
libraries.

- Arrow keys turn the view.
- Space accelerates in the view direction.
- Enter or Esc quits.

Six thousand stars with black-body colours by temperature, plus the occasional
comet and nebula. Stars are drawn as `o`, streaks and trails as `.`, and
brightness fades with distance. Rendering runs on its own `std::jthread`; the
main thread waits for a quit key and stops it through the `std::stop_token`, so
the frame loop is never blocked by keyboard reads.

## Requirements

- Windows 10 or later. 24-bit colour needs Windows Terminal or the modern
  console host.
- Visual Studio Build Tools (MSVC) with C++20 support. The code uses
  `<numbers>`, `<stop_token>` and `std::jthread`, so it is built with
  `/std:c++latest`.

## Build

From a Developer Command Prompt, or any prompt (the script locates MSVC itself):

```bat
build.bat
```

This is equivalent to:

```bat
cl /EHsc /std:c++latest /W4 /O2 starfield.cpp
```

Then run `starfield.exe` from Windows Terminal.

## Layout

The file is split into a platform-independent part (vectors, the star
simulation, projection, the frame buffer) and a Windows-specific part (console
mode setup, raw key input, writing the frame). The split is marked by comment
banners in `starfield.cpp`, so the simulation could be reused with a different
back end.
