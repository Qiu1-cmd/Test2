TEMPLATE = app
TARGET = microbe_demo
QT -= gui
CONFIG += console
CONFIG -= app_bundle
greaterThan(QT_MAJOR_VERSION, 5): CONFIG += c++17
else: CONFIG += c++11
include(../microbe_analysis/microbe_analysis.pri)
SOURCES += main.cpp
