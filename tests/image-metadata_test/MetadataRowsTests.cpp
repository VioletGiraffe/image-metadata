#include "MetadataRows.h"
#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"

#include <QByteArray>
#include <QString>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

using namespace ImageMetadata;

namespace {

[[nodiscard]] std::vector<QString> titles(const std::vector<MetadataGroup>& groups)
{
	std::vector<QString> titles;
	for (const MetadataGroup& group : groups)
		titles.push_back(group.title);
	return titles;
}

[[nodiscard]] const MetadataRow* findRow(const std::vector<MetadataGroup>& groups, const QString& title, const QString& key)
{
	const auto group = std::ranges::find(groups, title, &MetadataGroup::title);
	if (group == groups.end())
		return nullptr;
	const auto row = std::ranges::find(group->rows, key, &MetadataRow::key);
	return row != group->rows.end() ? &*row : nullptr;
}

} // namespace

TEST_CASE("exposureTimeText: a fraction below a second when one is near; else seconds", "[metadatarows]")
{
	CHECK(exposureTimeText({ 1, 250 }) == "1/250 s");
	CHECK(exposureTimeText({ 10, 1250 }) == "1/125 s");
	CHECK(exposureTimeText({ 1, 3 }) == "1/3 s");
	CHECK(exposureTimeText({ 3, 10 }) == "0.3 s");
	CHECK(exposureTimeText({ 2, 1 }) == "2 s");
	CHECK(exposureTimeText({ 25, 10 }) == "2.5 s");
}

TEST_CASE("fNumberText and exposureBiasText", "[metadatarows]")
{
	CHECK(fNumberText(2.8) == "f/2.8");
	CHECK(fNumberText(11.0) == "f/11");
	CHECK(fNumberText(1.4) == "f/1.4");

	CHECK(exposureBiasText({ -2, 3 }) == "-0.67 EV");
	CHECK(exposureBiasText({ 1, 1 }) == "+1 EV");
	CHECK(exposureBiasText({ 0, 1 }) == "0 EV");
}

TEST_CASE("lensSpecificationText: a range shows once when both ends match; a zoom's one known f-number names its end", "[metadatarows]")
{
	CHECK(lensSpecificationText(LensSpecification{ 90.0, 90.0, 2.8, 2.8 }) == "90 mm f/2.8");
	CHECK(lensSpecificationText(LensSpecification{ 24.0, 70.0, 4.0, 4.0 }) == "24–70 mm f/4");
	CHECK(lensSpecificationText(LensSpecification{ 18.0, 55.0, 3.5, 5.6 }) == "18–55 mm f/3.5–5.6");
	CHECK(lensSpecificationText(LensSpecification{ 24.0, 120.0, 4.0, std::nullopt }) == "24–120 mm f/4 at 24 mm");
	CHECK(lensSpecificationText(LensSpecification{ 4.5, 9.0, std::nullopt, 5.6 }) == "4.5–9 mm f/5.6 at 9 mm");
	CHECK(lensSpecificationText(LensSpecification{ 35.0, 35.0, std::nullopt, 2.0 }) == "35 mm f/2");
	CHECK(lensSpecificationText(LensSpecification{ 35.0, 35.0, std::nullopt, std::nullopt }) == "35 mm");
}

TEST_CASE("exifValueText: lists cut after their first values; bytes as hex while short", "[metadatarows]")
{
	CHECK(exifValueText(ExifValue{ QString{ "Text" } }) == "Text");
	CHECK(exifValueText(ExifValue{ std::vector<int64_t>{ 2, 3, 0, 0 } }) == "2, 3, 0, 0");
	CHECK(exifValueText(ExifValue{ std::vector<int64_t>(10, 7) }) == "7, 7, 7, 7, 7, 7, 7, 7 ... (10 values)");
	CHECK(exifValueText(ExifValue{ std::vector<ExifRational>{ { 1, 250 }, { 50, 1 } } }) == "1/250, 50");
	CHECK(exifValueText(ExifValue{ std::vector<double>{ 1.5 } }) == "1.5");
	CHECK(exifValueText(ExifValue{ QByteArray{ "\x01\x02\xAB", 3 } }) == "01 02 AB");
	CHECK(exifValueText(ExifValue{ QByteArray(17, 'x') }) == "17 bytes");
}

