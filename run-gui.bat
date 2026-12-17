@echo off
setlocal
set "PATH=C:\msys64\mingw64\bin;%PATH%"
start "" "%~dp0gui\build\mahjong-reviewer-gtk.exe" %*
endlocal
