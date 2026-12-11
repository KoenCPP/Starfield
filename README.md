# Starfield

A 3-D starfield that flies through the Windows console in 24-bit colour.
One C++20 source file, no external libraries.

Arrow keys turn, Space accelerates, Enter or Esc quits.

## Build

Requires Windows 10+ and Visual Studio Build Tools. Run `build.bat`, or:

```bat
cl /EHsc /std:c++latest /W4 /O2 starfield.cpp
```

Run `starfield.exe` in Windows Terminal.