TEST_CASE("bitDepthText: per channel with the sample format where stated; palette; a raw's sensor or YCbCr depth", "[metadatarows]")
{
	CHECK(bitDepthText({ .bits = 8 }) == "8 bits per channel");
	CHECK(bitDepthText({ .bits = 16, .format = SampleFormat::UnsignedInteger }) == "16-bit integer per channel");
	CHECK(bitDepthText({ .bits = 16, .format = SampleFormat::SignedInteger }) == "16-bit signed integer per channel");
	CHECK(bitDepthText({ .bits = 32, .format = SampleFormat::Float }) == "32-bit float per channel");
	CHECK(bitDepthText({ .bits = 4, .unit = BitDepth::Unit::PaletteIndex }) == "4-bit palette");
	CHECK(bitDepthText({ .bits = 14, .unit = BitDepth::Unit::RawSample }) == "14 bits (sensor)");
	CHECK(bitDepthText({ .bits = 12, .unit = BitDepth::Unit::RawSample, .format = SampleFormat::UnsignedInteger }) == "12-bit integer (sensor)");
	CHECK(bitDepthText({ .bits = 16, .unit = BitDepth::Unit::RawSample, .format = SampleFormat::Float }) == "16-bit float (sensor)");
	CHECK(bitDepthText({ .bits = 15, .unit = BitDepth::Unit::RawYCbCr }) == "15 bits (YCbCr)");
}

TEST_CASE("channelsText: the count and the model; alpha or transparency without an alpha channel", "[metadatarows]")
{
	using Model = Channels::Model;
	CHECK(channelsText({ .count = 3, .model = Model::YCbCr }) == "3 (YCbCr)");
	CHECK(channelsText({ .count = 4, .model = Model::Rgb, .alpha = true }) == "4 (RGB + alpha)");
	CHECK(channelsText({ .count = 2, .model = Model::Gray, .alpha = true }) == "2 (gray + alpha)");
	CHECK(channelsText({ .count = 1, .model = Model::Palette, .transparency = true }) == "1 (palette + transparency)");
	CHECK(channelsText({ .count = 4, .model = Model::Cmyk }) == "4 (CMYK)");
	CHECK(channelsText({ .count = 4, .model = Model::Ycck }) == "4 (YCCK)");
	CHECK(channelsText({ .count = 3, .model = Model::Lab }) == "3 (Lab)");
}

TEST_CASE("jpegParametersGroup: the coding process; the entropy coding with its Huffman tables; subsampling; restart markers", "[metadatarows]")
{
	JpegTraits traits{ .components = { { 1, 2, 2 }, { 2, 1, 1 }, { 3, 1, 1 } }, .baseline = true, .huffmanTables = JpegHuffmanTables::Optimized };
	const auto rows = [&traits] { return std::vector<MetadataGroup>{ jpegParametersGroup(traits) }; };
	const auto value = [&rows](const char* key) {
		const std::vector<MetadataGroup> groups = rows();
		const MetadataRow* const row = findRow(groups, "JPEG parameters", key);
		REQUIRE(row);
		return row->value;
	};

	CHECK(value("Coding process") == "Baseline");
	CHECK(value("Entropy coding") == "Huffman, optimized tables");
	CHECK(value("Chroma subsampling") == "4:2:0");
	CHECK(value("Restart markers") == "None");

	traits.baseline = false;
	CHECK(value("Coding process") == "Extended sequential");
	traits.huffmanTables = JpegHuffmanTables::None;
	CHECK(value("Entropy coding") == "Huffman, standard tables (not stored)");
	traits.huffmanTables = JpegHuffmanTables::NotProbed;
	CHECK(value("Entropy coding") == "Huffman");
	traits.progressive = traits.arithmetic = true;
	CHECK(value("Coding process") == "Progressive");
	CHECK(value("Entropy coding") == "Arithmetic");
	traits.hierarchical = true;
	CHECK(value("Coding process") == "Hierarchical (Progressive)");
	traits.hierarchical = false;
	traits.restartInterval = 4;
	CHECK(value("Restart markers") == "Every 4 MCUs");

	traits.components = { { 1, 2, 1 }, { 2, 1, 2 }, { 3, 1, 1 } };
	CHECK(value("Chroma subsampling") == "Other (2x1, 1x2, 1x1)");
	traits.components = { { 1, 1, 1 } };
	CHECK(value("Chroma subsampling") == "None (grayscale)");
}

