QT += core network
INCLUDEPATH += $$PWD
HEADERS += $$PWD/analysis.h $$PWD/engine.h $$PWD/instrumentcsv.h $$PWD/reporting.h
SOURCES += $$PWD/analysis.cpp $$PWD/engine.cpp $$PWD/instrumentcsv.cpp $$PWD/reporting.cpp
msvc: QMAKE_CXXFLAGS += /utf-8
