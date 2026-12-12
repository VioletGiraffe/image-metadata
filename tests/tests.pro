# The tests with every library they link, for a standalone build. The dependencies are checked out beside image-metadata.

TEMPLATE = subdirs

SUBDIRS = image-metadata_test image-metadata cpputils catch2-runner

image-metadata.file = ../image-metadata.pro
cpputils.subdir = ../../cpputils
catch2-runner.subdir = ../../cpp-template-utils/3rdparty/catch2

image-metadata_test.depends = image-metadata cpputils catch2-runner
