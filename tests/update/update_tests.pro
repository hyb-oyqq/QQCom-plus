QT += core testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = QQCom_update_tests
msvc: QMAKE_CXXFLAGS += /utf-8
include($$PWD/../../src/update/updatecore.pri)
SOURCES += tst_update.cpp
