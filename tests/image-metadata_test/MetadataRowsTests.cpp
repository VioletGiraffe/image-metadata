#include "MetadataRows.h"

#include "3rdparty/catch2/catch.hpp"

#include <QByteArray>
#include <QString>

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

TEST_CASE("exifCodeText: the code's name; the number for a code without one", "[metadatarows]")
{
	CHECK(exifCodeText(5, meteringModeName) == "Pattern");
	CHECK(exifCodeText(1000, meteringModeName) == "1000");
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
		{ ExifDirectory::Exif, 0x927C, 7, 4, QByteArray{ "\x01\x02\x03\x04", 4 } }, // MakerNote, listed before the lower tag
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
