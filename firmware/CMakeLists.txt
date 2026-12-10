# Smart Adaptive Room Climate & Lighting Guardian
# EGB 4143 RTES IoT Project 2 - ESP-IDF v6.1 - Seeed XIAO ESP32C3
cmake_minimum_required(VERSION 3.22)

# Firmware version reported to RainMaker. Bump before every OTA, or the update is rejected as same version.
set(PROJECT_VER "2.0.1")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(smart_room_guardian)