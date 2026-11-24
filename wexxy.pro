QT += core gui qml quick quickcontrols2 dbus multimedia network serialport sql

CONFIG += c++17 release
TARGET = wexxy
TEMPLATE = app

HEADERS += \
    src/analysis.h \
    src/backend.h \
    src/brain.h \
    src/captures.h \
    src/chirp.h \
    src/desktop.h \
    src/lcd.h \
    src/notes.h \
    src/sandbox.h \
    src/flipper.h \
    src/theme.h \
    src/translator.h \
    src/voice.h \
    src/wake.h

SOURCES += \
    src/main.cpp \
    src/analysis.cpp \
    src/backend.cpp \
    src/brain.cpp \
    src/captures.cpp \
    src/chirp.cpp \
    src/desktop.cpp \
    src/lcd.cpp \
    src/notes.cpp \
    src/sandbox.cpp \
    src/flipper.cpp \
    src/theme.cpp \
    src/translator.cpp \
    src/voice.cpp \
    src/wake.cpp

RESOURCES += src/resources.qrc