TEST_CASE("exifCodeText: the code's name; the number for a code without one", "[metadatarows]")
{
	CHECK(exifCodeText(5, meteringModeName) == "Pattern");
	CHECK(exifCodeText(1000, meteringModeName) == "1000");
}

TEST_CASE("makeAndModelText: both joined; the model alone when it starts with the make; either alone", "[metadatarows]")
{
	CHECK(makeAndModelText("Apple", "iPhone 15") == "Apple iPhone 15");
	CHECK(makeAndModelText("CANON", "Canon EOS R5") == "Canon EOS R5");
	CHECK(makeAndModelText("Canon", {}) == "Canon");
	CHECK(makeAndModelText({}, "EOS R5") == "EOS R5");
	CHECK(makeAndModelText({}, {}).isEmpty());
}

TEST_CASE("captureGroups: Camera then Exposure then Capture then Location; groups without rows left out", "[metadatarows]")
{
	CaptureMetadata capture;
	capture.make = "Canon";
	capture.model = "Canon EOS R5";
	capture.lensMake = "Canon";
	capture.lens = "RF50mm";
	capture.lensSpecification = LensSpecification{ 50.0, 50.0, 1.8, 1.8 };
	capture.exposureTime = ExifRational{ 1, 250 };
	capture.focalLength = 50.0;
	capture.focalLength35mm = 50;
	capture.meteringMode = 5;
	capture.gps = GpsPosition{ .latitude = -33.5, .longitude = 151.25, .altitude = -2.0 };

	const std::vector<MetadataGroup> groups = captureGroups(capture);
	CHECK(titles(groups) == std::vector<QString>{ "Camera", "Exposure", "Location" });

	REQUIRE(findRow(groups, "Camera", "Camera"));
	CHECK(findRow(groups, "Camera", "Camera")->value == "Canon EOS R5");
	CHECK(findRow(groups, "Camera", "Lens")->value == "Canon RF50mm");
	CHECK(findRow(groups, "Camera", "Lens specification")->value == "50 mm f/1.8");
	CHECK(findRow(groups, "Exposure", "Shutter speed")->value == "1/250 s");
	CHECK(findRow(groups, "Exposure", "Focal length")->value == "50 mm (50 mm in 35 mm format)");
	CHECK(findRow(groups, "Exposure", "Metering mode")->value == "Pattern");
	CHECK(findRow(groups, "Location", "Coordinates")->value == "33.5° S, 151.25° E");
	CHECK(findRow(groups, "Location", "Altitude")->value == "-2 m");

	SECTION("a lens without a name shows its specification instead")
	{
		capture.lens.clear();
		const std::vector<MetadataGroup> unnamed = captureGroups(capture);
		CHECK(findRow(unnamed, "Camera", "Lens")->value == "Canon 50 mm f/1.8");
		CHECK_FALSE(findRow(unnamed, "Camera", "Lens specification"));
	}

	SECTION("the Capture group with a capture field; no groups without any field")
	{
		capture.artist = "Jane";
		CHECK(titles(captureGroups(capture)) == std::vector<QString>{ "Camera", "Exposure", "Capture", "Location" });
		CHECK(captureGroups(CaptureMetadata{}).empty());
	}
}

TEST_CASE("exifGroups: one group per directory holding entries; the rows by tag; a tag without a name by its number", "[metadatarows]")
{
	ExifTags tags;
	tags.entries = {
		{ ExifDirectory::Exif, 0xA434, 7, 1, QByteArray{ "\x05", 1 } },
		{ ExifDirectory::Exif, 0x927C, 7, 4, QByteArray{ "\x01\x02\x03\x04", 4 } }, // MakerNote, listed after a higher tag
		{ ExifDirectory::Ifd0, 0xFFFE, 7, 1, QByteArray{ "\x06", 1 } },
	};

	const std::vector<MetadataGroup> groups = exifGroups(tags);
	CHECK(titles(groups) == std::vector<QString>{ "IFD0", "Exif" });

	const MetadataGroup& exif = groups.back();
	REQUIRE(exif.rows.size() == 2);
	CHECK(exif.rows[0].key == "MakerNote");
	CHECK(exif.rows[0].value == "01 02 03 04");
	CHECK(exif.rows[0].keyToolTip == "Tag 0x927C (37500)");
	CHECK(exif.rows[1].key == "LensModel");
	CHECK(findRow(groups, "IFD0", "Tag 0xFFFE"));
}
