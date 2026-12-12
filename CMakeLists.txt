cmake_minimum_required(VERSION 3.16)
# The app image's version names this as the Heltec build: the board refuses over-the-air images without "heltec" in
# theirs (WARDRIVEESP_HELTEC_V4_KEEP_FIRMWARE). WD:CAPS still reports fw= from FW_VERSION in wardrive_bridge.c.
set(PROJECT_VER "1.7.12-heltec")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(wardrive_bridge)
