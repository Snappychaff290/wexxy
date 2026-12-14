QT += core gui quick quickcontrols2 testlib dbus multimedia network serialport sql
CONFIG += c++17 testcase
TARGET = wexxy_tests
TEMPLATE = app

INCLUDEPATH += ../src

HEADERS += ../src/analysis.h ../src/backend.h ../src/brain.h ../src/captures.h ../src/chirp.h ../src/desktop.h ../src/ducker.h ../src/events.h \
    ../src/flipper.h ../src/lcd.h ../src/notes.h ../src/sandbox.h ../src/scope.h ../src/spotify.h ../src/project.h ../src/terminal.h ../src/theme.h ../src/translator.h ../src/trayapps.h ../src/voice.h ../src/wake.h ../src/websearch.h
SOURCES += wexxy_tests.cpp ../src/analysis.cpp ../src/backend.cpp ../src/brain.cpp ../src/captures.cpp \
    ../src/chirp.cpp ../src/desktop.cpp ../src/ducker.cpp ../src/events.cpp ../src/flipper.cpp ../src/lcd.cpp ../src/notes.cpp ../src/sandbox.cpp ../src/scope.cpp ../src/spotify.cpp ../src/project.cpp ../src/terminal.cpp ../src/theme.cpp ../src/translator.cpp ../src/trayapps.cpp ../src/voice.cpp ../src/wake.cpp ../src/websearch.cpp
RESOURCES += ../src/resources.qrc
