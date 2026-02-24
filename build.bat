@echo off
set PATH=C:\w64devkit\bin;%PATH%
echo Starting Build Process...

:: 單行編譯指令，移除 -mwindows 以便看到錯誤訊息
gcc main.c -o visualizer.exe -I"C:\Oscilloscope" -L"C:\Oscilloscope" -lraylib -lopengl32 -lgdi32 -lwinmm -lole32

if %ERRORLEVEL% EQU 0 (
    echo [SUCCESS] Build Complete.
    visualizer.exe
) else (
    echo [FAILED] Build failed.
    pause
)