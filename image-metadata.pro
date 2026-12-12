TEMPLATE = lib
TARGET = image-metadata
CONFIG += staticlib

include(config.pri)

Release:OUTPUT_DIR=release
Debug:OUTPUT_DIR=debug

DESTDIR = ../bin/$${OUTPUT_DIR}
OBJECTS_DIR = ../build/$${OUTPUT_DIR}/$${TARGET}
MOC_DIR     = ../build/$${OUTPUT_DIR}/$${TARGET}
UI_DIR      = ../build/$${OUTPUT_DIR}/$${TARGET}
RCC_DIR     = ../build/$${OUTPUT_DIR}/$${TARGET}

QT = core gui

INCLUDEPATH += \
	src \
	../cpputils \
	../cpp-template-utils

HEADERS += \
	$$files(src/*.h, true) \
	$$files(src/*.hpp, true)

SOURCES += $$files(src/*.cpp, true)
