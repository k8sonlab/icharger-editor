cmake_minimum_required(VERSION 3.16)
set(PROJECT_VER "0.8") # the ESP32 release, tagged esp32-vX.Y; raise it for every image handed out, the bridge tells it
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(icharger_bridge)
