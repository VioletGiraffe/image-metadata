TEMPLATE = app
CONFIG += console
TARGET = image-metadata_test

QT = core gui

include(../../config.pri)

# global.pri's LTO removed: only tests with benchmarks use LTO
# MSVC keeps /GL and /LTCG: linking the /GL-built image-metadata and cpputils forces LTCG
QMAKE_CFLAGS   -= -flto=auto -ffat-lto-objects -flto=thin
QMAKE_CXXFLAGS -= -flto=auto -ffat-lto-objects -flto=thin
QMAKE_LFLAGS   -= -flto=auto -flto=thin

Release:OUTPUT_DIR=release
Debug:OUTPUT_DIR=debug

DESTDIR  = ../../../bin/$${OUTPUT_DIR}
OBJECTS_DIR = ../../../build/$${OUTPUT_DIR}/$${TARGET}
MOC_DIR     = ../../../build/$${OUTPUT_DIR}/$${TARGET}
UI_DIR      = ../../../build/$${OUTPUT_DIR}/$${TARGET}
RCC_DIR     = ../../../build/$${OUTPUT_DIR}/$${TARGET}

# The dependencies are checked out beside image-metadata
INCLUDEPATH += \
	../../src \
	../../../cpputils \
	../../../cpp-template-utils

LIBS += -L$${DESTDIR} -limage-metadata -lcpputils
include(../../../cpputils/dependencies.pri)
include(../../../cpp-template-utils/3rdparty/catch2/catch2.pri)

mac*|linux*|freebsd{
	PRE_TARGETDEPS += $${DESTDIR}/libimage-metadata.a $${DESTDIR}/libcpputils.a
}

HEADERS += MetadataTestData.h

SOURCES += \
	main.cpp \
	ExifTests.cpp \
	JpegTests.cpp \
	MetadataRowsTests.cpp \
	TiffPreviewsTests.cpp \
	XmpTests.cpp

RESOURCES += data/samples.qrc
