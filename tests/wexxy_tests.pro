QT += core gui quick quickcontrols2 testlib dbus multimedia network serialport sql
CONFIG += c++17 testcase
TARGET = wexxy_tests
TEMPLATE = app

INCLUDEPATH += ../src

HEADERS += ../src/analysis.h ../src/backend.h ../src/brain.h ../src/captures.h ../src/chirp.h ../src/desktop.h \
    ../src/flipper.h ../src/lcd.h ../src/notes.h ../src/sandbox.h ../src/theme.h ../src/translator.h ../src/voice.h ../src/wake.h
SOURCES += wexxy_tests.cpp ../src/analysis.cpp ../src/backend.cpp ../src/brain.cpp ../src/captures.cpp \
    ../src/chirp.cpp ../src/desktop.cpp ../src/flipper.cpp ../src/lcd.cpp ../src/notes.cpp ../src/sandbox.cpp ../src/theme.cpp ../src/translator.cpp ../src/voice.cpp ../src/wake.cpp
RESOURCES += ../src/resources.qrc
