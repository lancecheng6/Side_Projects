@echo off
:: 設定編譯器路徑
set PATH=C:\w64devkit\bin;%PATH%

echo [1/3] Compiling Producer...
gcc producer.c -o producer.exe -O2

echo [2/3] Launching 3 Producers...
:: 使用 start /min 讓它們在最小化視窗執行，不干擾畫面
start /min producer.exe 1
start /min producer.exe 2
start /min producer.exe 3

echo [3/3] Launching Visualizer...
:: 啟動你的視覺化工具
start visualizer.exe

echo.
echo All processes started! 
echo Please enter '3' in the Visualizer and click START.
echo.
pause