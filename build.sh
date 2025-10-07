#!/bin/bash

echo "Setting up ESP-IDF environment..."

# Try to find ESP-IDF installation
if [ -f "$HOME/esp/esp-idf/export.sh" ]; then
    source "$HOME/esp/esp-idf/export.sh"
elif [ -f "/opt/esp-idf/export.sh" ]; then
    source "/opt/esp-idf/export.sh"
elif [ -f "/usr/local/esp-idf/export.sh" ]; then
    source "/usr/local/esp-idf/export.sh"
else
    echo "ESP-IDF not found. Please install ESP-IDF and update this script."
    echo "Download from: https://docs.espressif.com/projects/esp-idf/en/latest/esp32/get-started/"
    exit 1
fi

echo "Building project..."
idf.py build

if [ $? -eq 0 ]; then
    echo "Build successful!"
    echo ""
    echo "To flash the device, run:"
    echo "idf.py -p /dev/ttyUSB0 flash monitor"
    echo "(Replace /dev/ttyUSB0 with your actual device port)"
else
    echo "Build failed!"
    exit 1
fi
