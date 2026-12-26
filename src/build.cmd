@echo off
rem Builds AngryBirdsTransformers.exe. Needs LLVM (clang-cl) and the Windows SDK with the Visual C++ build tools.
setlocal
cd /d "%~dp0"
set LLVM=%ProgramFiles%\LLVM\bin
if not exist "%LLVM%\clang-cl.exe" echo LLVM is missing: https://releases.llvm.org & exit /b 1
if not exist build mkdir build
"%LLVM%\llvm-rc.exe" /nologo /fo build\app.res app.rc || exit /b 1
"%LLVM%\clang-cl.exe" /nologo /O2 /MT /EHsc /std:c++20 /arch:AVX2 /DNDEBUG /D_CRT_SECURE_NO_WARNINGS /DWIN32_LEAN_AND_MEAN /DNOMINMAX -Wno-everything /Fobuild\ /Febuild\AngryBirdsTransformers.exe *.cpp build\app.res ^
  /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /STACK:4194304 /OPT:REF /OPT:ICF /DELAYLOAD:mfplat.dll /DELAYLOAD:mfreadwrite.dll ^
  opengl32.lib gdi32.lib user32.lib ole32.lib bcrypt.lib synchronization.lib winmm.lib shell32.lib advapi32.lib imm32.lib comctl32.lib || exit /b 1
echo Done: build\AngryBirdsTransformers.exe
