# Compiler settings of the library and its tests
# A host repository's global.pri, where there is one, sets the warnings; the platform flags below apply in both builds

CONFIG += strict_c++

mac* | linux* | freebsd {
	CONFIG(release, debug|release):CONFIG *= Release optimize_full
	CONFIG(debug, debug|release):CONFIG *= Debug
}

exists($$PWD/../global.pri){
	include($$PWD/../global.pri)
} else {
	CONFIG += c++2b
	win*:QMAKE_CXXFLAGS_WARN_ON = /W4
	linux*|mac*|freebsd:QMAKE_CXXFLAGS_WARN_ON = -Wall
}

win*{
	QMAKE_CXXFLAGS += /MP /Zi /wd4251
	Debug:QMAKE_CXXFLAGS += /JMC
	QMAKE_CXXFLAGS += /std:c++latest /permissive- /Zc:__cplusplus
	DEFINES += WIN32_LEAN_AND_MEAN NOMINMAX

	!*msvc2013*:QMAKE_LFLAGS += /DEBUG:FASTLINK

	Debug:QMAKE_LFLAGS += /INCREMENTAL
	Release:QMAKE_LFLAGS += /OPT:REF /OPT:ICF
	*msvc*{
		QMAKE_CXXFLAGS += /FS
	}
}

linux*|mac*|freebsd{
	QMAKE_CXXFLAGS += -pedantic-errors
	QMAKE_CFLAGS += -pedantic-errors

	Release:DEFINES += NDEBUG=1
	Debug:DEFINES += _DEBUG
}
