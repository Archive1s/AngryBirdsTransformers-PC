# Angry Birds Transformers for Windows

Runs the Android version of **Angry Birds Transformers** as a normal Windows program. No emulator and no phone.

![A level with an explosion](pictures/level.jpg)

Questions and problems: [our Discord](https://discord.gg/nTnWca7fXk).

> [!NOTE]
> **Made using AI.** This port was made with **Claude Opus 5.6 (Max, Ultra Code)** in Claude Code: the program and this page.

## What you need

- 64-bit Windows 10 or 11
- A processor with AVX2 (most Intel Core processors since 2013, AMD since 2015) and graphics with OpenGL 3.3
- **Your own copy of the game:** the `.xapk` file of Angry Birds Transformers **2.43.0** for Android. No game files are included here.

## Install

1. Download the zip from [Releases](../../releases) and unpack it into a new folder.
2. Put your `.xapk` file into the same folder. Nothing gets unpacked, the game is read straight from that file.
3. Start `AngryBirdsTransformers.exe`. The program isn't signed, so Windows may ask before the first start.

| Key | |
|---|---|
| Mouse | Tap and shoot |
| Esc | Back, pause |
| F11 or Alt+Enter | Full screen |
| F12 | Saves a picture in your Pictures folder |

The settings are in `config.ini`. Your progress is saved in `%APPDATA%\Rovio\Angry Birds Transformers`.

## What works

| | |
|---|---|
| ![The results after a level](pictures/results.jpg) | ![The world map](pictures/map.jpg) |

- Levels, results, world map, menus and saved progress
- Music and sound
- The best graphics the game has, at the size of your monitor, 60 pictures a second
- Window or full screen

The port is **offline**: no shop, ads, events or friends.

So far it was tested on one PC, with the beginning of the game. Later levels may still have problems. If something goes wrong, `log.txt` in the folder of the saved progress says what happened.

## How it works

The game was never released for PC. This program loads the game's 64-bit ARM code from your file, translates it to x86-64 at every start (about a quarter of a second) and does the jobs Android would do.

| File in `src` | Job |
|---|---|
| `a64.cpp`, `simd.cpp` | Translate the ARM code |
| `loader.cpp` | Loads the game's libraries |
| `libc.cpp`, `system.cpp`, `files.cpp` | Memory, threads, files and packages |
| `jni.cpp`, `dialogs.cpp` | Answer what the game asks Android |
| `gl.cpp` | OpenGL ES 2 on normal OpenGL |
| `sound.cpp` | Sound and music |
| `main.cpp` | Window, mouse and keys |

To build it, install [LLVM](https://releases.llvm.org) and the Visual C++ build tools with the Windows SDK, then run `src\build.cmd`.

## Good to know

This is an unofficial fan project. It isn't connected to Rovio, Exient or Hasbro, and all names and pictures of the game belong to their owners. It belongs to [CrazyBirdMod](https://github.com/Archive1s/CrazyBirdMod), a mod loader for Angry Birds games on PC. The loader doesn't work with this game yet.
