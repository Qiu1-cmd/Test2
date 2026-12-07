TEMPLATE = app
TARGET = tst_microbe_native
QT -= gui
QT += testlib
CONFIG += console testcase
CONFIG -= app_bundle
greaterThan(QT_MAJOR_VERSION, 5): CONFIG += c++17
else: CONFIG += c++11
include(../microbe_analysis/microbe_analysis.pri)
SOURCES += tst_microbe_native.cpp
