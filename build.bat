@echo off
echo Setting up ESP-IDF environment...

REM Try to find ESP-IDF installation
if exist "C:\Espressif\esp-idf\export.bat" (
    call "C:\Espressif\esp-idf\export.bat"
) else if exist "C:\esp\esp-idf\export.bat" (
    call "C:\esp\esp-idf\export.bat"
) else if exist "%USERPROFILE%\esp\esp-idf\export.bat" (
    call "%USERPROFILE%\esp\esp-idf\export.bat"
) else (
    echo ESP-IDF not found. Please install ESP-IDF and update this script.
    echo Download from: https://docs.espressif.com/projects/esp-idf/en/latest/esp32/get-started/
    pause
    exit /b 1
)

echo Building project...
idf.py build

if %ERRORLEVEL% EQU 0 (
    echo Build successful!
    echo.
    echo To flash the device, run:
    echo idf.py -p COM_PORT flash monitor
    echo (Replace COM_PORT with your actual COM port, e.g., COM3)
) else (
    echo Build failed!
)

pause
